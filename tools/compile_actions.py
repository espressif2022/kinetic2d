#!/usr/bin/env python3
"""Compile motion.actions/1 (and motion.actions.draft/1) JSON into em_action_asset_t C tables."""
import argparse
import hashlib
import json
import math
from pathlib import Path
import re

SUPPORTED_SCHEMAS = {'motion.actions/1', 'motion.actions.draft/1'}
MAX_CHANNELS = 96
INTERP_MAP = {
    'hold': 'EM_ACTION_INTERP_HOLD',
    'linear': 'EM_ACTION_INTERP_LINEAR',
    'smooth': 'EM_ACTION_INTERP_SMOOTH',
}
MODE_MAP = {
    'override': 'EM_ACTION_LAYER_OVERRIDE',
    'add': 'EM_ACTION_LAYER_ADD',
}
RETRIGGER_MAP = {
    'restart': 'EM_ACTION_RETRIGGER_RESTART',
    'ignore-if-active': 'EM_ACTION_RETRIGGER_IGNORE_IF_ACTIVE',
    'coalesce': 'EM_ACTION_RETRIGGER_COALESCE',
}


def c_ident(name: str) -> str:
    s = re.sub(r'[^A-Za-z0-9]+', '_', name).strip('_').upper()
    if not s or s[0].isdigit():
        s = 'ID_' + s
    return s


def c_float(v: float) -> str:
    if not isinstance(v, (int, float)) or not math.isfinite(float(v)):
        raise ValueError(f'non-finite float: {v!r}')
    s = f'{float(v):.9g}'
    if '.' not in s and 'e' not in s and 'E' not in s:
        s += '.0'
    return s + 'f'


def c_str(s: str) -> str:
    return json.dumps(str(s))


def check_range(obj: dict, label: str):
    rng = obj.get('range')
    if not isinstance(rng, list) or len(rng) != 2:
        raise ValueError(f'{label}: missing 2-element range')
    lo, hi = float(rng[0]), float(rng[1])
    if not (math.isfinite(lo) and math.isfinite(hi)) or lo > hi:
        raise ValueError(f'{label}: invalid range {rng}')
    default = float(obj.get('default', 0.0))
    if not math.isfinite(default) or default < lo or default > hi:
        raise ValueError(f'{label}: default {default} outside range {rng}')
    return lo, hi, default


def parse_actions(data: dict) -> dict:
    schema = data.get('schema')
    if schema not in SUPPORTED_SCHEMAS:
        raise ValueError(f'unsupported schema {schema!r}; expected one of {sorted(SUPPORTED_SCHEMAS)}')

    vb = data.get('viewbox', [0, 0, 480, 480])
    if not isinstance(vb, list) or len(vb) != 4 or vb[2] <= 0 or vb[3] <= 0:
        raise ValueError(f'invalid viewbox {vb!r}')
    vb_w, vb_h = int(vb[2]), int(vb[3])

    inputs = []
    input_idx = {}
    for item in data.get('inputs', []):
        iid = item.get('id')
        if not iid or iid in input_idx:
            raise ValueError(f'invalid or duplicate input id {iid!r}')
        lo, hi, default = check_range(item, f'input {iid}')
        input_idx[iid] = len(inputs)
        inputs.append((iid, lo, hi, default))
    if len(inputs) > 16:
        raise ValueError(f'input count {len(inputs)} exceeds EM_ACTION_MAX_INPUTS (16)')

    channels = []
    channel_idx = {}
    for item in data.get('channels', []):
        cid = item.get('id')
        if not cid or cid in channel_idx:
            raise ValueError(f'invalid or duplicate channel id {cid!r}')
        lo, hi, default = check_range(item, f'channel {cid}')
        channel_idx[cid] = len(channels)
        channels.append((cid, lo, hi, default))

    # Pre-register derived targets for eye-open-product if not already in channels.
    for b in data.get('bindings', []):
        if b.get('operation') == 'eye-open-product':
            tgt = b.get('target')
            if not tgt:
                raise ValueError('eye-open-product binding missing target')
            if tgt not in channel_idx:
                channel_idx[tgt] = len(channels)
                channels.append((tgt, 0.0, 1.0, 1.0))

    if len(channels) > MAX_CHANNELS:
        raise ValueError(f'channel count {len(channels)} exceeds EM_ACTION_MAX_CHANNELS ({MAX_CHANNELS})')

    clips = []
    clip_idx = {}
    for act in data.get('actions', []):
        aid = act.get('id')
        if not aid or aid in clip_idx:
            raise ValueError(f'invalid or duplicate action id {aid!r}')
        dur = int(act.get('duration_ms', 0))
        loop = bool(act.get('loop', False))
        if dur < 0 or (loop and dur == 0):
            raise ValueError(f'action {aid}: invalid duration_ms={dur} for loop={loop}')
        tracks = []
        for tr in act.get('tracks', []):
            ch_name = tr.get('channel')
            if ch_name not in channel_idx:
                raise ValueError(f'action {aid}: unknown channel {ch_name!r}')
            interp_name = tr.get('interpolation', 'linear')
            if interp_name not in INTERP_MAP:
                raise ValueError(f'action {aid}: unsupported interpolation {interp_name!r}')
            keys = tr.get('keys', [])
            if not keys:
                raise ValueError(f'action {aid}: track for {ch_name} has no keys')
            parsed_keys = []
            prev_t = -1
            for k in keys:
                if not isinstance(k, list) or len(k) != 2:
                    raise ValueError(f'action {aid}: invalid key {k!r}')
                t_ms = int(k[0])
                val = float(k[1])
                if t_ms < 0 or t_ms < prev_t or not math.isfinite(val):
                    raise ValueError(f'action {aid}: non-monotonic or invalid key {k!r}')
                prev_t = t_ms
                parsed_keys.append((t_ms, val))
            tracks.append((channel_idx[ch_name], INTERP_MAP[interp_name], parsed_keys))

        markers = []
        for mk in act.get('markers', []):
            mt = int(mk.get('time_ms', -1))
            mid = int(mk.get('id', -1))
            if mt < 0 or mt > dur or mid < 0 or mid > 65535:
                raise ValueError(f'action {aid}: invalid marker {mk!r}')
            markers.append((mt, mid))

        clip_idx[aid] = len(clips)
        clips.append((aid, dur, loop, tracks, markers))

    layers = []
    layer_idx = {}
    layer_driver_input = {}
    for item in data.get('layers', []):
        lid = item.get('id')
        if not lid or lid in layer_idx:
            raise ValueError(f'invalid or duplicate layer id {lid!r}')
        prio = int(item.get('priority', 0))
        if prio < 0 or prio > 255:
            raise ValueError(f'layer {lid}: priority {prio} out of 0..255')
        mode_name = item.get('mode', 'override')
        if mode_name not in MODE_MAP:
            raise ValueError(f'layer {lid}: unsupported mode {mode_name!r}')
        weight = float(item.get('weight', 1.0))
        if not math.isfinite(weight) or weight < 0.0 or weight > 1.0:
            raise ValueError(f'layer {lid}: invalid weight {weight}')

        ch_names = item.get('channels', [])
        if not ch_names:
            raise ValueError(f'layer {lid}: missing channels')
        mask = 0
        for ch_name in ch_names:
            if ch_name not in channel_idx:
                raise ValueError(f'layer {lid}: unknown channel {ch_name!r}')
            mask |= (1 << channel_idx[ch_name])

        if 'driver' in item:
            drv = item['driver']
            if drv not in input_idx:
                raise ValueError(f'layer {lid}: unknown driver input {drv!r}')
            drv_enum = 'EM_ACTION_DRIVER_BINDINGS'
            default_clip = -1
            layer_driver_input[len(layers)] = input_idx[drv]
        else:
            drv_enum = 'EM_ACTION_DRIVER_CLIP'
            act_name = item.get('action')
            if act_name is not None:
                if act_name not in clip_idx:
                    raise ValueError(f'layer {lid}: unknown action {act_name!r}')
                default_clip = clip_idx[act_name]
            else:
                default_clip = -1

        layer_idx[lid] = len(layers)
        layers.append((lid, prio, MODE_MAP[mode_name], drv_enum, default_clip, mask, weight))

    if len(layers) > 16:
        raise ValueError(f'layer count {len(layers)} exceeds EM_ACTION_MAX_LAYERS (16)')

    event_layers_with_oneshot = set()
    for ev in data.get('events', []):
        tl = ev.get('target_layer')
        if tl in layer_idx:
            li = layer_idx[tl]
            dc = layers[li][4]
            if dc >= 0 and not clips[dc][2]:
                event_layers_with_oneshot.add((li, dc))
    for i, layer in enumerate(layers):
        raw_layer = data['layers'][i]
        if (i, layer[4]) in event_layers_with_oneshot and not raw_layer.get('autoplay', False):
            layers[i] = (*layer[:4], -1, *layer[5:])

    bindings = []
    for b in data.get('bindings', []):
        if 'operation' in b:
            op = b['operation']
            if op != 'eye-open-product':
                raise ValueError(f'unsupported binding operation {op!r}')
            base = b.get('base')
            close = b.get('close')
            tgt = b.get('target')
            if base not in channel_idx or close not in channel_idx or tgt not in channel_idx:
                raise ValueError(f'eye-open-product references unknown channel: {b!r}')
            bindings.append(('EM_ACTION_OP_EYE_OPEN_PRODUCT',
                             channel_idx[base], channel_idx[close],
                             channel_idx[tgt], -1, 1.0, 0.0))
        elif 'input' in b:
            in_name = b['input']
            ch_name = b.get('channel')
            if in_name not in input_idx or ch_name not in channel_idx:
                raise ValueError(f'linear binding references unknown input/channel: {b!r}')
            in_i = input_idx[in_name]
            ch_i = channel_idx[ch_name]
            target_layer = -1
            if 'layer' in b:
                if b['layer'] not in layer_idx:
                    raise ValueError(f'binding references unknown layer {b["layer"]!r}')
                target_layer = layer_idx[b['layer']]
            else:
                for li, drv_in in layer_driver_input.items():
                    if drv_in == in_i and (layers[li][5] & (1 << ch_i)):
                        target_layer = li
                        break
            if target_layer < 0:
                raise ValueError(f'linear binding for input {in_name!r} -> {ch_name!r} has no matching binding layer')
            scale = float(b.get('scale', 1.0))
            bias = float(b.get('bias', 0.0))
            if not (math.isfinite(scale) and math.isfinite(bias)):
                raise ValueError(f'non-finite binding scale/bias: {b!r}')
            bindings.append(('EM_ACTION_OP_LINEAR', in_i, 0, ch_i, target_layer, scale, bias))
        else:
            raise ValueError(f'unrecognized binding entry: {b!r}')

    events = []
    event_idx = {}
    for ev in data.get('events', []):
        eid = ev.get('id')
        if not eid or eid in event_idx:
            raise ValueError(f'invalid or duplicate event id {eid!r}')
        tl = ev.get('target_layer')
        act = ev.get('action')
        ret = ev.get('retrigger', 'restart')
        if tl not in layer_idx:
            raise ValueError(f'event {eid}: unknown target_layer {tl!r}')
        if act not in clip_idx:
            raise ValueError(f'event {eid}: unknown action {act!r}')
        if ret not in RETRIGGER_MAP:
            raise ValueError(f'event {eid}: unsupported retrigger {ret!r}')
        fade_ms = int(ev.get('fade_ms', 0))
        if fade_ms < 0:
            raise ValueError(f'event {eid}: negative fade_ms {fade_ms}')
        event_idx[eid] = len(events)
        events.append((eid, layer_idx[tl], clip_idx[act], fade_ms, RETRIGGER_MAP[ret]))

    return {
        'schema': schema,
        'viewbox': (vb_w, vb_h),
        'inputs': inputs,
        'channels': channels,
        'clips': clips,
        'layers': layers,
        'bindings': bindings,
        'events': events,
        'channel_idx': channel_idx,
        'layer_idx': layer_idx,
    }


def compile_actions(data: dict, prefix: str = 'actions'):
    parsed = parse_actions(data)
    schema = parsed['schema']
    vb_w, vb_h = parsed['viewbox']
    inputs = parsed['inputs']
    channels = parsed['channels']
    clips = parsed['clips']
    layers = parsed['layers']
    bindings = parsed['bindings']
    events = parsed['events']

    up = c_ident(prefix)
    lo_prefix = prefix.lower()
    out = [
        f'/* Generated by tools/compile_actions.py from schema {schema}. Do not edit. */',
        '#pragma once',
        '#include "emote_motion/widget/em_action.h"',
        '',
    ]

    if inputs:
        out.append('enum {')
        for i, (iid, *_rest) in enumerate(inputs):
            out.append(f'    {up}_IN_{c_ident(iid)} = {i},')
        out.append(f'    {up}_INPUT_COUNT = {len(inputs)}')
        out.append('};')
    if channels:
        out.append('enum {')
        for i, (cid, *_rest) in enumerate(channels):
            out.append(f'    {up}_CH_{c_ident(cid)} = {i},')
        out.append(f'    {up}_CHANNEL_COUNT = {len(channels)}')
        out.append('};')
    if clips:
        out.append('enum {')
        for i, (aid, *_rest) in enumerate(clips):
            out.append(f'    {up}_CLIP_{c_ident(aid)} = {i},')
        out.append(f'    {up}_CLIP_COUNT = {len(clips)}')
        out.append('};')
    if layers:
        out.append('enum {')
        for i, (lid, *_rest) in enumerate(layers):
            out.append(f'    {up}_LAYER_{c_ident(lid)} = {i},')
        out.append(f'    {up}_LAYER_COUNT = {len(layers)}')
        out.append('};')
    if events:
        out.append('enum {')
        for i, (eid, *_rest) in enumerate(events):
            out.append(f'    {up}_EVENT_{c_ident(eid)} = {i},')
        out.append(f'    {up}_EVENT_COUNT = {len(events)}')
        out.append('};')
    out.append('')

    out.append(f'static const em_action_input_desc_t {lo_prefix}_inputs[] = {{')
    for iid, lo, hi, df in inputs:
        out.append(f'    {{{c_str(iid)}, {c_float(lo)}, {c_float(hi)}, {c_float(df)}}},')
    out.append('};')

    out.append(f'static const em_action_channel_desc_t {lo_prefix}_channels[] = {{')
    for cid, lo, hi, df in channels:
        out.append(f'    {{{c_str(cid)}, {c_float(lo)}, {c_float(hi)}, {c_float(df)}}},')
    out.append('};')

    for ci, (aid, _dur, _loop, tracks, markers) in enumerate(clips):
        for ti, (ch_i, interp_enum, keys) in enumerate(tracks):
            out.append(f'static const em_action_key_t {lo_prefix}_c{ci}_t{ti}_keys[] = {{')
            out.append('    ' + ', '.join(f'{{{t}, {c_float(v)}}}' for t, v in keys))
            out.append('};')
        out.append(f'static const em_action_track_t {lo_prefix}_c{ci}_tracks[] = {{')
        for ti, (ch_i, interp_enum, keys) in enumerate(tracks):
            out.append(f'    {{{ch_i}, {interp_enum}, {lo_prefix}_c{ci}_t{ti}_keys, {len(keys)}}},')
        out.append('};')
        if markers:
            out.append(f'static const em_action_marker_t {lo_prefix}_c{ci}_markers[] = {{')
            out.append('    ' + ', '.join(f'{{{mt}, {mid}}}' for mt, mid in markers))
            out.append('};')

    out.append(f'static const em_action_clip_t {lo_prefix}_clips[] = {{')
    for ci, (aid, dur, loop, tracks, markers) in enumerate(clips):
        tr_ref = f'{lo_prefix}_c{ci}_tracks' if tracks else 'NULL'
        mk_ref = f'{lo_prefix}_c{ci}_markers' if markers else 'NULL'
        out.append(f'    {{{c_str(aid)}, {dur}U, {"true" if loop else "false"}, {tr_ref}, {len(tracks)}, {mk_ref}, {len(markers)}}},')
    out.append('};')

    out.append(f'static const em_action_layer_desc_t {lo_prefix}_layers[] = {{')
    for lid, prio, mode_enum, drv_enum, def_clip, mask, weight in layers:
        low_mask = mask & ((1 << 64) - 1)
        out.append(f'    {{{c_str(lid)}, {prio}U, {mode_enum}, {drv_enum}, {def_clip}, '
                   f'0x{low_mask:016x}ULL, {c_float(weight)}, 0x{mask >> 64:08x}U}},')
    out.append('};')

    if bindings:
        out.append(f'static const em_action_binding_t {lo_prefix}_bindings[] = {{')
        for op_enum, sa, sb, tgt, li, sc, bs in bindings:
            out.append(f'    {{{op_enum}, {sa}U, {sb}U, {tgt}U, {li}, {c_float(sc)}, {c_float(bs)}}},')
        out.append('};')

    if events:
        out.append(f'static const em_action_event_desc_t {lo_prefix}_events[] = {{')
        for eid, li, ci, fms, ret_enum in events:
            out.append(f'    {{{c_str(eid)}, {li}U, {ci}U, {fms}U, {ret_enum}}},')
        out.append('};')

    out += [
        f'static const em_action_asset_t {lo_prefix}_asset = {{',
        '    .schema_version = EM_ACTION_SCHEMA_VERSION,',
        f'    .viewbox_w = {vb_w},',
        f'    .viewbox_h = {vb_h},',
        f'    .inputs = {lo_prefix}_inputs,',
        f'    .input_count = {len(inputs)},',
        f'    .channels = {lo_prefix}_channels,',
        f'    .channel_count = {len(channels)},',
        f'    .clips = {lo_prefix}_clips,',
        f'    .clip_count = {len(clips)},',
        f'    .layers = {lo_prefix}_layers,',
        f'    .layer_count = {len(layers)},',
        f'    .bindings = {"NULL" if not bindings else lo_prefix + "_bindings"},',
        f'    .binding_count = {len(bindings)},',
        f'    .events = {"NULL" if not events else lo_prefix + "_events"},',
        f'    .event_count = {len(events)},',
        '};',
    ]

    header = '\n'.join(out) + '\n'
    report = {
        'schema': schema,
        'inputs': len(inputs),
        'channels': len(channels),
        'clips': len(clips),
        'layers': len(layers),
        'bindings': len(bindings),
        'events': len(events),
        'sha256': hashlib.sha256(header.encode('utf-8')).hexdigest(),
    }
    return header, report


def generate(json_path: Path, prefix: str = 'actions'):
    data = json.loads(json_path.read_text(encoding='utf-8'))
    return compile_actions(data, prefix=prefix)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('input_json', type=Path)
    parser.add_argument('--output', type=Path)
    parser.add_argument('--prefix', default='actions')
    args = parser.parse_args()
    header, report = generate(args.input_json, prefix=args.prefix)
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(header, encoding='utf-8')
    print(json.dumps(report, sort_keys=True))
