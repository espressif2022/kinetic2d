#!/usr/bin/env python3
"""Canonicalize standard authoring SVG primitives into strict motion.scene/1 SVG.

Converts <rect>, <line>, <polyline>, <polygon>, inline style="...", editor metadata,
and path commands H/h, V/v, Q/q, T/t, S/s into strict <path d="M ... L/C ... [Z]">
and explicit presentation attributes accepted by tools/compile_scene.py.
"""
from __future__ import annotations

import argparse
import math
from pathlib import Path
import re
import xml.etree.ElementTree as ET

SVG_NS = 'http://www.w3.org/2000/svg'
ET.register_namespace('', SVG_NS)

KAPPA = 0.5522847498
STYLE_PROPS = frozenset({'fill', 'stroke', 'stroke-width', 'fill-rule', 'clip-path', 'opacity'})
TOKEN_RE = re.compile(r'[A-Za-z]|[-+]?(?:\d*\.\d+|\d+\.?\d*)(?:[eE][-+]?\d+)?')


def _fmt(v: float) -> str:
    if abs(v) < 1e-9:
        v = 0.0
    s = f'{v:.4f}'.rstrip('0').rstrip('.')
    return s or '0'


def normalize_path_d(data: str) -> str:
    """Elevate H/V/Q/T/S and relative commands into canonical absolute M/L/C/Z."""
    tokens = TOKEN_RE.findall(data)
    if not tokens:
        raise ValueError('Empty path data')

    out: list[str] = []
    idx = 0
    cmd = ''
    cx, cy = 0.0, 0.0
    sx, sy = 0.0, 0.0
    prev_ctrl: tuple[float, float] | None = None
    prev_op = ''

    def take(n: int) -> list[float]:
        nonlocal idx
        if idx + n > len(tokens):
            raise ValueError(f'Incomplete SVG path command {cmd!r}')
        vals = [float(tokens[idx + k]) for k in range(n)]
        idx += n
        return vals

    while idx < len(tokens):
        if tokens[idx].isalpha():
            cmd = tokens[idx]
            idx += 1
        if not cmd:
            raise ValueError('Path must start with M/m')
        op = cmd.upper()
        rel = cmd.islower()

        if op == 'M':
            x, y = take(2)
            if rel:
                x += cx
                y += cy
            cx, cy = x, y
            sx, sy = x, y
            out.append(f'M {_fmt(cx)} {_fmt(cy)}')
            cmd = 'l' if rel else 'L'
            prev_ctrl = None
            prev_op = 'M'
        elif op == 'L':
            x, y = take(2)
            if rel:
                x += cx
                y += cy
            cx, cy = x, y
            out.append(f'L {_fmt(cx)} {_fmt(cy)}')
            prev_ctrl = None
            prev_op = 'L'
        elif op == 'H':
            (x,) = take(1)
            cx = cx + x if rel else x
            out.append(f'L {_fmt(cx)} {_fmt(cy)}')
            prev_ctrl = None
            prev_op = 'H'
        elif op == 'V':
            (y,) = take(1)
            cy = cy + y if rel else y
            out.append(f'L {_fmt(cx)} {_fmt(cy)}')
            prev_ctrl = None
            prev_op = 'V'
        elif op == 'C':
            x1, y1, x2, y2, x, y = take(6)
            if rel:
                x1, y1 = x1 + cx, y1 + cy
                x2, y2 = x2 + cx, y2 + cy
                x, y = x + cx, y + cy
            out.append(f'C {_fmt(x1)} {_fmt(y1)} {_fmt(x2)} {_fmt(y2)} {_fmt(x)} {_fmt(y)}')
            prev_ctrl = (x2, y2)
            cx, cy = x, y
            prev_op = 'C'
        elif op == 'S':
            x2, y2, x, y = take(4)
            if rel:
                x2, y2 = x2 + cx, y2 + cy
                x, y = x + cx, y + cy
            if prev_op in ('C', 'S') and prev_ctrl is not None:
                x1 = 2.0 * cx - prev_ctrl[0]
                y1 = 2.0 * cy - prev_ctrl[1]
            else:
                x1, y1 = cx, cy
            out.append(f'C {_fmt(x1)} {_fmt(y1)} {_fmt(x2)} {_fmt(y2)} {_fmt(x)} {_fmt(y)}')
            prev_ctrl = (x2, y2)
            cx, cy = x, y
            prev_op = 'S'
        elif op == 'Q':
            qx, qy, x, y = take(4)
            if rel:
                qx, qy = qx + cx, qy + cy
                x, y = x + cx, y + cy
            c1x = cx + (2.0 / 3.0) * (qx - cx)
            c1y = cy + (2.0 / 3.0) * (qy - cy)
            c2x = x + (2.0 / 3.0) * (qx - x)
            c2y = y + (2.0 / 3.0) * (qy - y)
            out.append(f'C {_fmt(c1x)} {_fmt(c1y)} {_fmt(c2x)} {_fmt(c2y)} {_fmt(x)} {_fmt(y)}')
            prev_ctrl = (qx, qy)
            cx, cy = x, y
            prev_op = 'Q'
        elif op == 'T':
            x, y = take(2)
            if rel:
                x, y = x + cx, y + cy
            if prev_op in ('Q', 'T') and prev_ctrl is not None:
                qx = 2.0 * cx - prev_ctrl[0]
                qy = 2.0 * cy - prev_ctrl[1]
            else:
                qx, qy = cx, cy
            c1x = cx + (2.0 / 3.0) * (qx - cx)
            c1y = cy + (2.0 / 3.0) * (qy - cy)
            c2x = x + (2.0 / 3.0) * (qx - x)
            c2y = y + (2.0 / 3.0) * (qy - y)
            out.append(f'C {_fmt(c1x)} {_fmt(c1y)} {_fmt(c2x)} {_fmt(c2y)} {_fmt(x)} {_fmt(y)}')
            prev_ctrl = (qx, qy)
            cx, cy = x, y
            prev_op = 'T'
        elif op == 'Z':
            out.append('Z')
            cx, cy = sx, sy
            prev_ctrl = None
            prev_op = 'Z'
        else:
            raise ValueError(f'Unsupported SVG path command {cmd!r} (arc A requires pre-flattening to C)')
    return ' '.join(out)


def _rect_to_path_d(attrs: dict[str, str]) -> str:
    x = float(attrs.get('x', '0'))
    y = float(attrs.get('y', '0'))
    w = float(attrs['width'])
    h = float(attrs['height'])
    if w <= 0 or h <= 0:
        raise ValueError(f'Invalid rect dimensions width={w}, height={h}')
    rx_raw = attrs.get('rx')
    ry_raw = attrs.get('ry')
    rx = float(rx_raw) if rx_raw is not None else (float(ry_raw) if ry_raw is not None else 0.0)
    ry = float(ry_raw) if ry_raw is not None else rx
    rx = min(max(rx, 0.0), w * 0.5)
    ry = min(max(ry, 0.0), h * 0.5)
    if rx == 0.0 or ry == 0.0:
        return (
            f'M {_fmt(x)} {_fmt(y)} '
            f'L {_fmt(x + w)} {_fmt(y)} '
            f'L {_fmt(x + w)} {_fmt(y + h)} '
            f'L {_fmt(x)} {_fmt(y + h)} Z'
        )
    kx, ky = rx * KAPPA, ry * KAPPA
    parts = [
        f'M {_fmt(x + rx)} {_fmt(y)}',
        f'L {_fmt(x + w - rx)} {_fmt(y)}',
        f'C {_fmt(x + w - rx + kx)} {_fmt(y)} {_fmt(x + w)} {_fmt(y + ry - ky)} {_fmt(x + w)} {_fmt(y + ry)}',
        f'L {_fmt(x + w)} {_fmt(y + h - ry)}',
        f'C {_fmt(x + w)} {_fmt(y + h - ry + ky)} {_fmt(x + w - rx + kx)} {_fmt(y + h)} {_fmt(x + w - rx)} {_fmt(y + h)}',
        f'L {_fmt(x + rx)} {_fmt(y + h)}',
        f'C {_fmt(x + rx - kx)} {_fmt(y + h)} {_fmt(x)} {_fmt(y + h - ry + ky)} {_fmt(x)} {_fmt(y + h - ry)}',
        f'L {_fmt(x)} {_fmt(y + ry)}',
        f'C {_fmt(x)} {_fmt(y + ry - ky)} {_fmt(x + rx - kx)} {_fmt(y)} {_fmt(x + rx)} {_fmt(y)}',
        'Z',
    ]
    return ' '.join(parts)


def _poly_to_path_d(points_str: str, closed: bool) -> str:
    nums = [float(v) for v in re.findall(r'[-+]?(?:\d*\.\d+|\d+\.?\d*)(?:[eE][-+]?\d+)?', points_str)]
    if len(nums) < 4 or len(nums) % 2 != 0:
        raise ValueError(f'Invalid polygon/polyline points: {points_str!r}')
    pts = [(nums[i], nums[i + 1]) for i in range(0, len(nums), 2)]
    segs = [f'M {_fmt(pts[0][0])} {_fmt(pts[0][1])}']
    segs.extend(f'L {_fmt(px)} {_fmt(py)}' for px, py in pts[1:])
    if closed:
        segs.append('Z')
    return ' '.join(segs)


def _expand_inline_style(attrs: dict[str, str]) -> None:
    style_raw = attrs.pop('style', None)
    if not style_raw:
        return
    for decl in style_raw.split(';'):
        if ':' not in decl:
            continue
        k, v = (s.strip() for s in decl.split(':', 1))
        if k in STYLE_PROPS and k not in attrs:
            attrs[k] = v


def normalize_svg_text(svg_text: str) -> str:
    if '<!DOCTYPE' in svg_text:
        raise ValueError('SVG DTD is not supported')
    root = ET.fromstring(svg_text)

    def transform_node(parent: ET.Element | None, node: ET.Element) -> ET.Element | None:
        tag = node.tag.rsplit('}', 1)[-1]
        if tag in ('metadata', 'namedview'):
            return None

        # Strip foreign namespace attributes (inkscape:, sodipodi:, data-name, xml:space)
        clean_attrib: dict[str, str] = {}
        for k, v in node.attrib.items():
            if '}' in k:
                local = k.rsplit('}', 1)[-1]
                if local == 'href':
                    clean_attrib['href'] = v
                continue
            if k in ('data-name', 'xmlns:xlink', 'version'):
                continue
            clean_attrib[k] = v
        _expand_inline_style(clean_attrib)

        ns_prefix = f'{{{SVG_NS}}}' if node.tag.startswith('{') else ''
        if tag == 'rect':
            d = _rect_to_path_d(clean_attrib)
            for k in ('x', 'y', 'width', 'height', 'rx', 'ry'):
                clean_attrib.pop(k, None)
            clean_attrib['d'] = d
            if clean_attrib.get('fill', 'nonzero') != 'none' and 'fill-rule' not in clean_attrib:
                clean_attrib['fill-rule'] = 'nonzero'
            new_el = ET.Element(f'{ns_prefix}path', clean_attrib)
            return new_el
        if tag == 'line':
            x1 = float(clean_attrib.pop('x1', '0'))
            y1 = float(clean_attrib.pop('y1', '0'))
            x2 = float(clean_attrib.pop('x2', '0'))
            y2 = float(clean_attrib.pop('y2', '0'))
            clean_attrib['d'] = f'M {_fmt(x1)} {_fmt(y1)} L {_fmt(x2)} {_fmt(y2)}'
            clean_attrib.setdefault('fill', 'none')
            return ET.Element(f'{ns_prefix}path', clean_attrib)
        if tag in ('polygon', 'polyline'):
            pts = clean_attrib.pop('points', '')
            clean_attrib['d'] = _poly_to_path_d(pts, closed=(tag == 'polygon'))
            if tag == 'polyline':
                clean_attrib.setdefault('fill', 'none')
            elif clean_attrib.get('fill', 'nonzero') != 'none' and 'fill-rule' not in clean_attrib:
                clean_attrib['fill-rule'] = 'nonzero'
            return ET.Element(f'{ns_prefix}path', clean_attrib)
        if tag == 'path' and 'd' in clean_attrib:
            clean_attrib['d'] = normalize_path_d(clean_attrib['d'])
            if clean_attrib.get('fill', 'nonzero') != 'none' and 'fill-rule' not in clean_attrib:
                clean_attrib['fill-rule'] = 'nonzero'

        node.attrib.clear()
        node.attrib.update(clean_attrib)
        new_children: list[ET.Element] = []
        for child in list(node):
            replaced = transform_node(node, child)
            if replaced is not None:
                new_children.append(replaced)
        node[:] = new_children
        return node

    out_root = transform_node(None, root)
    assert out_root is not None
    return ET.tostring(out_root, encoding='unicode')


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('input', type=Path)
    parser.add_argument('-o', '--output', type=Path, required=True)
    args = parser.parse_args()
    normalized = normalize_svg_text(args.input.read_text(encoding='utf-8'))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(normalized + '\n', encoding='utf-8')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
