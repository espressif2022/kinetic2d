#!/usr/bin/env python3
"""Render a review sheet for Quick Face bundles with the native C player."""
import argparse
from html import escape
from pathlib import Path

from quick_face import render_ems1_frame

# The standard Quick Face idle track holds its eyes closed at 2740–2840 ms.
FRAMES = (
    ('idle', '待机', 'idle', 0, 0),
    ('blink', '闭眼', 'idle', 2770, 0),
    ('soft', '轻声', 'speak', 120, .45),
    ('talk', '张嘴', 'speak', 120, 1),
    ('return', '回正', 'idle', 3600, 0),
)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('bundles', nargs='+', type=Path)
    parser.add_argument('-o', '--output', type=Path, required=True)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    rows = ['<!doctype html><html lang="zh"><meta charset="utf-8"><title>Quick Face</title>',
            '<style>body{background:#182433;color:white;font:16px sans-serif;margin:2%}'
            'section{display:grid;grid-template-columns:repeat(5,1fr);gap:8px}'
            'img{width:100%}a{color:#a0ebd8;text-align:center}</style>',
            '<h1>Quick Face · 480 × 480</h1><p>点击任一帧查看原尺寸。口型由模拟音量驱动。</p>']
    for i, bundle in enumerate(args.bundles, 1):
        rows.append(f'<h2>{escape(bundle.name)}</h2><section>')
        for key, label, clip, ms, talk in FRAMES:
            name = f'{i:02}-{key}.png'
            frame = render_ems1_frame(bundle.resolve(), clip=clip, ms=ms, talk=talk)
            (args.output / name).write_bytes(frame)
            rows.append(f'<a href="{name}"><img src="{name}" alt="{label}">{label}</a>')
        rows.append('</section>')
    index = args.output / 'index.html'
    index.write_text('\n'.join(rows) + '</html>', encoding='utf-8')
    print(index)


if __name__ == '__main__':
    main()
