#!/usr/bin/env python3
"""Compile SVG + motion.scene/1 JSON into an immutable em_scene_asset_t C header.

Standard library only. Unsupported SVG or scene features fail explicitly with
the offending layer/part ID and reason; no silent omissions or fallback rasterization.
"""
import argparse
import hashlib
import json
import math
from pathlib import Path
import re
import struct
import sys
import xml.etree.ElementTree as ET
import zlib

THIS_DIR = Path(__file__).resolve().parent
if str(THIS_DIR) not in sys.path:
    sys.path.insert(0, str(THIS_DIR))

from compile_actions import c_float, c_ident, c_str, compile_actions, parse_actions
from svg_utils import SCENE_IMAGE_LIMIT, ellipse_points, number, parse_path, png_pixels, require, vector

MAX_PARTS = 64
MAX_POINTS = 640
MAX_NODES = 64
MAX_CLIPS = 4
MAX_FILTERS = 16
MAX_SPRINGS = 8
MAX_SPRING_TERMS = 6
MAX_PALETTE = 32
MAX_TEXTURES = MAX_PARTS

ATTR_MAP = {
    'tx': 'EM_SCENE_ATTR_TX',
    'ty': 'EM_SCENE_ATTR_TY',
    'rot': 'EM_SCENE_ATTR_ROT',
    'sx': 'EM_SCENE_ATTR_SX',
    'sy': 'EM_SCENE_ATTR_SY',
    'sy_min_px': 'EM_SCENE_ATTR_SY_MIN_PX',
    'parallax_x': 'EM_SCENE_ATTR_PARALLAX_X',
    'parallax_y': 'EM_SCENE_ATTR_PARALLAX_Y',
}


def parse_svg(svg_path: Path, *, normalize: bool = False):
    text = svg_path.read_text(encoding='utf-8')
    require('<!DOCTYPE' not in text, 'SVG DTD is not supported')
    if normalize:
        from svg_normalize import normalize_svg_text
        text = normalize_svg_text(text)
    root = ET.fromstring(text)
    require(root.tag.rsplit('}', 1)[-1] == 'svg', 'Expected SVG root')

    vb_raw = root.attrib.get('viewBox', '')
    vb = [number(v) for v in vb_raw.replace(',', ' ').split()]
    require(len(vb) == 4 and vb[2] > 0 and vb[3] > 0, f'Invalid SVG viewBox: {vb_raw!r}')

    ids, shapes, clips, palette, controls = set(), [], {}, [], []
    allowed = {'id', 'fill', 'stroke', 'stroke-width', 'fill-rule', 'clip-path', 'opacity'}

    def walk(node, inherited, in_defs=False):
        tag = node.tag.rsplit('}', 1)[-1]
        ident = node.get('id')
        if ident:
            require(ident not in ids and re.fullmatch(r'[A-Za-z_][A-Za-z0-9_-]*', ident),
                    f'Duplicate/invalid SVG ID {ident!r}')
            ids.add(ident)
        if tag in ('title', 'desc'):
            return
        if tag not in ('svg', 'g', 'defs', 'clipPath', 'ellipse', 'circle', 'path', 'image'):
            raise ValueError(f'{ident or tag}: unsupported SVG element <{tag}>')
        attrs = dict(node.attrib)
        permitted = allowed | ({'viewBox', 'width', 'height'} if tag == 'svg' else set())
        if tag == 'ellipse':
            permitted |= {'cx', 'cy', 'rx', 'ry'}
        elif tag == 'circle':
            permitted |= {'cx', 'cy', 'r'}
        elif tag == 'path':
            permitted |= {'d'}
        elif tag == 'image':
            permitted |= {'x', 'y', 'width', 'height', 'href', 'data-mesh-cols', 'data-mesh-rows'}
        extra = set(attrs) - permitted
        require(not extra, f'{ident or tag}: unsupported SVG attributes {sorted(extra)}')

        style = dict(inherited)
        style.update({k: v for k, v in attrs.items() if k in allowed and k != 'id'})

        if tag == 'clipPath':
            children = list(node)
            require(ident and len(children) == 1 and children[0].tag.rsplit('}', 1)[-1] == 'use',
                    f'{ident or "clipPath"}: clipPath must contain one <use href="#ellipse_id">')
            require(set(children[0].attrib) == {'href'},
                    f'{ident}: unsupported clip <use> attributes {sorted(children[0].attrib)}')
            clips[ident] = children[0].get('href', '').removeprefix('#')
            return

        if tag in ('svg', 'g', 'defs'):
            require(style.get('opacity', '1') == '1',
                    f'{ident or tag}: group opacity is not supported')
            for child in node:
                walk(child, style, in_defs or tag == 'defs')
            return

        require(not in_defs and tag in ('ellipse', 'circle', 'path', 'image') and ident,
                f'Unsupported/unidentified SVG element <{tag}> (id={ident!r})')

        if tag == 'image':
            href = attrs.get('href', '')
            require(re.fullmatch(r'[A-Za-z0-9_-]+\.png', href),
                    f'{ident}: image needs a sibling RGB/RGBA PNG')
            require(not {'fill', 'stroke', 'stroke-width', 'fill-rule', 'clip-path'} & style.keys(),
                    f'{ident}: image paint and clipping need separate scene bindings')
            x, y = (number(attrs.get(k, '0')) for k in ('x', 'y'))
            w, h = (number(attrs.get(k, '0')) for k in ('width', 'height'))
            alpha = round(number(style.get('opacity', '1')) * 255)
            require(w > 0 and h > 0 and 0 < alpha <= 255, f'{ident}: invalid image size or opacity')
            raw_cols = attrs.get('data-mesh-cols')
            raw_rows = attrs.get('data-mesh-rows')
            if raw_cols is not None or raw_rows is not None:
                require(re.fullmatch(r'[1-9][0-9]*', raw_cols or '1')
                        and re.fullmatch(r'[1-9][0-9]*', raw_rows or '1'),
                        f'{ident}: data-mesh-cols/rows must be positive integers')
                mcols = int(raw_cols or '1')
                mrows = int(raw_rows or '1')
                require(mcols <= 32 and mrows <= 32 and (mcols + 1) * (mrows + 1) <= 64,
                        f'{ident}: mesh grid {mcols}x{mrows} exceeds 64-vertex segment limit')
            else:
                mcols, mrows = 1, 1
            pts = [
                (x + w * (c / mcols), y + h * (r / mrows))
                for r in range(mrows + 1)
                for c in range(mcols + 1)
            ]
            shapes.append(dict(id=ident, kind='EM_SCENE_PART_MESH_GRID',
                               fill_rule='EM_SCENE_FILL_NONZERO', color_idx=0, texture_idx=0,
                               point_offset=len(controls), point_count=len(pts),
                               mesh_cols=mcols if (mcols > 1 or mrows > 1) else 0,
                               mesh_rows=mrows if (mcols > 1 or mrows > 1) else 0,
                               opacity=alpha, stroke_width=1,
                               is_ellipse=False, ellipse=[0] * 4, clip_id=None, image=href))
            controls.extend(pts)
            return

        fill, stroke = style.get('fill', '#000000'), style.get('stroke', 'none')
        require((fill == 'none') != (stroke == 'none'), f'{ident}: must specify exactly one of fill or stroke')
        paint = stroke if fill == 'none' else fill
        require(re.fullmatch(r'#[0-9a-fA-F]{6}', paint), f'{ident}: paint {paint!r} must be #RRGGBB')
        color = int(paint[1:], 16)
        if color not in palette:
            palette.append(color)

        ell = [0.0, 0.0, 0.0, 0.0]
        if tag in ('ellipse', 'circle'):
            require(stroke == 'none', f'{ident}: stroked ellipses are not supported')
            ell = [number(node.get(k, '0')) for k in ('cx', 'cy')]
            ell += [number(node.get('r'))] * 2 if tag == 'circle' else [number(node.get(k)) for k in ('rx', 'ry')]
            require(min(ell[2:]) > 0, f'{ident}: ellipse radii must be positive')
            pts, closed = ellipse_points(*ell), True
        else:
            try:
                pts, closed = parse_path(node.attrib['d'])
            except ValueError as exc:
                raise ValueError(f'{ident}: {exc}') from exc

        fill_rule = 'EM_SCENE_FILL_EVENODD'
        if fill != 'none':
            require(closed, f'{ident}: filled path must be closed')
            if tag == 'path':
                fr = style.get('fill-rule')
                require(fr in ('evenodd', 'nonzero'),
                        f'{ident}: filled path requires explicit fill-rule="evenodd" or "nonzero" (got {fr!r})')
                fill_rule = 'EM_SCENE_FILL_NONZERO' if fr == 'nonzero' else 'EM_SCENE_FILL_EVENODD'
            kind = 'EM_SCENE_PART_FILL'
        else:
            require(not closed, f'{ident}: closed strokes/joins are not supported')
            kind = 'EM_SCENE_PART_STRIP'

        width = number(style.get('stroke-width', '1'))
        require(0 < width <= 255 and width.is_integer(), f'{ident}: stroke width must be integer 1..255')
        opacity = number(style.get('opacity', '1'))
        require(0 < opacity <= 1 and round(opacity * 255) >= 1, f'{ident}: opacity must round to 1..255')

        clip_ref = None
        if style.get('clip-path'):
            m = re.fullmatch(r'url\(#([\w-]+)\)', style['clip-path'])
            require(m is not None, f'{ident}: unsupported clip-path syntax {style["clip-path"]!r}')
            clip_ref = m.group(1)

        shapes.append({
            'id': ident,
            'kind': kind,
            'fill_rule': fill_rule,
            'color_idx': palette.index(color) + 1,
            'texture_idx': 0,
            'point_offset': len(controls),
            'point_count': len(pts),
            'opacity': round(opacity * 255),
            'stroke_width': int(width),
            'is_ellipse': tag in ('ellipse', 'circle'),
            'ellipse': ell,
            'clip_id': clip_ref,
        })
        controls.extend(pts)

    walk(root, {})
    return vb, shapes, clips, palette, controls


def angle_label(angle):
    return format(float(angle), "g")


def compile_ik_bindings(scene, nodes, node_idx, channel_idx, bend_overrides):
    bindings, claimed = [], set()
    animated = {item.get('node') for key in ('node_bindings', 'chains') for item in scene.get(key, ())}
    animated_non_rot = (
        {item.get('node') for item in scene.get('chains', ())}
        | {item.get('node') for item in scene.get('node_bindings', ()) if item.get('attr') != 'rot'}
    )
    require(isinstance(bend_overrides, dict), 'view ik_bend must be an object')
    used_overrides = set()
    for item in scene.get('ik_bindings', ()):
        require(isinstance(item, dict) and {'nodes', 'target'} <= set(item) <=
                {'nodes', 'target', 'bend_sign'}, 'IK binding needs nodes and target channels')
        names, targets = item['nodes'], item['target']
        require(isinstance(names, list) and len(names) == 3 and all(isinstance(name, str) for name in names)
                and len(set(names)) == 3
                and set(names) <= set(node_idx), 'IK binding needs three distinct existing nodes')
        require(isinstance(targets, list) and len(targets) == 2 and all(isinstance(name, str) for name in targets)
                and set(targets) <= set(channel_idx),
                f'{names[0]}: IK target needs two existing action channels')
        require(not claimed.intersection(names)
                and not animated.intersection(names[:2])
                and names[2] not in animated_non_rot,
                f'{names[0]}: IK nodes must have a single transform driver')
        upper, lower, tip = indices = [node_idx[name] for name in names]
        require(nodes[lower]['parent'] == upper and nodes[tip]['parent'] == lower,
                f'{names[0]}: IK nodes must form a direct parent chain')
        for index in indices:
            node = nodes[index]
            require(all(node['base_' + key] == value
                        for key, value in {'tx': 0, 'ty': 0, 'rot': 0, 'sx': 1, 'sy': 1}.items())
                    and node['depth_x'] == node['depth_y'] == 0,
                    f'{node["id"]}: IK node transform must use authored pivots')
        a, b, c = (nodes[index]['pivot'] for index in indices)
        require(math.dist(a, b) >= 1 and math.dist(b, c) >= 1,
                f'{names[0]}: IK rest segments must each be at least one source pixel')
        determinant = (c[0] - a[0]) * (b[1] - a[1]) - (c[1] - a[1]) * (b[0] - a[0])
        sign = bend_overrides.get(names[0], item.get(
            'bend_sign', (1 if determinant > 0 else -1) if abs(determinant) > 1e-4 else 0))
        require(sign in (-1, 1), f'{names[0]}: straight IK rest chain needs an explicit bend_sign')
        used_overrides.add(names[0])
        claimed.update(names)
        bindings.append((*indices, *(channel_idx[name] for name in targets), sign))
    require(set(bend_overrides) <= used_overrides, 'view ik_bend references an unknown IK upper node')
    return bindings


def compile_presentation(scene, part_idx, channel_idx):
    def part(name):
        require(name in part_idx, f'presentation references unknown drawable {name!r}')
        return part_idx[name]

    def trigger(item):
        channel = item['channel']
        require(channel in channel_idx, f'presentation references unknown channel {channel!r}')
        return channel_idx[channel], number(item.get('threshold', .5))

    variants, claimed = [], set()
    for item in scene.get('exclusive_groups', []):
        channel, threshold = trigger(item)
        pair = tuple(part(item[key]) if item[key] is not None else 0xFFFF
                     for key in ('below', 'at_or_above'))
        present = set(pair) - {0xFFFF}
        require(pair[0] != pair[1] and not claimed.intersection(present),
                'exclusive group drawables must be distinct and belong to one group')
        claimed.update(present)
        variants.append((channel, threshold, *pair))

    outfits = []
    for slot, definition in scene.get('outfit_slots', {}).items():
        options = definition['options']
        require(options and 'default' not in options, f'outfit slot {slot!r} needs named alternatives')
        default = part(definition['default'])
        mapped = {skin: part(name) if name is not None else None for skin, name in options.items()}
        pieces = [default, *(idx for idx in mapped.values() if idx is not None)]
        require(len(set(pieces)) == len(pieces) and not claimed.intersection(pieces),
                f'outfit slot {slot!r}: drawables must belong to one selection group')
        claimed.update(pieces)
        outfits.append({'slot': slot, 'default': default, 'options': mapped})

    attachments, slots = [], {}
    declared_slots = scene.get('attachment_slots', {})
    require(isinstance(declared_slots, dict), 'attachment_slots must be an object')
    for slot, item in declared_slots.items():
        require(isinstance(item, dict) and re.fullmatch(r'[A-Za-z_][A-Za-z0-9_-]*', slot) and set(item) ==
                {'channel', 'threshold', 'below', 'at_or_above', 'skins'},
                f'attachment slot {slot!r} needs a selector and skin mappings')
        channel, threshold = trigger(item)
        states = (item['below'], item['at_or_above'])
        require(all(isinstance(state, str) and state for state in states) and states[0] != states[1],
                f'{slot}: selector needs two different attachment names')
        skins = item['skins']
        require(isinstance(skins, dict) and 'default' in skins,
                f'{slot}: attachment slot needs a default skin')
        compiled = {}
        for skin, choices in skins.items():
            require(skin and isinstance(choices, dict) and choices and set(choices) <= set(states)
                    and (skin != 'default' or set(choices) == set(states)),
                    f'{slot}/{skin}: map known states and supply both states in the default skin')
            compiled[skin] = [part(choices[state]) if state in choices else None for state in states]
        pieces = {piece for choices in compiled.values() for piece in choices if piece is not None}
        require(not claimed.intersection(pieces),
                f'{slot}: a drawable cannot belong to more than one selection slot')
        claimed.update(pieces)
        slots[slot] = len(attachments)
        attachments.append(dict(slot=slot, channel=channel, threshold=threshold, skins=compiled))

    def order_ref(name):
        if isinstance(name, str) and name.startswith('slot:'):
            key = name.removeprefix('slot:')
            require(key in slots, f'order rule references unknown attachment slot {key!r}')
            return MAX_PARTS + slots[key]
        return part(name)

    order = []
    for item in scene.get('order_rules', []):
        channel, threshold = trigger(item)
        move, relative = order_ref(item['part']), order_ref(item['relative_to'])
        require(move != relative and item['position'] in ('before', 'after'),
                'order rule needs two distinct references and before/after position')
        order.append((channel, threshold, move, relative, item['position'] == 'before'))

    return {'order': order, 'variants': variants, 'outfits': outfits, 'attachments': attachments}


def emit_presentation(prefix, info):
    def drawable(part):
        return 'UINT16_MAX' if part is None else str(part)

    def order_ref(part):
        return f'EM_SCENE_DRAW_ATTACHMENT_BASE + {part - MAX_PARTS}' if part >= MAX_PARTS else str(part)

    tables = {
        'order': ('em_scene_order_rule_t', [
            f'{{{ch}, {c_float(th)}, {order_ref(part)}, {order_ref(anchor)}, {str(before).lower()}}}'
            for ch, th, part, anchor, before in info['order']]),
        'variants': ('em_scene_variant_t', [
            f'{{{ch}, {c_float(th)}, {first}, {second}}}' for ch, th, first, second in info['variants']]),
        'outfits': ('em_scene_outfit_t', [
            f'{{{index}, {drawable(part)}, {c_str(name)}}}'
            for index, slot in enumerate(info['outfits'])
            for name, part in {'default': slot['default'], **slot['options']}.items()]),
        'attachments': ('em_scene_attachment_t', []),
    }
    for index, attachment in enumerate(info['attachments']):
        skins = attachment['skins']
        for skin in ('default', *(name for name in skins if name != 'default')):
            first, second = map(drawable, skins[skin])
            tables['attachments'][1].append(
                f'{{{attachment["channel"]}, {c_float(attachment["threshold"])}, {index}, '
                f'{c_str(skin)}, {{{first}, {second}}}}}')
    lines, fields = [], []
    for name, (kind, records) in tables.items():
        if not records:
            continue
        array = f'{prefix}_{name}'
        lines.extend((f'static const {kind} {array}[] = {{', *(f'    {record},' for record in records), '};'))
        count_field = {'variants': 'variant_count', 'outfits': 'outfit_count',
                       'attachments': 'attachment_count'}.get(name, 'order_count')
        fields.append(f'    .{name} = {array}, .{count_field} = {len(records)},')
    if fields:
        lines.extend((f'static const em_scene_presentation_t {prefix}_presentation = {{', *fields, '};'))
    return lines


def _portrait_face(config, nodes, channels, inputs):
    """Resolve an authored vector mouth and optional portrait expressions into the existing EMS1 face descriptor."""
    if config is None:
        return None
    require(config.get('head') in nodes and 'mouth_open' in channels and 'talk_level' in inputs,
            'portrait_mouth needs a head node, mouth_open channel and talk_level input')
    face = {f'ch_{name}': 0xffff for name in
            'body_lean squash head_y yaw roll gaze_x gaze_y eye_open eye_smile wink_r mouth_open mouth_smile blush look_scale press_react arm_in_front brow_raise brow_inner_raise'.split()}
    face.update(dict.fromkeys(
        'head_yaw_px head_bg_yaw_gain head_bangs_yaw_gain head_yaw_sx_loss eye_yaw_px gaze_x_px gaze_y_px eye_open_threshold eye_happy_threshold tilt_look_gain blush_rx blush_ry blush_max_alpha eye_half_w eye_stroke'.split(), 0))
    raw_eyes = config.get('eye_centers')
    eyes = [
        dict(eye_node_idx=-1, iris_node_idx=-1,
             center=vector(raw_eyes[i]) if raw_eyes and len(raw_eyes) == 2 else [0, 0],
             eyelid_part=0, brow_part=0)
        for i in range(2)
    ]
    width = number(config['half_width'])
    require(width > 0, 'portrait mouth width must be positive')
    raw_cheeks = config.get('cheeks')
    cheeks = [vector(raw_cheeks[0]), vector(raw_cheeks[1])] if raw_cheeks and len(raw_cheeks) == 2 else [[0, 0], [0, 0]]
    has_blush = raw_cheeks is not None and 'blush' in channels
    blush_rx = number(config.get('blush_rx', max(4.0, width * 1.15))) if has_blush else 0
    blush_ry = number(config.get('blush_ry', max(2.5, width * 0.65))) if has_blush else 0
    eye_half_w = number(config.get('eye_half_w', max(4.0, width * 1.1))) if has_blush else 0
    torso_name = config.get('torso')
    if torso_name is not None:
        require(torso_name in nodes, f'portrait_mouth torso references unknown node {torso_name!r}')
    torso_idx = nodes[torso_name] if torso_name is not None else -1
    return dict(face, tapered_lids=config.get("tapered_lids", False), eyes=eyes, head_node_idx=nodes[config['head']], torso_node_idx=torso_idx,
                bangs_node_idx=-1, arm_l_node_idx=-1, arm_r_node_idx=-1,
                mouth=vector(config['center']), cheeks=cheeks,
                pointer_radius=number(config.get("pointer_radius", 1)), look_rate=10,
                tilt_look_gain=number(config.get('tilt_look_gain', 0)),
                head_yaw_sx_loss=number(config.get('head_yaw_sx_loss', 0)),
                eye_yaw_px=number(config.get('eye_yaw_px', 0)),
                ch_head_y=channels.get('head_y', 0xffff),
                ch_yaw=channels.get('yaw', 0xffff),
                ch_roll=channels.get('roll', 0xffff),
                ch_body_lean=channels.get('body_lean', 0xffff),
                ch_eye_open=channels.get('eye_open', 0xffff),
                ch_eye_smile=channels.get('eye_smile', 0xffff),
                ch_wink_r=channels.get('wink_r', 0xffff),
                eye_open_threshold=0.45,
                eye_happy_threshold=0.45,
                ch_blush=channels.get('blush', 0xffff) if has_blush else 0xffff,
                ch_mouth_open=channels['mouth_open'],
                ch_mouth_smile=channels.get('mouth_smile', 0xffff),
                in_talk_level=inputs['talk_level'],
                ch_squash=channels.get('squash',0xffff), head_squash_y_gain=.012,
                ch_press_react=channels.get('press_react',0xffff),
                blush_rx=blush_rx, blush_ry=blush_ry,
                blush_max_alpha=150 if has_blush else 0,
                eye_half_w=eye_half_w,
                mouth_closed_half_w=width, mouth_closed_stroke=1, mouth_open_stroke=1,
                mouth_line_color=0x5106, mouth_in_color=0x7229, tongue_color=0xdbd0,
                lash_color=0, blush_color=0xfb54 if has_blush else 0)


def compile_springs(specs, channel_idx):
    # Channel-driven 2nd-order springs.
    springs = []
    for sp in specs:
        out_ch = sp.get('out')
        require(out_ch in channel_idx, f'Spring references unknown out channel {out_ch!r}')
        omega = number(sp.get('omega', 0.0))
        zeta = number(sp.get('zeta', 0.0))
        require(omega > 0.0 and zeta >= 0.0, f'Spring {out_ch!r}: invalid omega/zeta ({omega}, {zeta})')
        osc_amp = number(sp.get('osc_amp', 0.0))
        osc_freq = number(sp.get('osc_freq', 0.0))
        raw_terms = sp.get('terms', [])
        require(isinstance(raw_terms, list) and len(raw_terms) <= MAX_SPRING_TERMS,
                f'Spring {out_ch!r}: term count exceeds {MAX_SPRING_TERMS}')
        terms = []
        for tm in raw_terms:
            tch = tm.get('channel')
            require(tch in channel_idx, f'Spring {out_ch!r}: unknown term channel {tch!r}')
            terms.append((channel_idx[tch], number(tm.get('weight', 1.0)), bool(tm.get('abs', False))))
        springs.append({
            'out_channel_idx': channel_idx[out_ch],
            'omega': omega,
            'zeta': zeta,
            'osc_amp': osc_amp,
            'osc_freq': osc_freq,
            'terms': terms,
        })
    require(len(springs) <= MAX_SPRINGS, f'Spring count {len(springs)} exceeds {MAX_SPRINGS}')

    return springs


def _compile_view_ir(scene_path: Path, svg_override: Path | None = None, *,
                     view_angle: float | None = None, normalize_svg: bool = False,
                     scene_doc: dict | None = None):
    scene_path = Path(scene_path).resolve()
    scene_bytes = (scene_path.read_bytes() if scene_doc is None else
                   json.dumps(scene_doc, ensure_ascii=False).encode("utf-8"))
    scene = json.loads(scene_bytes)
    require(scene.get('schema') == 'motion.scene/1',
            f'Unsupported scene schema {scene.get("schema")!r}; expected "motion.scene/1"')

    views = scene.get('views')
    view_spec = None
    if views is not None:
        require(isinstance(views, dict) and '0' in views, 'views must define a 0° reference')
        require(all(re.fullmatch(r'(?:0|[1-9][0-9]{0,2})(?:\.[0-9]{0,2}[1-9])?', key)
                    and float(key) < 360 for key in views),
                'view keys must be angles from 0 up to 360 with at most three decimals')
        view_angle = 0.0 if view_angle is None else float(view_angle)
        view_spec = views.get(angle_label(view_angle))
        require(isinstance(view_spec, dict) and set(view_spec) <=
                {'svg', 'part_map', 'pivots', 'draw_order', 'ik_bend', 'required_draw_order',
                 'absent_parts', 'anchor_blends'},
                f'{view_angle}°: invalid authored view fields')
        require(not svg_override and 'svg' not in scene, 'use views or a single SVG input')
    else:
        require(view_angle is None, 'view angle requires a scene with views')
        view_angle = 0.0

    if svg_override is not None:
        svg_path = Path(svg_override).resolve()
    else:
        svg_name = (view_spec if view_spec is not None else scene).get('svg')
        require(isinstance(svg_name, str) and svg_name, 'Scene missing "svg" file reference')
        svg_path = (scene_path.parent / svg_name).resolve()
        require(svg_path.parent == scene_path.parent, 'SVG path escapes asset directory')

    do_norm = bool(normalize_svg or scene.get('normalize_svg', False))
    vb, shapes, svg_clips, palette, controls = parse_svg(svg_path, normalize=do_norm)
    require(len(shapes) > 0 and len(shapes) <= MAX_PARTS,
            f'Part count {len(shapes)} out of 1..{MAX_PARTS}')
    require(len(controls) > 0 and len(controls) <= MAX_POINTS,
            f'Point count {len(controls)} out of 1..{MAX_POINTS}')
    require(len(palette) <= MAX_PALETTE,
            f'Palette size {len(palette)} exceeds {MAX_PALETTE}')

    if view_spec is not None and 'part_map' in view_spec:
        part_map = view_spec['part_map']
        original_ids = {shape['id'] for shape in shapes}
        require(isinstance(part_map, dict) and set(part_map) <= original_ids
                and all(isinstance(name, str) and re.fullmatch(r'[A-Za-z_][A-Za-z0-9_-]*', name)
                        for name in part_map.values()),
                f'{view_angle}°: part_map needs known SVG IDs and valid stable drawable IDs')
        for shape in shapes:
            shape['id'] = part_map.get(shape['id'], shape['id'])
        require(len({shape['id'] for shape in shapes}) == len(shapes),
                f'{view_angle}°: part_map produces duplicate drawable IDs')
        svg_clips = {clip: part_map.get(part, part) for clip, part in svg_clips.items()}
    if view_spec is not None and 'draw_order' in view_spec:
        order = view_spec['draw_order']
        by_id = {part['id']: part for part in shapes}
        require(isinstance(order, list) and all(isinstance(name, str) for name in order)
                and len(order) == len(shapes) and set(order) == set(by_id),
                f'{view_angle}°: draw_order must list every drawable exactly once')
        shapes = [by_id[part] for part in order]
    part_idx = {s['id']: i for i, s in enumerate(shapes)}
    absent_parts = view_spec.get('absent_parts', []) if view_spec is not None else []
    known_parts = {node.get('part') for node in scene.get('nodes', [])}
    require(isinstance(absent_parts, list) and all(isinstance(part, str) for part in absent_parts)
            and len(set(absent_parts)) == len(absent_parts)
            and set(absent_parts) <= known_parts and not set(absent_parts).intersection(part_idx),
            f'{view_angle}°: absent_parts must name distinct scene parts without artwork in this view')
    absent_parts = set(absent_parts)
    if view_spec is not None and 'required_draw_order' in view_spec:
        pairs = view_spec['required_draw_order']
        require(isinstance(pairs, list), f'{view_angle}°: required_draw_order must contain drawable pairs')
        for pair in pairs:
            require(isinstance(pair, list) and len(pair) == 2 and
                    all(isinstance(name, str) and name in part_idx for name in pair),
                    f'{view_angle}°: unknown drawable in required_draw_order {pair!r}')
            back, front = pair
            require(part_idx[back] < part_idx[front], f'{view_angle}°: {back} must draw behind {front}')

    # Validate & decode textures.
    textures = []
    tex_hashes = []
    image_buffers = {}
    for shape in shapes:
        if not (image := shape.get('image')):
            continue
        if image not in image_buffers:
            path = (svg_path.parent / image).resolve()
            require(path.parent == svg_path.parent, f'{shape["id"]}: PNG escapes the SVG directory')
            tw, th, tdata = png_pixels(path, max_dimension=SCENE_IMAGE_LIMIT)
            texture_idx = len(textures) + 1
            textures.append((texture_idx, shape['id'], tw, th, tdata))
            tex_hashes.append(path.read_bytes())
            image_buffers[image] = texture_idx
        shape['texture_idx'] = image_buffers[image]
    for tex in scene.get('textures', []):
        pid = tex.get('part')
        require(pid in part_idx, f'Texture references unknown part {pid!r}')
        s = shapes[part_idx[pid]]
        require(s['kind'] == 'EM_SCENE_PART_STRIP',
                f'Texture on part {pid!r} requires stroke strip part')
        tpath = (scene_path.parent / tex['file']).resolve()
        require(tpath.parent == scene_path.parent, f'Texture {tex["file"]!r} escapes asset directory')
        tw, th, tdata = png_pixels(tpath)
        textures.append((len(textures) + 1, pid, tw, th, tdata))
        tex_hashes.append(tpath.read_bytes())
        s['color_idx'] = 0
        s['texture_idx'] = len(textures)
    require(len(textures) <= MAX_TEXTURES, f'Texture count {len(textures)} exceeds {MAX_TEXTURES}')

    # Validate & compile action graph.
    action_doc = {
        'schema': 'motion.actions/1',
        'viewbox': [int(vb[0]), int(vb[1]), int(vb[2]), int(vb[3])],
        'inputs': scene.get('inputs', []),
        'channels': scene.get('channels', []),
        'actions': scene.get('actions', []),
        'layers': scene.get('layers', []),
        'bindings': scene.get('bindings', []),
        'events': scene.get('events', []),
    }
    motion_bytes = b''
    if 'motion' in scene:
        motion = (scene_path.parent / scene['motion']).resolve()
        require(motion.parent == scene_path.parent, 'Motion file escapes asset directory')
        motion_bytes = motion.read_bytes()
        motion_doc = json.loads(motion_bytes)
        keys = {'inputs', 'channels', 'actions', 'layers', 'bindings', 'events'}
        require(motion_doc.get('schema') == 'motion.actions/1' and not keys.intersection(scene),
                'External motion must be motion.actions/1 and cannot overlap inline motion fields')
        action_doc.update({key: motion_doc[key] for key in keys if key in motion_doc})
    input_idx = {item['id']: i for i, item in enumerate(action_doc['inputs'])}
    channel_idx = {item['id']: i for i, item in enumerate(action_doc['channels'])}
    for b in action_doc['bindings']:
        if b.get('operation') == 'eye-open-product':
            tgt = b['target']
            if tgt not in channel_idx:
                channel_idx[tgt] = len(channel_idx)
    event_idx = {item['id']: i for i, item in enumerate(action_doc['events'])}
    presentation = compile_presentation(scene, part_idx, channel_idx) if any(
        key in scene for key in ('order_rules', 'exclusive_groups', 'outfit_slots', 'attachment_slots')) else None

    # Validate & build scene nodes.
    raw_nodes = scene.get('nodes', [])
    require(0 < len(raw_nodes) <= MAX_NODES,
            f'Node count {len(raw_nodes)} out of 1..{MAX_NODES}')
    node_idx = {}
    for i, nd in enumerate(raw_nodes):
        nid = nd.get('id')
        require(nid and nid not in node_idx, f'Invalid or duplicate node ID {nid!r}')
        node_idx[nid] = i

    view_pivots = view_spec.get('pivots', {}) if view_spec is not None else {}
    require(isinstance(view_pivots, dict) and set(view_pivots) <= set(node_idx),
            f'{view_angle}°: view pivots reference unknown nodes')
    nodes = []
    bound_parts = set()
    clip_nodes = {}
    for i, nd in enumerate(raw_nodes):
        nid = nd['id']
        parent_id = nd.get('parent')
        if parent_id is None:
            p_i = -1
        else:
            require(parent_id in node_idx, f'Node {nid!r}: unknown parent {parent_id!r}')
            p_i = node_idx[parent_id]

        part_id = nd.get('part')
        if part_id is None or part_id in absent_parts:
            pt_i = -1
        else:
            require(part_id in part_idx, f'Node {nid!r}: unknown part {part_id!r}')
            require(part_id not in bound_parts, f'Node {nid!r}: part {part_id!r} bound multiple times')
            bound_parts.add(part_id)
            pt_i = part_idx[part_id]

        pivot = vector(view_pivots.get(nid, nd.get('pivot', [0.0, 0.0])))
        mask_size = nd.get('mask_size')
        if mask_size is not None:
            ms = vector(mask_size)
            mw, mh = int(ms[0]), int(ms[1])
            require(mw > 0 and mh > 0 and mw <= 256 and mh <= 256,
                    f'Node {nid!r}: invalid mask_size {mask_size!r}')
            require(pt_i >= 0 and shapes[pt_i]['is_ellipse'],
                    f'Node {nid!r}: clip mask node must bind an ellipse part')
            clip_nodes[nid] = (i, mw, mh)
        else:
            mw, mh = 0, 0

        nodes.append({
            'id': nid,
            'parent': p_i,
            'part_idx': pt_i,
            'clip_by_id': nd.get('clip_by'),
            'clip_node_idx': -1,
            'mask_w': mw,
            'mask_h': mh,
            'pivot': pivot,
            'base_tx': number(nd.get('tx', 0.0)),
            'base_ty': number(nd.get('ty', 0.0)),
            'base_rot': number(nd.get('rot', 0.0)),
            'base_sx': number(nd.get('sx', 1.0)),
            'base_sy': number(nd.get('sy', 1.0)),
            'depth_x': number(nd.get('depth_x', 0.0)),
            'depth_y': number(nd.get('depth_y', 0.0)),
        })

    require(len(clip_nodes) <= MAX_CLIPS, f'Clip mask count {len(clip_nodes)} exceeds {MAX_CLIPS}')
    require(bound_parts == set(part_idx),
            f'Unbound SVG parts: {sorted(set(part_idx) - bound_parts)}')

    # Cycle detection in parent hierarchy.
    for start in range(len(nodes)):
        seen = set()
        cur = start
        while cur >= 0:
            require(cur not in seen, f'Hierarchy cycle involving node {nodes[cur]["id"]!r}')
            seen.add(cur)
            cur = nodes[cur]['parent']

    # Resolve & validate clip references (including SVG clip-path consistency and clip cycles).
    for nd in nodes:
        cid = nd['clip_by_id']
        if cid is not None:
            require(cid in clip_nodes,
                    f'Node {nd["id"]!r}: clip_by {cid!r} must reference a node with mask_size')
            require(cid != nd['id'], f'Node {nd["id"]!r}: self-clipping is not allowed')
            nd['clip_node_idx'] = clip_nodes[cid][0]
            require(nodes[nd['clip_node_idx']]['clip_by_id'] is None,
                    f'Node {nd["id"]!r}: nested/chained clip_by on {cid!r} is not supported')
        if nd['part_idx'] >= 0:
            svg_clip_id = shapes[nd['part_idx']]['clip_id']
            if svg_clip_id is not None:
                require(svg_clip_id in svg_clips, f'Part {shapes[nd["part_idx"]]["id"]!r}: missing SVG clipPath {svg_clip_id!r}')
                expected_part = svg_clips[svg_clip_id]
                require(nd['clip_node_idx'] >= 0 and
                        shapes[nodes[nd['clip_node_idx']]['part_idx']]['id'] == expected_part,
                        f'Node {nd["id"]!r}: SVG clipPath #{svg_clip_id} targets {expected_part!r}, mismatch with clip_by {cid!r}')

    # Node bindings.
    node_bindings = []
    for nb in scene.get('node_bindings', []):
        attr = nb.get('attr')
        require(attr in ATTR_MAP, f'Unsupported node_binding attr {attr!r}')
        ch_id = nb.get('channel')
        require(ch_id in channel_idx, f'node_binding references unknown channel {ch_id!r}')
        nid = nb.get('node')
        if attr in ('parallax_x', 'parallax_y'):
            require(nid is None, f'{attr} binding must have node=null')
            ni = -1
        else:
            require(nid in node_idx, f'node_binding references unknown node {nid!r}')
            ni = node_idx[nid]
            if attr == 'sy_min_px':
                pt_i = nodes[ni]['part_idx']
                require(pt_i >= 0 and shapes[pt_i]['is_ellipse'],
                        f'node_binding sy_min_px on {nid!r} requires ellipse part')
        node_bindings.append((
            ni,
            ATTR_MAP[attr],
            channel_idx[ch_id],
            number(nb.get('scale', 1.0)),
            number(nb.get('bias', 0.0)),
            nb.get('additive', False),
        ))
        require(type(node_bindings[-1][-1]) is bool, 'node_binding additive must be a boolean')

    ik_bindings = compile_ik_bindings(scene, nodes, node_idx, channel_idx,
                                      view_spec.get('ik_bend', {}) if view_spec else {})

    anchor_blends = []
    last_second = {}
    weighted_nodes = set()
    absent_nodes = {node['id'] for node in scene['nodes'] if node.get('part') in absent_parts}
    declared_blends = scene.get('anchor_blends', [])
    require(isinstance(declared_blends, list), 'anchor_blends must be an array')
    if view_spec is not None and 'anchor_blends' in view_spec:
        view_blends = view_spec['anchor_blends']
        require(isinstance(view_blends, list), f'{view_angle}°: view anchor_blends must be an array')
        declared_blends = list(declared_blends) + list(view_blends)
    for binding in declared_blends:
        require(isinstance(binding, dict) and set(binding) in (
                    {'node', 'anchors', 'axis'}, {'node', 'anchors', 'weight_channel'}),
                'anchor blend needs a drawable node, two anchors and an axis or weight_channel')
        name, anchors = binding['node'], binding['anchors']
        require(isinstance(name, str) and name in node_idx and name not in clip_nodes
                and (nodes[node_idx[name]]['part_idx'] >= 0 or name in absent_nodes),
                f'{name}: anchor blend needs a valid drawable node')
        require(isinstance(anchors, list) and len(anchors) == 2
                and all(isinstance(anchor, str) and anchor in node_idx for anchor in anchors)
                and len(set(anchors + [name])) == 3, f'{name}: invalid anchor nodes')
        weight_channel = 0
        if 'weight_channel' in binding:
            channel = binding['weight_channel']
            require(isinstance(channel, str) and channel in channel_idx
                    and (name not in last_second or name in weighted_nodes),
                    f'{name}: weight_channel must name a channel and cannot mix with axis blends')
            weight_channel = channel_idx[channel] + 1
            weighted_nodes.add(name)
            a, b = (0.0, 0.0), (0.0, 0.0)
        else:
            require(name not in weighted_nodes, f'{name}: axis blends cannot mix with weighted blends')
            axis = binding['axis']
            require(isinstance(axis, list) and len(axis) == 2, f'{name}: invalid anchor blend axis')
            a, b = map(vector, axis)
            require(math.dist(a, b) >= 1, f'{name}: anchor blend axis must be at least one unit')
        if name in last_second:
            require(last_second[name] == anchors[0],
                    f'{name}: chained anchor_blends must connect {last_second[name]!r} -> {anchors[0]!r}')
        last_second[name] = anchors[1]
        if name not in absent_nodes:
            anchor_blends.append((node_idx[name], *(node_idx[anchor] for anchor in anchors),
                                  a, b, weight_channel))

    # Deformers.
    deformers = []
    morph_deltas = []
    for df in scene.get('deformers', []):
        kind = df.get('kind')
        nid = df.get('node')
        require(nid in node_idx and (nodes[node_idx[nid]]['part_idx'] >= 0 or nid in absent_nodes),
                f'Deformer references invalid or partless node {nid!r}')
        ni = node_idx[nid]
        pt_i = nodes[ni]['part_idx']
        ch_id = df.get('channel')
        require(ch_id in channel_idx, f'Deformer references unknown channel {ch_id!r}')
        if nid in absent_nodes and kind in ('curve_spring', 'morph'):
            continue
        if kind == 'curve_spring':
            disp = vector(df.get('displacement', [0.0, 0.0]))
            pwr = vector(df.get('power', [2.0, 1.0]))
            deformers.append({
                'kind': 'EM_SCENE_DEFORM_CURVE_SPRING',
                'node_idx': ni,
                'channel_idx': channel_idx[ch_id],
                'disp_x': disp[0],
                'disp_y': disp[1],
                'x_pow': pwr[0],
                'y_pow': pwr[1],
                'morph_offset': 0,
                'morph_count': 0,
                'morph_scale': 0.0,
            })
        elif kind == 'morph':
            raw_deltas = df.get('deltas')
            expected_pts = shapes[pt_i]['point_count']
            require(isinstance(raw_deltas, list) and len(raw_deltas) == expected_pts,
                    f'Morph deformer on {nid!r} requires {expected_pts} delta points')
            m_scale = number(df.get('scale', 1.0))
            m_off = len(morph_deltas)
            for pt in raw_deltas:
                morph_deltas.append(vector(pt))
            require(len(morph_deltas) <= 65535, 'Total morph_deltas exceeds uint16_t')
            deformers.append({
                'kind': 'EM_SCENE_DEFORM_MORPH',
                'node_idx': ni,
                'channel_idx': channel_idx[ch_id],
                'disp_x': 0.0,
                'disp_y': 0.0,
                'x_pow': 0.0,
                'y_pow': 0.0,
                'morph_offset': m_off,
                'morph_count': expected_pts,
                'morph_scale': m_scale,
            })
        else:
            raise ValueError(f'Unsupported deformer kind {kind!r} (expected "curve_spring" or "morph")')

    # Filters.
    filters = []
    for flt in scene.get('filters', []):
        kind = flt.get('kind')
        if kind == 'look_smooth':
            outs = flt.get('out', [])
            require(len(outs) == 2 and all(o in input_idx for o in outs),
                    f'look_smooth filter invalid out inputs {outs!r}')
            ifreq = vector(flt.get('idle_freq', [0.0, 0.0]))
            iamp = vector(flt.get('idle_amp', [0.0, 0.0]))
            require(all(abs(v) <= 1.0 for v in iamp), 'look_smooth idle_amp must be <= 1')
            rate = number(flt.get('rate', 10.0))
            require(rate > 0, 'look_smooth rate must be > 0')
            filters.append((
                'EM_SCENE_FILTER_LOOK_SMOOTH', 0, 0,
                input_idx[outs[0]], input_idx[outs[1]],
                rate, ifreq[0], iamp[0], ifreq[1], iamp[1],
            ))
        elif kind == 'osc_sin':
            out_id = flt.get('out')
            require(out_id in input_idx, f'osc_sin unknown out input {out_id!r}')
            filters.append((
                'EM_SCENE_FILTER_OSC_SIN', 0, 0,
                input_idx[out_id], 0,
                number(flt.get('freq', 1.0)),
                number(flt.get('amp', 0.0)),
                number(flt.get('phase', 0.0)),
                0.0, 0.0,
            ))
        elif kind == 'spring':
            ins = flt.get('inputs', [])
            require(len(ins) == 2 and all(i in input_idx for i in ins),
                    f'spring filter requires 2 valid inputs, got {ins!r}')
            out_id = flt.get('out')
            require(out_id in input_idx, f'spring filter unknown out input {out_id!r}')
            stiff = number(flt.get('stiffness', 50.0))
            damp = number(flt.get('damping', 7.0))
            require(0 < stiff <= 1000 and 0 < damp <= 100, 'spring stiffness/damping out of range')
            gains = vector(flt.get('gains', [0.0, 0.0]))
            filters.append((
                'EM_SCENE_FILTER_SPRING', input_idx[ins[0]], input_idx[ins[1]],
                input_idx[out_id], 0,
                stiff, damp, gains[0], gains[1], 0.0,
            ))
        elif kind == 'periodic_event':
            evs = flt.get('events', [])
            require(len(evs) == 2 and all(e in event_idx for e in evs),
                    f'periodic_event requires 2 valid event IDs, got {evs!r}')
            period = number(flt.get('period', 1.0))
            delay = number(flt.get('delay', 0.0))
            require(period > 0 and 0 <= delay < period, 'periodic_event invalid period/delay')
            filters.append((
                'EM_SCENE_FILTER_PERIODIC_EVENT', event_idx[evs[0]], event_idx[evs[1]],
                0, 0, period, delay, 0.0, 0.0, 0.0,
            ))
        else:
            raise ValueError(f'Unsupported filter kind {kind!r}')
    require(len(filters) <= MAX_FILTERS, f'Filter count {len(filters)} exceeds {MAX_FILTERS}')

    springs = compile_springs(scene.get('springs', []), channel_idx)

    # World-space 2-bone IK and spring chains.
    def opt_ch(obj, key, ctx):
        val = obj.get(key)
        if val is None:
            return 0xFFFF
        require(val in channel_idx, f'{ctx}: unknown channel {val!r} for {key}')
        return channel_idx[val]

    chains = []
    chain_nodes = set()
    for ch in scene.get('chains', []):
        kind = ch.get('kind')
        require(kind in ('ik2', 'spring'), f'Unsupported chain kind {kind!r} (expected "ik2" or "spring")')
        nid = ch.get('node')
        require(nid in node_idx and nodes[node_idx[nid]]['part_idx'] >= 0,
                f'Chain references invalid or partless node {nid!r}')
        require(nid not in chain_nodes, f'Duplicate chain targeting node {nid!r}')
        chain_nodes.add(nid)
        parent_id = ch.get('parent')
        if parent_id is None:
            p_ni = -1
        else:
            require(parent_id in node_idx, f'Chain {nid!r}: unknown parent {parent_id!r}')
            p_ni = node_idx[parent_id]
        aux_id = ch.get('aux')
        if aux_id is None:
            a_ni = -1
        else:
            require(aux_id in node_idx, f'Chain {nid!r}: unknown aux {aux_id!r}')
            a_ni = node_idx[aux_id]
        raw_rest = ch.get('rest')
        require(isinstance(raw_rest, list) and len(raw_rest) == 3,
                f'Chain {nid!r}: rest must be 3 [x, y] points')
        rest = [vector(p) for p in raw_rest]
        l1 = math.hypot(rest[1][0] - rest[0][0], rest[1][1] - rest[0][1])
        l2 = math.hypot(rest[2][0] - rest[1][0], rest[2][1] - rest[1][1])
        require(l1 > 1e-4 and l2 > 1e-4, f'Chain {nid!r}: rest bone lengths must be > 0')

        side = int(ch.get('side', 1))
        require(side in (-1, 0, 1), f'Chain {nid!r}: side must be -1, 0, or 1')
        ra = vector(ch.get('raise_angles_deg', [0.0, 0.0]))
        sw = vector(ch.get('swing_deg', [0.0, 0.0]))
        chains.append({
            'kind': 'EM_SCENE_CHAIN_IK2' if kind == 'ik2' else 'EM_SCENE_CHAIN_SPRING',
            'node_idx': node_idx[nid],
            'parent_node_idx': p_ni,
            'aux_node_idx': a_ni,
            'rest': rest,
            'rigid_end': bool(ch.get('rigid_end', False)),
            'side': side,
            'bend_sign': number(ch.get('bend_sign', 1.0)),
            'ik_mix': number(ch.get('ik_mix', 1.0)),
            'ch_tgt_x': opt_ch(ch, 'target_x', f'Chain {nid!r}'),
            'ch_tgt_y': opt_ch(ch, 'target_y', f'Chain {nid!r}'),
            'ch_raise': opt_ch(ch, 'raise', f'Chain {nid!r}'),
            'ch_swing': opt_ch(ch, 'swing', f'Chain {nid!r}'),
            'raise_angles_deg': ra,
            'swing_deg': sw,
            'ch_shoe_level': opt_ch(ch, 'shoe_level', f'Chain {nid!r}'),
            'shoe_sock_y': number(ch.get('shoe_sock_y', 0.0)),
            'shoe_sole_y': number(ch.get('shoe_sole_y', 0.0)),
            'ch_spring': opt_ch(ch, 'channel', f'Chain {nid!r}'),
            'p1_aux_mix': number(ch.get('p1_aux_mix', 0.0)),
            'p2_aux_mix': number(ch.get('p2_aux_mix', 0.0)),
            'p1_dx_gain': number(ch.get('p1_dx_gain', 0.0)),
            'p1_dy_gain': number(ch.get('p1_dy_gain', 0.0)),
            'p2_dx_gain': number(ch.get('p2_dx_gain', 0.0)),
            'p2_dy_gain': number(ch.get('p2_dy_gain', 0.0)),
            'p2_abs_dx_gain': number(ch.get('p2_abs_dx_gain', 0.0)),
            'p2_abs_dy_gain': number(ch.get('p2_abs_dy_gain', 0.0)),
        })

    # View & Pointer settings.
    view = scene.get('view', {})
    v_center = vector(view.get('center', [vb[2] * 0.5, vb[3] * 0.5]))
    v_scale = number(view.get('scale', 1.0))
    require(0.25 <= v_scale <= 2.0, f'view.scale {v_scale} out of 0.25..2.0')
    stroke_def = int(view.get('default_stroke_width', 2))

    ptr = scene.get('pointer', {})
    p_pivot = vector(ptr.get('pivot', [vb[2] * 0.5, vb[3] * 0.5]))
    p_extent = vector(ptr.get('extent', [vb[2] * 0.5, vb[3] * 0.5]))
    require(min(p_extent) > 0, 'pointer.extent must be positive')
    rel = ptr.get('release_event')
    if rel:
        require(rel.get('left') in event_idx and rel.get('right') in event_idx,
                'pointer.release_event references unknown event')
        ptr_rule = (True, number(rel.get('split_x', p_pivot[0])),
                    event_idx[rel['left']], event_idx[rel['right']])
    else:
        ptr_rule = (False, 0.0, 0, 0)

    digest = hashlib.sha256(
        svg_path.read_bytes() + scene_bytes + b''.join(tex_hashes) + motion_bytes
        + (angle_label(view_angle).encode() if view_spec is not None else b'')
    ).hexdigest()

    return {
        'scene': scene,
        'scene_path': scene_path,
        'profile_expressions': scene.get('profile_expressions', []),
        'face': _portrait_face(scene.get('portrait_mouth'), node_idx, channel_idx, input_idx),
        'svg_path': svg_path,
        'view_angle': view_angle,
        'view_skin': str(view_spec.get('skin', '') or '') if view_spec is not None else '',
        'action_doc': action_doc,
        'vb': vb,
        'shapes': shapes,
        'palette': palette,
        'controls': controls,
        'textures': textures,
        'image_buffers': image_buffers,
        'nodes': nodes,
        'clip_nodes': clip_nodes,
        'node_bindings': node_bindings,
        'ik_bindings': ik_bindings,
        'anchor_blends': anchor_blends,
        'deformers': deformers,
        'morph_deltas': morph_deltas,
        'filters': filters,
        'springs': springs,
        'chains': chains,
        'v_center': v_center,
        'v_scale': v_scale,
        'stroke_def': stroke_def,
        'p_pivot': p_pivot,
        'p_extent': p_extent,
        'ptr_rule': ptr_rule,
        'presentation': presentation,
        'digest': digest,
    }


def compile_scene(scene_path: Path, svg_override: Path | None = None, prefix: str | None = None,
                  *, view_angle: float | None = None, normalize_svg: bool = False):
    ir = _compile_view_ir(scene_path, svg_override=svg_override, view_angle=view_angle, normalize_svg=normalize_svg)
    scene = ir['scene']
    scene_path = ir['scene_path']
    svg_path = ir['svg_path']
    action_doc = ir['action_doc']
    vb = ir['vb']
    shapes = ir['shapes']
    palette = ir['palette']
    controls = ir['controls']
    textures = ir['textures']
    image_buffers = ir['image_buffers']
    nodes = ir['nodes']
    clip_nodes = ir['clip_nodes']
    node_bindings = ir['node_bindings']
    ik_bindings = ir['ik_bindings']
    anchor_blends = ir['anchor_blends']
    deformers = ir['deformers']
    morph_deltas = ir['morph_deltas']
    filters = ir['filters']
    springs = ir['springs']
    chains = ir['chains']
    v_center = ir['v_center']
    v_scale = ir['v_scale']
    stroke_def = ir['stroke_def']
    p_pivot = ir['p_pivot']
    p_extent = ir['p_extent']
    ptr_rule = ir['ptr_rule']
    presentation = ir['presentation']
    digest = ir['digest']

    if not prefix:
        prefix = re.sub(r'[^A-Za-z0-9_]+', '_', scene.get('id', scene_path.stem)).strip('_').lower() + '_scene'
    lo_prefix = prefix.lower()
    up_prefix = c_ident(prefix)

    act_prefix = f'{lo_prefix}_actions'
    act_header, act_report = compile_actions(action_doc, prefix=act_prefix)

    def fmt_opt_ch(val):
        return 'UINT16_MAX' if val == 0xFFFF else f'{val}U'

    # Emit single self-contained C header.
    lines = [
        f'/* Generated by tools/compile_scene.py from {scene_path.name} + {svg_path.name}. Do not edit. */',
        '#pragma once',
        '#include "emote_motion/widget/em_scene_asset.h"',
        '',
        f'#define {up_prefix}_ASSET_SHA256 "{digest}"',
        '',
        act_header.rstrip(),
        '',
    ]

    if palette:
        lines.append(f'static const uint32_t {lo_prefix}_palette[] = {{')
        lines.append('    ' + ', '.join(f'0x{c:06x}U' for c in palette))
        lines.append('};')

    for idx, pid, tw, th, tdata in textures:
        lines.append(f'/* Texture {idx}: {pid} ({tw}x{th} RGB565A8) */')
        lines.append(f'_Alignas(4) static const uint8_t {lo_prefix}_tex{idx}_data[] = {{')
        for off in range(0, len(tdata), 24):
            lines.append('    ' + ', '.join(f'0x{b:02x}' for b in tdata[off:off + 24]) + ',')
        lines.append('};')
        lines.append(f'static const em_image_dsc_t {lo_prefix}_tex{idx}_img = {{')
        lines.append(f'    .header = {{.magic = 0x19U, .cf = EM_COLOR_FORMAT_RGB565A8, .w = {tw}U, .h = {th}U, .stride = {tw * 2}U}},')
        lines.append(f'    .data_size = sizeof({lo_prefix}_tex{idx}_data),')
        lines.append(f'    .data = {lo_prefix}_tex{idx}_data,')
        lines.append('};')
    if textures:
        lines.append(f'static const em_motion_resource_t {lo_prefix}_resources[] = {{')
        for idx, *_rest in textures:
            lines.append(f'    {{.image = &{lo_prefix}_tex{idx}_img}},')
        lines.append('};')

    lines.append(f'static const em_scene_point_t {lo_prefix}_rest_points[] = {{')
    for x, y in controls:
        lines.append(f'    {{{c_float(x)}, {c_float(y)}}},')
    lines.append('};')

    lines.append(f'static const em_scene_part_t {lo_prefix}_parts[] = {{')
    for s in shapes:
        ell_str = ', '.join(c_float(v) for v in s['ellipse'])
        lines.append(
            f'    {{.id = {c_str(s["id"])}, .kind = {s["kind"]}, .fill_rule = {s["fill_rule"]}, '
            f'.color_idx = {s["color_idx"]}U, .texture_idx = {s["texture_idx"]}U, '
            f'.point_offset = {s["point_offset"]}U, .point_count = {s["point_count"]}U, '
            f'.mesh_cols = {int(s.get("mesh_cols", 0))}U, .mesh_rows = {int(s.get("mesh_rows", 0))}U, '
            f'.opacity = {s["opacity"]}U, .stroke_width = {s["stroke_width"]}U, '
            f'.is_ellipse = {"true" if s["is_ellipse"] else "false"}, .ellipse = {{{ell_str}}}}},'
        )
    lines.append('};')

    lines.append(f'static const em_scene_node_t {lo_prefix}_nodes[] = {{')
    for nd in nodes:
        lines.append(
            f'    {{.id = {c_str(nd["id"])}, .parent = {nd["parent"]}, .part_idx = {nd["part_idx"]}, '
            f'.clip_node_idx = {nd["clip_node_idx"]}, .mask_w = {nd["mask_w"]}U, .mask_h = {nd["mask_h"]}U, '
            f'.pivot = {{{c_float(nd["pivot"][0])}, {c_float(nd["pivot"][1])}}}, '
            f'.base_tx = {c_float(nd["base_tx"])}, .base_ty = {c_float(nd["base_ty"])}, '
            f'.base_rot = {c_float(nd["base_rot"])}, .base_sx = {c_float(nd["base_sx"])}, .base_sy = {c_float(nd["base_sy"])}, '
            f'.depth_x = {c_float(nd["depth_x"])}, .depth_y = {c_float(nd["depth_y"])}}},'
        )
    lines.append('};')

    if node_bindings:
        lines.append(f'static const em_scene_node_binding_t {lo_prefix}_node_bindings[] = {{')
        for ni, attr_e, ch_i, sc, bs, additive in node_bindings:
            lines.append(f'    {{.node_idx = {ni}, .attr = {attr_e}, .channel_idx = {ch_i}U, '
                         f'.scale = {c_float(sc)}, .bias = {c_float(bs)}, .additive = {str(additive).lower()}}},')
        lines.append('};')

    if deformers:
        lines.append(f'static const em_scene_deformer_t {lo_prefix}_deformers[] = {{')
        for df in deformers:
            lines.append(
                f'    {{.kind = {df["kind"]}, .node_idx = {df["node_idx"]}U, .channel_idx = {df["channel_idx"]}U, '
                f'.disp_x = {c_float(df["disp_x"])}, .disp_y = {c_float(df["disp_y"])}, '
                f'.x_pow = {c_float(df["x_pow"])}, .y_pow = {c_float(df["y_pow"])}, '
                f'.morph_offset = {df["morph_offset"]}U, .morph_count = {df["morph_count"]}U, '
                f'.morph_scale = {c_float(df["morph_scale"])}}},'
            )
        lines.append('};')

    if morph_deltas:
        lines.append(f'static const em_scene_point_t {lo_prefix}_morph_deltas[] = {{')
        for dx, dy in morph_deltas:
            lines.append(f'    {{{c_float(dx)}, {c_float(dy)}}},')
        lines.append('};')

    if filters:
        lines.append(f'static const em_scene_filter_t {lo_prefix}_filters[] = {{')
        for fk, ia, ib, oa, ob, p0, p1, p2, p3, p4 in filters:
            lines.append(
                f'    {{.kind = {fk}, .in_a = {ia}U, .in_b = {ib}U, .out_a = {oa}U, .out_b = {ob}U, '
                f'.p0 = {c_float(p0)}, .p1 = {c_float(p1)}, .p2 = {c_float(p2)}, .p3 = {c_float(p3)}, .p4 = {c_float(p4)}}},'
            )
        lines.append('};')

    if springs:
        lines.append(f'static const em_scene_spring_t {lo_prefix}_springs[] = {{')
        for sp in springs:
            term_strs = [
                f'{{.channel_idx = {ch_i}U, .weight = {c_float(w)}, .abs_val = {"true" if ab else "false"}}}'
                for ch_i, w, ab in sp['terms']
            ]
            lines.append(
                f'    {{.out_channel_idx = {sp["out_channel_idx"]}U, '
                f'.omega = {c_float(sp["omega"])}, .zeta = {c_float(sp["zeta"])}, '
                f'.osc_amp = {c_float(sp["osc_amp"])}, .osc_freq = {c_float(sp["osc_freq"])}, '
                f'.term_count = {len(sp["terms"])}U, .terms = {{{", ".join(term_strs)}}}}},'
            )
        lines.append('};')

    if chains:
        lines.append(f'static const em_scene_chain_t {lo_prefix}_chains[] = {{')
        for ch in chains:
            rest_str = ', '.join(f'{{{c_float(p[0])}, {c_float(p[1])}}}' for p in ch['rest'])
            ra_str = f'{{{c_float(ch["raise_angles_deg"][0])}, {c_float(ch["raise_angles_deg"][1])}}}'
            sw_str = f'{{{c_float(ch["swing_deg"][0])}, {c_float(ch["swing_deg"][1])}}}'
            lines.append(
                f'    {{.kind = {ch["kind"]}, .node_idx = {ch["node_idx"]}U, '
                f'.parent_node_idx = {ch["parent_node_idx"]}, .aux_node_idx = {ch["aux_node_idx"]}, '
                f'.rest = {{{rest_str}}}, .rigid_end = {"true" if ch["rigid_end"] else "false"}, '
                f'.side = {ch["side"]}, .bend_sign = {c_float(ch["bend_sign"])}, .ik_mix = {c_float(ch["ik_mix"])}, '
                f'.ch_tgt_x = {fmt_opt_ch(ch["ch_tgt_x"])}, .ch_tgt_y = {fmt_opt_ch(ch["ch_tgt_y"])}, '
                f'.ch_raise = {fmt_opt_ch(ch["ch_raise"])}, .ch_swing = {fmt_opt_ch(ch["ch_swing"])}, '
                f'.raise_angles_deg = {ra_str}, .swing_deg = {sw_str}, '
                f'.ch_shoe_level = {fmt_opt_ch(ch["ch_shoe_level"])}, '
                f'.shoe_sock_y = {c_float(ch["shoe_sock_y"])}, .shoe_sole_y = {c_float(ch["shoe_sole_y"])}, '
                f'.ch_spring = {fmt_opt_ch(ch["ch_spring"])}, '
                f'.p1_aux_mix = {c_float(ch["p1_aux_mix"])}, .p2_aux_mix = {c_float(ch["p2_aux_mix"])}, '
                f'.p1_dx_gain = {c_float(ch["p1_dx_gain"])}, .p1_dy_gain = {c_float(ch["p1_dy_gain"])}, '
                f'.p2_dx_gain = {c_float(ch["p2_dx_gain"])}, .p2_dy_gain = {c_float(ch["p2_dy_gain"])}, '
                f'.p2_abs_dx_gain = {c_float(ch["p2_abs_dx_gain"])}, .p2_abs_dy_gain = {c_float(ch["p2_abs_dy_gain"])}}},'
            )
        lines.append('};')

    if ik_bindings:
        lines.append(f'static const em_scene_ik_binding_t {lo_prefix}_ik_bindings[] = {{')
        for upper, lower, tip, dx, dy, sign in ik_bindings:
            lines.append(f'    {{{upper}U, {lower}U, {tip}U, {dx}U, {dy}U, {c_float(sign)}}},')
        lines.append('};')

    if anchor_blends:
        lines.append(f'static const em_scene_anchor_blend_t {lo_prefix}_anchor_blends[] = {{')
        for node, first, second, a, b, weight_channel in anchor_blends:
            lines.append(f'    {{{node}U, {first}U, {second}U, '
                         f'{{{c_float(a[0])}, {c_float(a[1])}}}, {{{c_float(b[0])}, {c_float(b[1])}}}, '
                         f'{weight_channel}U}},')
        lines.append('};')

    controls_header = emit_presentation(lo_prefix, presentation) if presentation else []
    lines.extend(controls_header)
    lines += [
        f'static const em_scene_asset_t {lo_prefix}_asset = {{',
        '    .schema_version = EM_SCENE_ASSET_SCHEMA_VERSION,',
        f'    .viewbox_x = {c_float(vb[0])},',
        f'    .viewbox_y = {c_float(vb[1])},',
        f'    .viewbox_w = {c_float(vb[2])},',
        f'    .viewbox_h = {c_float(vb[3])},',
        f'    .default_center_x = {c_float(v_center[0])},',
        f'    .default_center_y = {c_float(v_center[1])},',
        f'    .default_scale = {c_float(v_scale)},',
        f'    .default_stroke_width = {stroke_def}U,',
        f'    .pointer_pivot_x = {c_float(p_pivot[0])},',
        f'    .pointer_pivot_y = {c_float(p_pivot[1])},',
        f'    .pointer_extent_x = {c_float(p_extent[0])},',
        f'    .pointer_extent_y = {c_float(p_extent[1])},',
        f'    .pointer_rule = {{.enabled = {"true" if ptr_rule[0] else "false"}, .split_x = {c_float(ptr_rule[1])}, .event_left = {ptr_rule[2]}U, .event_right = {ptr_rule[3]}U}},',
        f'    .palette = {"NULL" if not palette else lo_prefix + "_palette"},',
        f'    .palette_count = {len(palette)}U,',
        f'    .resources = {"NULL" if not textures else lo_prefix + "_resources"},',
        f'    .resource_count = {len(textures)}U,',
        f'    .rest_points = {lo_prefix}_rest_points,',
        f'    .point_count = {len(controls)}U,',
        f'    .parts = {lo_prefix}_parts,',
        f'    .part_count = {len(shapes)}U,',
        f'    .nodes = {lo_prefix}_nodes,',
        f'    .node_count = {len(nodes)}U,',
        f'    .deformers = {"NULL" if not deformers else lo_prefix + "_deformers"},',
        f'    .deformer_count = {len(deformers)}U,',
        f'    .morph_deltas = {"NULL" if not morph_deltas else lo_prefix + "_morph_deltas"},',
        f'    .morph_delta_count = {len(morph_deltas)}U,',
        f'    .node_bindings = {"NULL" if not node_bindings else lo_prefix + "_node_bindings"},',
        f'    .node_binding_count = {len(node_bindings)}U,',
        f'    .filters = {"NULL" if not filters else lo_prefix + "_filters"},',
        f'    .filter_count = {len(filters)}U,',
        f'    .springs = {"NULL" if not springs else lo_prefix + "_springs"},',
        f'    .spring_count = {len(springs)}U,',
        f'    .chains = {"NULL" if not chains else lo_prefix + "_chains"},',
        f'    .chain_count = {len(chains)}U,',
        f'    .ik_bindings = {"NULL" if not ik_bindings else lo_prefix + "_ik_bindings"},',
        f'    .ik_binding_count = {len(ik_bindings)}U,',
        f'    .actions = &{act_prefix}_asset,',
        f'    .presentation = {"&" + lo_prefix + "_presentation" if controls_header else "NULL"},',
        f'    .anchor_blends = {"NULL" if not anchor_blends else lo_prefix + "_anchor_blends"},',
        f'    .anchor_blend_count = {len(anchor_blends)}U,',
        '};',
        '',
    ]

    clip_scratch_bytes = sum(mw * mh * 4 * 3 for (_, mw, mh) in clip_nodes.values())
    rom_est = (len(controls) * 8 + len(shapes) * 32 + len(nodes) * 48 +
               len(ik_bindings) * 16 + len(anchor_blends) * 24 + sum(len(t[4]) for t in textures))
    summary = {
        'schema': 'motion.scene/1',
        'parts': len(shapes),
        'points': len(controls),
        'nodes': len(nodes),
        'clips': len(clip_nodes),
        'node_bindings': len(node_bindings),
        'deformers': len(deformers),
        'morph_deltas': len(morph_deltas),
        'filters': len(filters),
        'springs': len(springs),
        'chains': len(chains),
        'ik_bindings': len(ik_bindings),
        'anchor_blends': len(anchor_blends),
        'palette': len(palette),
        'textures': [[tw, th] for (_, _, tw, th, _) in textures],
        'actions': act_report,
        'rom_bytes_est': rom_est,
        'scratch_bytes_est': clip_scratch_bytes + len(controls) * 16 + len(shapes) * 64,
        'sha256': digest,
    }
    summary['viewbox'] = vb
    summary['drawables'] = [shape['id'] for shape in shapes]
    summary['image_sources'] = sorted(image_buffers)
    summary['action_duration_ms'] = {clip['id']: int(clip.get('duration_ms', 0))
                                     for clip in action_doc['actions']}
    if presentation is not None:
        summary['presentation'] = presentation
    return '\n'.join(lines), summary


EMS1_PART_KIND = {
    'EM_SCENE_PART_FILL': 0,
    'EM_SCENE_PART_STRIP': 1,
    'EM_SCENE_PART_LOOP': 2,
    'EM_SCENE_PART_MESH_GRID': 3,
}
EMS1_FILL_RULE = {
    'EM_SCENE_FILL_EVENODD': 0,
    'EM_SCENE_FILL_NONZERO': 1,
}
EMS1_ATTR = {
    'EM_SCENE_ATTR_TX': 0,
    'EM_SCENE_ATTR_TY': 1,
    'EM_SCENE_ATTR_ROT': 2,
    'EM_SCENE_ATTR_SX': 3,
    'EM_SCENE_ATTR_SY': 4,
    'EM_SCENE_ATTR_SY_MIN_PX': 5,
    'EM_SCENE_ATTR_PARALLAX_X': 6,
    'EM_SCENE_ATTR_PARALLAX_Y': 7,
}
EMS1_DEFORM = {
    'EM_SCENE_DEFORM_CURVE_SPRING': 0,
    'EM_SCENE_DEFORM_MORPH': 1,
    'EM_SCENE_DEFORM_BAND_SHIFT': 2,
}
EMS1_FILTER = {
    'EM_SCENE_FILTER_LOOK_SMOOTH': 0,
    'EM_SCENE_FILTER_OSC_SIN': 1,
    'EM_SCENE_FILTER_SPRING': 2,
    'EM_SCENE_FILTER_PERIODIC_EVENT': 3,
}
EMS1_CHAIN_KIND = {
    'EM_SCENE_CHAIN_IK2': 0,
    'EM_SCENE_CHAIN_SPRING': 1,
}
EMS1_ACT_INTERP = {
    'EM_ACTION_INTERP_HOLD': 0,
    'EM_ACTION_INTERP_LINEAR': 1,
    'EM_ACTION_INTERP_SMOOTH': 2,
}
EMS1_ACT_MODE = {
    'EM_ACTION_LAYER_OVERRIDE': 0,
    'EM_ACTION_LAYER_ADD': 1,
}
EMS1_ACT_DRIVER = {
    'EM_ACTION_DRIVER_CLIP': 0,
    'EM_ACTION_DRIVER_BINDINGS': 1,
}
EMS1_ACT_OP = {
    'EM_ACTION_OP_LINEAR': 0,
    'EM_ACTION_OP_EYE_OPEN_PRODUCT': 1,
}
EMS1_ACT_RETRIGGER = {
    'EM_ACTION_RETRIGGER_RESTART': 0,
    'EM_ACTION_RETRIGGER_IGNORE_IF_ACTIVE': 1,
    'EM_ACTION_RETRIGGER_COALESCE': 2,
}


def _pad4(buf: bytearray):
    rem = len(buf) & 3
    if rem:
        buf.extend(b'\x00' * (4 - rem))


def _ems1_zopfli_worker(raw: bytes) -> bytes:
    if str(THIS_DIR) not in sys.path:
        sys.path.insert(0, str(THIS_DIR))
    import zlib_opt
    return zlib_opt.compress_zlib(raw, optimize=True)


def compile_scene_ems1(scene_path: Path, svg_override: Path | None = None,
                       *, view_angle: float | None = None, all_views: bool = False,
                       optimize_zlib: bool = False, normalize_svg: bool = False):
    scene_path = Path(scene_path).resolve()
    scene = json.loads(scene_path.read_text(encoding='utf-8'))
    if all_views and 'views' in scene:
        require(svg_override is None and view_angle is None,
                'Cannot combine --all-views with --svg or --view')
        angles = sorted((float(k) for k in scene['views']))
        view_irs = [_compile_view_ir(scene_path, view_angle=ang, normalize_svg=normalize_svg) for ang in angles]
    else:
        view_irs = [_compile_view_ir(scene_path, svg_override=svg_override, view_angle=view_angle, normalize_svg=normalize_svg)]
    edits_file = scene_path.with_suffix('.rig-edits.json')
    if edits_file.exists():
        from rig_edits import apply_saved_edits
        view_irs = apply_saved_edits(scene_path, view_irs)
    return compile_view_irs_ems1(view_irs, optimize_zlib=optimize_zlib)


def _pack_turn_projection(config, shapes):
    """Optional EMS1 face extension. Resolve named groups after final draw ordering."""
    indices = {shape['id']: i for i, shape in enumerate(shapes)}
    used = set()
    records = bytearray()
    ref, limit = config['reference_deg'], config['limit_deg']
    require(0 < ref < limit <= min(90, 2 * ref), 'invalid turn range')
    require(0 <= config['width_loss'] <= 1 and abs(config['face_dx']) <= 1024, 'invalid projection')
    for group in config['groups']:
        shrink = {'all': 0, 'top': 1, 'none': 2}[group.get('shrink', 'all')]
        params = [*group['dx'], group.get('slope', 0), group.get('curve', 0), group.get('top_gain', 1)]
        require(len(params) == 5 and all(abs(x) <= 1024 for x in params), 'invalid turn group')
        for name in group['parts']:
            require(name in indices and name not in used, f'unknown or duplicate turn part {name}')
            used.add(name)
            records.extend(struct.pack('<HH5f', indices[name], shrink, *params))
    require(0 < len(used) <= MAX_PARTS, 'invalid projected part count')
    return struct.pack('<4f', ref, limit, config['face_dx'], config['width_loss']) + records


def _texture_marker(ir, part, pool):
    """Bake a recoloring anchor in stored texture coordinates, including flip reuse."""
    mode = ir.get("texture_markers", {}).get(part["id"])
    if mode is None:
        return (0, 0, 0)
    require(mode == "opaque_disc" and part["texture_idx"] > 0,
            f"{part['id']}: expected textured part with opaque_disc marker")
    w, h, raw = pool[part["texture_idx"]]
    require(max(w, h) <= 256 and len(raw) == w * h * 3, "marker needs RGB565A8 up to 256px")
    alpha = raw[2 * w * h:]
    best = (0, 0, 0)
    for y in range(h):
        for x in range(w):
            r = 0
            while (r <= x and r <= y and x + r < w and y + r < h
                   and alpha[y*w+x-r] > 128 and alpha[y*w+x+r] > 128
                   and alpha[(y-r)*w+x] > 128 and alpha[(y+r)*w+x] > 128):
                r += 1
            if r > best[2]:
                best = x, y, r
    require(best[2] > 0, f"{part['id']}: no opaque marker at {ir['view_angle']}°")
    return best


def texture_pool(view_irs):
    # Deduplicated texture pool (exact + lossless horizontal-flip reuse, optionally zopfli-compressed).
    def _flip_raw_rgb565a8_x(tw: int, th: int, raw: bytes) -> bytes:
        rgb_len = 2 * tw * th
        if len(raw) != rgb_len + tw * th or tw <= 1:
            return raw
        rgb_rows = []
        row_bytes = 2 * tw
        for y in range(th):
            row = raw[y * row_bytes : (y + 1) * row_bytes]
            # Reverse 16-bit pixels within the row (stdlib-only)
            rgb_rows.append(b''.join(row[i : i + 2] for i in range(row_bytes - 2, -1, -2)))
        alp_rows = []
        for y in range(th):
            off = rgb_len + y * tw
            alp_rows.append(raw[off : off + tw][::-1])
        return b''.join(rgb_rows) + b''.join(alp_rows)

    unique_raws = []
    tex_map = {}
    tex_lookup = {}
    xip_textures = set()
    for ir in view_irs:
        mesh_tex_ids = {
            s['texture_idx']
            for s in ir['shapes']
            if s.get('texture_idx', 0) > 0 and s.get('kind') == 'EM_SCENE_PART_MESH_GRID'
        }
        for tidx, _pid, tw, th, raw in ir['textures']:
            raw_key = (tw, th, hashlib.sha256(raw).digest())
            if raw_key in tex_lookup:
                pool_idx = tex_lookup[raw_key][0]
            elif raw_key in tex_map:
                pool_idx = tex_map[raw_key]
                tex_lookup[raw_key] = (pool_idx, False)
            else:
                flipped_match = None
                if tidx in mesh_tex_ids and tw > 1:
                    fraw = _flip_raw_rgb565a8_x(tw, th, raw)
                    fkey = (tw, th, hashlib.sha256(fraw).digest())
                    if fkey in tex_map:
                        flipped_match = tex_map[fkey]
                if flipped_match is not None:
                    pool_idx = flipped_match
                    tex_lookup[raw_key] = (pool_idx, True)
                else:
                    pool_idx = len(unique_raws)
                    tex_map[raw_key] = pool_idx
                    unique_raws.append((tw, th, raw))
                    tex_lookup[raw_key] = (pool_idx, False)
            if ir.get('raw_textures'):
                xip_textures.add(pool_idx)

    return unique_raws, tex_lookup, xip_textures


def _cached_texture(task):
    """Cache only compressed bytes. A hit must decode to the actual source pixels."""
    import os
    import tempfile
    directory, raw = task
    digest = hashlib.sha256(raw).hexdigest()
    path = directory/digest
    if path.exists():
        try:
            payload = path.read_bytes()
            if zlib.decompress(payload) == raw:
                return payload
        except (OSError,zlib.error):
            pass
    payload = _ems1_zopfli_worker(raw)
    with tempfile.TemporaryDirectory(dir=directory) as tmp:
        source = Path(tmp)/'texture'
        source.write_bytes(payload)
        os.replace(source,path)
    return payload


def compile_view_irs_ems1(view_irs: list[dict], *, optimize_zlib: bool = False, texture_cache=None):
    require(len(view_irs) > 0, 'EMS1 requires at least one view IR')

    zopfli_mod = None
    if optimize_zlib:
        zopfli_path = THIS_DIR / 'zlib_opt.py'
        if zopfli_path.exists():
            import importlib.util
            spec = importlib.util.spec_from_file_location('zlib_opt', zopfli_path)
            zopfli_mod = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(zopfli_mod)

    # Deduplicated UTF-8 string pool (offset 0 = empty string).
    str_pool = bytearray(b'\x00')
    str_map = {'': 0}

    def intern_str(s: str | None) -> int:
        if s is None:
            return 0xFFFFFFFF
        if s in str_map:
            return str_map[s]
        off = len(str_pool)
        str_pool.extend(s.encode('utf-8'))
        str_pool.append(0)
        str_map[s] = off
        return off

    unique_raws, tex_lookup, xip_textures = texture_pool(view_irs)

    if zopfli_mod is not None and texture_cache is not None:
        from concurrent.futures import ThreadPoolExecutor
        from importlib.metadata import version
        stamp = (THIS_DIR/'zlib_opt.py').read_bytes() + version('zopfli').encode() + zlib.ZLIB_RUNTIME_VERSION.encode()
        folder = Path(texture_cache)/hashlib.sha256(stamp).hexdigest()
        folder.mkdir(parents=True,exist_ok=True)
        with ThreadPoolExecutor(max_workers=8) as pool:
            comp_list = list(pool.map(_cached_texture, ((folder, raw) for _,_,raw in unique_raws)))
    elif zopfli_mod is not None and len(unique_raws) > 4:
        from concurrent.futures import ProcessPoolExecutor
        with ProcessPoolExecutor() as pool:
            comp_list = list(pool.map(_ems1_zopfli_worker, (raw for _, _, raw in unique_raws), chunksize=8))
    elif zopfli_mod is not None:
        comp_list = [zopfli_mod.compress_zlib(raw, optimize=True) for _, _, raw in unique_raws]
    else:
        comp_list = [zlib.compress(raw, 9) for _, _, raw in unique_raws]

    tex_descs = bytearray()
    tex_data = bytearray()
    tex_count = len(unique_raws)
    total_raw_tex = 0
    for index, ((tw, th, raw), comp) in enumerate(zip(unique_raws, comp_list, strict=True)):
        if index not in xip_textures and len(comp) < len(raw):
            codec = 1
            payload = comp
        else:
            codec = 0
            payload = raw
            _pad4(tex_data)
        payload_off = len(tex_data)
        tex_data.extend(payload)
        tex_descs.extend(struct.pack('<HHBBHIII', tw, th, 0x0A, codec, 0,
                                     payload_off, len(payload), len(raw)))
        total_raw_tex += len(raw)

    def intern_tex(tw: int, th: int, raw: bytes) -> tuple[int, bool]:
        return tex_lookup[(tw, th, hashlib.sha256(raw).digest())]

    # Encode shared actions section (must have identical channel indexing across all views).
    base_ch_ids = [ch['id'] for ch in view_irs[0]['action_doc']['channels']]
    for vi, ir in enumerate(view_irs[1:], start=1):
        ch_ids = [ch['id'] for ch in ir['action_doc']['channels']]
        require(
            ch_ids == base_ch_ids,
            f"view[{vi}] ({ir.get('view_skin')}/{ir.get('view_angle')}) action channels differ from view[0]",
        )
    parsed_act = parse_actions(view_irs[0]['action_doc'])
    act_inputs = bytearray()
    for iid, lo, hi, df in parsed_act['inputs']:
        act_inputs.extend(struct.pack('<Ifff', intern_str(iid), lo, hi, df))
    act_channels = bytearray()
    for cid, lo, hi, df in parsed_act['channels']:
        act_channels.extend(struct.pack('<Ifff', intern_str(cid), lo, hi, df))
    act_clips = bytearray()
    act_tracks = bytearray()
    act_markers = bytearray()
    act_keys = bytearray()
    track_total = 0
    marker_total = 0
    key_total = 0
    for aid, dur, loop, tracks, markers in parsed_act['clips']:
        tr_off = track_total
        mk_off = marker_total
        for ch_i, interp_enum, keys in tracks:
            k_off = key_total
            for t_ms, val in keys:
                act_keys.extend(struct.pack('<If', t_ms, val))
                key_total += 1
            act_tracks.extend(struct.pack('<HBxII', ch_i, EMS1_ACT_INTERP[interp_enum],
                                          k_off, len(keys)))
            track_total += 1
        for mt, mid in markers:
            act_markers.extend(struct.pack('<IHH', mt, mid, 0))
            marker_total += 1
        act_clips.extend(struct.pack('<IIB3xIHHI', intern_str(aid), dur, 1 if loop else 0,
                                     tr_off, len(tracks), len(markers), mk_off))
    act_layers = bytearray()
    wide_action_mask = len(parsed_act['channels']) > 64
    for lid, prio, mode_enum, drv_enum, def_clip, mask, weight in parsed_act['layers']:
        act_layers.extend(struct.pack('<IBBBBhHfQ', intern_str(lid), prio,
                                      EMS1_ACT_MODE[mode_enum], EMS1_ACT_DRIVER[drv_enum],
                                      0, def_clip, 0, weight, mask & ((1 << 64) - 1)))
        if wide_action_mask:
            act_layers.extend(struct.pack('<I', mask >> 64))
    act_bindings = bytearray()
    for op_enum, sa, sb, tgt, li, sc, bs in parsed_act['bindings']:
        act_bindings.extend(struct.pack('<BBHHHhHff', EMS1_ACT_OP[op_enum], 0, sa, sb, tgt,
                                        li, 0, sc, bs))
    act_events = bytearray()
    for eid, li, ci, fms, ret_enum in parsed_act['events']:
        act_events.extend(struct.pack('<IHHIB3x', intern_str(eid), li, ci, fms,
                                      EMS1_ACT_RETRIGGER[ret_enum]))

    act_buf = bytearray(72)
    act_inputs_off = len(act_buf); act_buf.extend(act_inputs); _pad4(act_buf)
    act_channels_off = len(act_buf); act_buf.extend(act_channels); _pad4(act_buf)
    act_clips_off = len(act_buf); act_buf.extend(act_clips); _pad4(act_buf)
    act_tracks_off = len(act_buf); act_buf.extend(act_tracks); _pad4(act_buf)
    act_markers_off = len(act_buf); act_buf.extend(act_markers); _pad4(act_buf)
    act_keys_off = len(act_buf); act_buf.extend(act_keys); _pad4(act_buf)
    act_layers_off = len(act_buf); act_buf.extend(act_layers); _pad4(act_buf)
    act_bindings_off = len(act_buf); act_buf.extend(act_bindings); _pad4(act_buf)
    act_events_off = len(act_buf); act_buf.extend(act_events); _pad4(act_buf)
    vb_w, vb_h = parsed_act['viewbox']
    struct.pack_into(
        '<IHHHHHHHHIIIIIIIIIIIII', act_buf, 0,
        2 if wide_action_mask else 1, vb_w, vb_h,
        len(parsed_act['inputs']), len(parsed_act['channels']),
        len(parsed_act['clips']), len(parsed_act['layers']),
        len(parsed_act['bindings']), len(parsed_act['events']),
        track_total, marker_total, key_total,
        act_inputs_off, act_channels_off, act_clips_off,
        act_tracks_off, act_markers_off, act_keys_off,
        act_layers_off, act_bindings_off, act_events_off, 0,
    )

    # Encode each view section.
    view_blobs = []
    for ir in view_irs:
        vbuf = bytearray(148)
        pal_b = bytearray()
        for c in ir['palette']:
            pal_b.extend(struct.pack('<I', c))
        res_b = bytearray()
        stored_textures = {}
        for _idx, _pid, tw, th, tdata in ir['textures']:
            t_pool_idx, t_flip_x = intern_tex(tw, th, tdata)
            # Standalone previews retain the full bundle's sampler orientation.
            t_flip_x ^= _pid in ir.get('mirrored_parts', ())
            stored_textures[_idx] = unique_raws[t_pool_idx]
            res_b.extend(struct.pack('<IHHHH', t_pool_idx, 0, 0, 0x8000 if t_flip_x else 0, 0))
        pts_b = bytearray()
        for x, y in ir['controls']:
            pts_b.extend(struct.pack('<ff', x, y))
        parts_b = bytearray()
        for s in ir['shapes']:
            parts_b.extend(struct.pack(
                '<IHH12B4f',
                intern_str(s['id']), s['point_offset'], s['point_count'],
                EMS1_PART_KIND[s['kind']], EMS1_FILL_RULE[s['fill_rule']],
                s['color_idx'], s['texture_idx'], s['stroke_width'], s['opacity'],
                1 if s['is_ellipse'] else 0,
                int(s.get('mesh_cols', 0)), int(s.get('mesh_rows', 0)),
                *_texture_marker(ir, s, stored_textures),
                *s['ellipse'],
            ))
        nodes_b = bytearray()
        for nd in ir['nodes']:
            nodes_b.extend(struct.pack(
                '<I3h2H9f2B',
                intern_str(nd['id']), nd['parent'], nd['part_idx'], nd['clip_node_idx'],
                nd['mask_w'], nd['mask_h'],
                nd['pivot'][0], nd['pivot'][1],
                nd['base_tx'], nd['base_ty'], nd['base_rot'],
                nd['base_sx'], nd['base_sy'], nd['depth_x'], nd['depth_y'],
                1 if nd.get('ignore_parent_rot_scale') else 0, 0,
            ))
        deform_b = bytearray()
        for df in ir['deformers']:
            deform_b.extend(struct.pack(
                '<B3xHH4fHHf',
                EMS1_DEFORM[df['kind']], df['node_idx'], df['channel_idx'],
                df['disp_x'], df['disp_y'], df['x_pow'], df['y_pow'],
                df['morph_offset'], df['morph_count'], df['morph_scale'],
            ))
        morph_b = bytearray()
        for dx, dy in ir['morph_deltas']:
            morph_b.extend(struct.pack('<ff', dx, dy))
        flt_b = bytearray()
        for fk, ia, ib, oa, ob, p0, p1, p2, p3, p4 in ir['filters']:
            flt_b.extend(struct.pack('<B3x4H5f', EMS1_FILTER[fk], ia, ib, oa, ob, p0, p1, p2, p3, p4))
        nb_b = bytearray()
        for ni, attr_e, ch_i, sc, bs, additive in ir['node_bindings']:
            nb_b.extend(struct.pack('<Hh4Bff', ch_i, ni, EMS1_ATTR[attr_e],
                                    1 if additive else 0, 0, 0, sc, bs))
        sp_b = bytearray()
        for sp in ir['springs']:
            sp_b.extend(struct.pack('<HBB4f', sp['out_channel_idx'], len(sp['terms']), 0,
                                    sp['omega'], sp['zeta'], sp['osc_amp'], sp['osc_freq']))
            for t_i in range(6):
                if t_i < len(sp['terms']):
                    ch_i, w, ab = sp['terms'][t_i]
                    sp_b.extend(struct.pack('<HBxf', ch_i, 1 if ab else 0, w))
                else:
                    sp_b.extend(struct.pack('<HBxf', 0, 0, 0.0))
        ch_b = bytearray()
        for ch in ir['chains']:
            hp = ch.get('hand_parts', (0xFFFF, 0xFFFF))
            ch_b.extend(struct.pack(
                '<BBb5BHhh15H22f',
                EMS1_CHAIN_KIND[ch['kind']], 1 if ch['rigid_end'] else 0, ch['side'],
                1 if ch.get('is_leg') else 0,
                1 if ch.get('has_limb_pose') else 0,
                1 if ch.get('has_shoe_roll') else 0,
                1 if ch.get('has_hand_parts') else 0,
                1 if ch.get('has_hand_curl') else 0,
                ch['node_idx'], ch['parent_node_idx'], ch['aux_node_idx'],
                ch['ch_tgt_x'], ch['ch_tgt_y'], ch['ch_raise'], ch['ch_swing'],
                ch['ch_shoe_level'],
                ch.get('ch_limb_pose', 0xFFFF),
                ch.get('ch_mid_x', 0xFFFF),
                ch.get('ch_mid_y', 0xFFFF),
                ch.get('ch_shoe_roll', 0xFFFF),
                hp[0], hp[1],
                ch.get('ch_hand_curl', 0xFFFF),
                ch['ch_spring'],
                ch.get('upper_part', 0),
                ch.get('held_part', 0),
                ch['rest'][0][0], ch['rest'][0][1],
                ch['rest'][1][0], ch['rest'][1][1],
                ch['rest'][2][0], ch['rest'][2][1],
                ch['bend_sign'], ch['ik_mix'],
                ch['raise_angles_deg'][0], ch['raise_angles_deg'][1],
                ch['swing_deg'][0], ch['swing_deg'][1],
                ch['shoe_sock_y'], ch['shoe_sole_y'],
                ch['p1_aux_mix'], ch['p2_aux_mix'],
                ch['p1_dx_gain'], ch['p1_dy_gain'],
                ch['p2_dx_gain'], ch['p2_dy_gain'],
                ch['p2_abs_dx_gain'], ch['p2_abs_dy_gain'],
            ))
        ik_b = bytearray()
        for upper, lower, tip, dx, dy, sign in ir['ik_bindings']:
            ik_b.extend(struct.pack('<5H2xf', upper, lower, tip, dx, dy, sign))
        ab_b = bytearray()
        for node, first, second, a, b, weight_channel in ir['anchor_blends']:
            ab_b.extend(struct.pack('<4H4f', node, first, second, weight_channel, *a, *b))

        pal_off = len(vbuf); vbuf.extend(pal_b); _pad4(vbuf)
        res_off = len(vbuf); vbuf.extend(res_b); _pad4(vbuf)
        pts_off = len(vbuf); vbuf.extend(pts_b); _pad4(vbuf)
        parts_off = len(vbuf); vbuf.extend(parts_b); _pad4(vbuf)
        nodes_off = len(vbuf); vbuf.extend(nodes_b); _pad4(vbuf)
        deform_off = len(vbuf); vbuf.extend(deform_b); _pad4(vbuf)
        morph_off = len(vbuf); vbuf.extend(morph_b); _pad4(vbuf)
        flt_off = len(vbuf); vbuf.extend(flt_b); _pad4(vbuf)
        nb_off = len(vbuf); vbuf.extend(nb_b); _pad4(vbuf)
        sp_off = len(vbuf); vbuf.extend(sp_b); _pad4(vbuf)
        ch_off = len(vbuf); vbuf.extend(ch_b); _pad4(vbuf)
        ik_off = len(vbuf); vbuf.extend(ik_b); _pad4(vbuf)
        ab_off = len(vbuf); vbuf.extend(ab_b); _pad4(vbuf)

        face = ir.get('face')
        face_off = 0
        has_face = 0
        if face is not None:
            has_face = 1
            face_off = len(vbuf)
            turn = face.get('turn_projection')
            projection = _pack_turn_projection(turn, ir['shapes']) if turn else b''
            e0 = face['eyes'][0]
            e1 = face['eyes'][1]
            vbuf.extend(struct.pack(
                '<5h2h2f2H2h2f2H4B24H27f2x',
                face['torso_node_idx'], face['head_node_idx'], face['bangs_node_idx'],
                face['arm_l_node_idx'], face['arm_r_node_idx'],
                e0['eye_node_idx'], e0['iris_node_idx'], e0['center'][0], e0['center'][1],
                e0['eyelid_part'], e0['brow_part'],
                e1['eye_node_idx'], e1['iris_node_idx'], e1['center'][0], e1['center'][1],
                e1['eyelid_part'], e1['brow_part'],
                1 if face.get('baked_mouth') else 0,
                1 if face.get('has_arm_in_front') else 0,
                1 if face.get('tapered_lids') else 0,
                (len(projection) - 16) // 24 if projection else 0,
                face['lash_color'], face['mouth_line_color'], face['mouth_in_color'],
                face['tongue_color'], face['blush_color'],
                face['ch_body_lean'], face['ch_squash'], face['ch_head_y'],
                face['ch_yaw'], face['ch_roll'], face['ch_gaze_x'], face['ch_gaze_y'],
                face['ch_eye_open'], face['ch_eye_smile'], face['ch_wink_r'],
                face['ch_mouth_open'], face['ch_mouth_smile'], face['ch_blush'],
                face['ch_look_scale'], face['ch_press_react'], face['in_talk_level'],
                face['ch_arm_in_front'], face['ch_brow_raise'], face['ch_brow_inner_raise'],
                face['head_yaw_px'], face['head_bg_yaw_gain'], face['head_bangs_yaw_gain'],
                face['head_yaw_sx_loss'], face['head_squash_y_gain'],
                face['eye_yaw_px'], face['gaze_x_px'], face['gaze_y_px'],
                face['eye_open_threshold'], face['eye_happy_threshold'],
                face['look_rate'], face['tilt_look_gain'], face['pointer_radius'],
                face['mouth'][0], face['mouth'][1],
                face['cheeks'][0][0], face['cheeks'][0][1],
                face['cheeks'][1][0], face['cheeks'][1][1],
                face['blush_rx'], face['blush_ry'], face['blush_max_alpha'],
                face['eye_half_w'], face['eye_stroke'],
                face['mouth_closed_half_w'], face['mouth_closed_stroke'],
                face['mouth_open_stroke'],
            ))
            vbuf.extend(projection)
            _pad4(vbuf)

        pres = ir['presentation']
        pres_off = 0
        has_pres = 0
        if pres is not None and any(pres[k] for k in ('order', 'variants', 'outfits', 'attachments')):
            has_pres = 1
            pres_off = len(vbuf)
            vbuf.extend(bytearray(32))
            ord_b = bytearray()
            for ch_i, th, part, anc, before in pres['order']:
                ord_b.extend(struct.pack('<3HBxf', ch_i, part, anc, 1 if before else 0, th))
            var_b = bytearray()
            for ch_i, th, first, second in pres['variants']:
                var_b.extend(struct.pack('<3H2xf', ch_i, first, second, th))
            out_b = bytearray()
            for index, slot in enumerate(pres['outfits']):
                for name, part in {'default': slot['default'], **slot['options']}.items():
                    out_b.extend(struct.pack('<HHI', index, 0xFFFF if part is None else part,
                                             intern_str(name)))
            att_b = bytearray()
            for index, att in enumerate(pres['attachments']):
                skins = att['skins']
                for skin in ('default', *(name for name in skins if name != 'default')):
                    p0, p1 = (0xFFFF if p is None else p for p in skins[skin])
                    att_b.extend(struct.pack('<If4H', intern_str(skin), att['threshold'],
                                             att['channel'], index, p0, p1))
            oo = len(vbuf); vbuf.extend(ord_b); _pad4(vbuf)
            vo = len(vbuf); vbuf.extend(var_b); _pad4(vbuf)
            ofo = len(vbuf); vbuf.extend(out_b); _pad4(vbuf)
            ao = len(vbuf); vbuf.extend(att_b); _pad4(vbuf)
            struct.pack_into(
                '<8I', vbuf, pres_off,
                len(pres['order']), len(pres['variants']),
                len(out_b) // 8, len(att_b) // 16,
                oo, vo, ofo, ao,
            )

        vb = ir['vb']
        ptr_rule = ir['ptr_rule']
        weighted_nodes = [blend[0] for blend in ir['anchor_blends'] if blend[-1]]
        optional_variant = pres is not None and any(0xFFFF in variant[2:] for variant in pres['variants'])
        view_schema = 3 if len(set(weighted_nodes)) < len(weighted_nodes) or optional_variant else (
            2 if weighted_nodes else 1
        )
        expressions = ir.get('profile_expressions', [])
        require(isinstance(expressions, list) and set(expressions) <= {'blink', 'smile'},
                'invalid profile expressions')
        profile_flags = int('blink' in expressions) | (int('smile' in expressions) << 1)
        struct.pack_into(
            '<I11f4Bf2H14H15I', vbuf, 0,
            view_schema,
            vb[0], vb[1], vb[2], vb[3],
            ir['v_center'][0], ir['v_center'][1], ir['v_scale'],
            ir['p_pivot'][0], ir['p_pivot'][1], ir['p_extent'][0], ir['p_extent'][1],
            ir['stroke_def'], 1 if ptr_rule[0] else 0, has_face, has_pres,
            ptr_rule[1], ptr_rule[2], ptr_rule[3],
            len(ir['palette']), len(ir['textures']), len(ir['controls']), len(ir['shapes']),
            len(ir['nodes']), len(ir['deformers']), len(ir['morph_deltas']), len(ir['filters']),
            len(ir['node_bindings']), len(ir['springs']), len(ir['chains']),
            len(ir['ik_bindings']), len(ir['anchor_blends']), profile_flags,
            pal_off, res_off, pts_off, parts_off, nodes_off, deform_off, morph_off, flt_off,
            nb_off, sp_off, ch_off, ik_off, face_off, pres_off, ab_off,
        )
        view_blobs.append((ir['view_angle'], str(ir.get('view_skin', '') or ''), bytes(vbuf)))

    # Assemble top-level EMS1 binary container (all sections 4-byte aligned).
    out = bytearray(64)
    views_off = len(out)
    out.extend(bytearray(16 * len(view_blobs)))
    _pad4(out)
    # Intern view skins before finalizing string pool.
    view_skin_ids = [intern_str(vskin) for (_, vskin, _) in view_blobs]
    strings_off = len(out)
    out.extend(str_pool)
    strings_size = len(str_pool)
    _pad4(out)
    textures_off = len(out)
    out.extend(tex_descs)
    _pad4(out)
    tex_data_off = len(out)
    out.extend(tex_data)
    tex_data_size = len(tex_data)
    _pad4(out)
    actions_off = len(out)
    out.extend(act_buf)
    actions_size = len(act_buf)
    _pad4(out)

    for i, ((ang, _vskin, vblob), skin_str_idx) in enumerate(zip(view_blobs, view_skin_ids)):
        voff = len(out)
        out.extend(vblob)
        _pad4(out)
        struct.pack_into('<fIII', out, views_off + i * 16, ang, voff, len(vblob), skin_str_idx)

    total_size = len(out)
    struct.pack_into(
        '<IHHIIIIIIIIIIIIII', out, 0,
        0x31534D45, 1, 0, 64, total_size, 0,
        len(view_blobs), views_off,
        strings_off, strings_size,
        textures_off, tex_count,
        tex_data_off, tex_data_size,
        actions_off, actions_size, 0,
    )
    crc = zlib.crc32(out[20:]) & 0xFFFFFFFF
    struct.pack_into('<I', out, 16, crc)

    summary = {
        'schema': 'motion.scene.ems1/1',
        'views': len(view_blobs),
        'view_angles': [ang for ang, _, _ in view_blobs],
        'view_skins': [vskin for _, vskin, _ in view_blobs],
        'textures': tex_count,
        'raw_texture_bytes': total_raw_tex,
        'compressed_texture_bytes': tex_data_size,
        'actions_bytes': actions_size,
        'strings_bytes': strings_size,
        'total_bytes': total_size,
        'crc32': f'0x{crc:08x}',
    }
    return bytes(out), summary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('scene', type=Path)
    parser.add_argument('--svg', type=Path, default=None)
    parser.add_argument('--output', type=Path)
    parser.add_argument('--ems1', type=Path, help='emit binary EMS1 scene container')
    parser.add_argument('--all-views', action='store_true', help='include all views in --ems1 container')
    parser.add_argument('--zopfli', action='store_true', help='use zopfli optimization for --ems1 textures')
    parser.add_argument('--normalize-svg', action='store_true', help='canonicalize <rect>/<polygon>/Q/H/V/style into strict scene SVG')
    parser.add_argument('--prefix', default=None)
    parser.add_argument('--view', type=float, help='compile one registered scene view')
    args = parser.parse_args()
    try:
        summaries = {}
        if args.output or not args.ems1:
            content, summary = compile_scene(
                args.scene, svg_override=args.svg, prefix=args.prefix,
                view_angle=args.view, normalize_svg=args.normalize_svg,
            )
            if args.output:
                args.output.parent.mkdir(parents=True, exist_ok=True)
                if not args.output.exists() or args.output.read_text(encoding='utf-8') != content:
                    args.output.write_text(content, encoding='utf-8')
            summaries = summary
        if args.ems1:
            blob, ems1_summary = compile_scene_ems1(
                args.scene, svg_override=args.svg, view_angle=args.view,
                all_views=args.all_views, optimize_zlib=args.zopfli,
                normalize_svg=args.normalize_svg,
            )
            args.ems1.parent.mkdir(parents=True, exist_ok=True)
            if not args.ems1.exists() or args.ems1.read_bytes() != blob:
                args.ems1.write_bytes(blob)
            summaries = ems1_summary if not args.output else {'header': summaries, 'ems1': ems1_summary}
        print(json.dumps(summaries, sort_keys=True))
    except (ValueError, KeyError, TypeError, OSError, ET.ParseError, zlib.error) as err:
        parser.exit(2, f'Scene error: {err}\n')


if __name__ == '__main__':
    main()
