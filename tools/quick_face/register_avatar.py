#!/usr/bin/env python3
"""Register a quick_face portrait `.ems1` into a kinetic2d ESP32-S31 project catalog.

Supports three targets:
  - ``quick_face_showcase``: registers a single-view bust with idle and speech
    in the standalone carousel. No XiaoZhi checkout is needed.
  - ``roster_showcase``: adds/updates an avatar entry in
    ``projects/roster_showcase/assets/catalog.json`` (uses ``<id>_portrait.ems1`` so
    multi-view CI checks for ``*_native.ems1`` are unaffected, and omits ``scene_skin``
    for single-view compatibility).
  - ``xiaozhi_dafeiyu``: adds/updates a custom outfit under an existing role
    (default ``dafeiyu``) in ``projects/xiaozhi_dafeiyu/assets/wardrobe/catalog.json``
    so it appears in the on-device wardrobe without changing C++ ``kRoleOptions``.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import shutil
import sys

ROOT = Path(__file__).resolve().parents[2]
# Firmware mmap index table has fixed `char asset_name[32]`; `<id>_portrait.ems1` adds 14 bytes,
# so avatar/outfit IDs are strictly capped at 18 bytes (`[a-z][a-z0-9_]{1,17}`).
MAX_ASSET_NAME_BYTES = 32
VALID_ID = re.compile(r'^[a-z][a-z0-9_]{1,17}$')

# Flash asset partition ceilings (bytes) matching partitions.csv minus non-catalog fixed assets
# (roster_showcase font ~0.84 MiB + mmap table; xiaozhi srmodels.bin + paged font ~1.14 MiB).
ROSTER_ASSET_BUDGET = 0xAF0000 - (960 * 1024)       # ~10.00 MiB usable for assets/
XIAOZHI_ASSET_BUDGET = 0x970000 - (1310 * 1024)     # ~8.16 MiB usable for assets/wardrobe/

DEFAULT_PORTRAIT_ACTIONS = [
    {'id': 'speak', 'label': '说话讲解'},
    {'id': 'happy', 'label': '开心笑'},
    {'id': 'wink', 'label': '俏皮眨眼'},
    {'id': 'sparkle', 'label': '星星眼'},
    {'id': 'shy', 'label': '害羞脸红'},
    {'id': 'surprise', 'label': '惊讶'},
    {'id': 'angry', 'label': '生气鼓脸'},
    {'id': 'cry', 'label': '委屈掉泪'},
    {'id': 'sad', 'label': '泪眼难过'},
    {'id': 'think', 'label': '歪头思考'},
    {'id': 'wave', 'label': '打招呼'},
    {'id': 'listen', 'label': '专注倾听'},
    {'id': 'nod', 'label': '点头'},
    {'id': 'shake', 'label': '摇头'},
    {'id': 'sleepy', 'label': '犯困打盹'},
]


def _dir_bytes(directory: Path) -> int:
    return sum(
        p.stat().st_size for p in directory.iterdir()
        if p.is_file() and not p.name.startswith('.')
    )


def register_roster_showcase(
    ems1_path: Path,
    avatar_id: str,
    display_name: str,
    *,
    project_root: Path | None = None,
    scale: float | None = None,
    quick_face: bool = False,
    floor_shadow: bool = False,
    force: bool = False,
) -> Path:
    if not VALID_ID.fullmatch(avatar_id):
        raise ValueError(f'avatar_id must match {VALID_ID.pattern}: {avatar_id!r}')
    if not ems1_path.is_file():
        raise FileNotFoundError(ems1_path)

    if project_root is None:
        project_root = ROOT / 'projects' / ('quick_face_showcase' if quick_face else 'roster_showcase')
    assets_dir = project_root / 'assets'
    catalog_path = assets_dir / 'catalog.json'
    catalog = json.loads(catalog_path.read_text(encoding='utf-8'))

    avatars = catalog.setdefault('avatars', [])
    existing = next((item for item in avatars if item.get('avatar_id') == avatar_id), None)
    if existing is not None and not force:
        raise FileExistsError(f'avatar_id {avatar_id!r} already in {catalog_path}')
    if scale is None:
        scale = (existing or {}).get('default_scale', 0.83 if quick_face else 1.0)
    scene_filename = f'{avatar_id}_portrait.ems1'
    if len(scene_filename.encode('utf-8')) > MAX_ASSET_NAME_BYTES:
        raise ValueError(f'Asset filename {scene_filename!r} exceeds {MAX_ASSET_NAME_BYTES}-byte mmap limit')
    dest = assets_dir / scene_filename
    if dest.exists() and not force:
        raise FileExistsError(f'{dest} already exists (pass --force to overwrite)')

    existing_size = dest.stat().st_size if dest.exists() else 0
    projected = _dir_bytes(assets_dir) - existing_size + ems1_path.stat().st_size
    if projected > ROSTER_ASSET_BUDGET:
        raise RuntimeError(
            f'{project_root.name} assets would reach {projected / (1024 * 1024):.2f} MiB '
            f'(usable budget {ROSTER_ASSET_BUDGET / (1024 * 1024):.2f} MiB after font/index overhead)'
        )

    entry = {
        'avatar_id': avatar_id,
        'name': display_name,
        'default_name': display_name,
        'scene_file': scene_filename,
        'default_scale': round(scale, 3),
        'floor_shadow': bool(floor_shadow),
        'parallax': True,
        'curated_front_actions': True,
        'opening_actions': DEFAULT_PORTRAIT_ACTIONS,
        'outfits': [],
    }
    if quick_face:
        entry.update(scene_skin='', bilinear=False, opening_actions=[
            {'id': 'idle', 'label': '待机'}, {'id': 'speak', 'label': '说话'},
        ])
    if existing is None:
        avatars.append(entry)
    else:
        # Replacing the scene must not discard a custom playlist or outfits.
        existing.update(scene_file=scene_filename, name=display_name, default_name=display_name,
                        default_scale=entry['default_scale'])
        if quick_face:
            existing['scene_skin'] = ''
        else:
            existing.pop('scene_skin', None)
            existing['floor_shadow'] = floor_shadow

    if dest.resolve() != ems1_path.resolve():
        shutil.copy2(ems1_path, dest)
    catalog_path.write_text(json.dumps(catalog, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    return catalog_path


def register_xiaozhi_outfit(
    ems1_path: Path,
    outfit_id: str,
    display_name: str,
    *,
    parent_role: str = 'dafeiyu',
    project_root: Path = ROOT / 'projects/xiaozhi_dafeiyu',
    bg_top: str = '#F5F7FF',
    bg_bottom: str = '#C8D6F0',
    force: bool = False,
) -> Path:
    if not VALID_ID.fullmatch(outfit_id):
        raise ValueError(f'outfit_id must match {VALID_ID.pattern}: {outfit_id!r}')
    if not ems1_path.is_file():
        raise FileNotFoundError(ems1_path)

    wardrobe_dir = project_root / 'assets/wardrobe'
    catalog_path = wardrobe_dir / 'catalog.json'
    catalog = json.loads(catalog_path.read_text(encoding='utf-8'))

    role_entry = next(
        (a for a in catalog.get('avatars', []) if a.get('avatar_id') == parent_role),
        None,
    )
    if role_entry is None:
        raise ValueError(f'Unknown parent_role {parent_role!r} in {catalog_path}')

    scene_filename = f'{outfit_id}_portrait.ems1'
    if len(scene_filename.encode('utf-8')) > MAX_ASSET_NAME_BYTES:
        raise ValueError(f'Asset filename {scene_filename!r} exceeds {MAX_ASSET_NAME_BYTES}-byte mmap limit')
    dest = wardrobe_dir / scene_filename
    if dest.exists() and not force:
        raise FileExistsError(f'{dest} already exists (pass --force to overwrite)')

    existing_size = dest.stat().st_size if dest.exists() else 0
    projected = _dir_bytes(wardrobe_dir) - existing_size + ems1_path.stat().st_size
    if projected > XIAOZHI_ASSET_BUDGET:
        raise RuntimeError(
            f'xiaozhi_dafeiyu wardrobe would reach {projected / (1024 * 1024):.2f} MiB '
            f'(usable budget {XIAOZHI_ASSET_BUDGET / (1024 * 1024):.2f} MiB after srmodels/font overhead)'
        )

    shutil.copy2(ems1_path, dest)

    outfit = {
        'id': outfit_id,
        'name': display_name,
        'scene_file': scene_filename,
        'scene_skin': '00',
        'background': {'top': bg_top, 'bottom': bg_bottom},
    }
    outfits = role_entry.setdefault('outfits', [])
    for idx, item in enumerate(outfits):
        if item.get('id') == outfit_id:
            if not force:
                raise FileExistsError(f'outfit {outfit_id!r} already in {parent_role}')
            outfits[idx] = outfit
            break
    else:
        outfits.append(outfit)

    catalog_path.write_text(json.dumps(catalog, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    return catalog_path


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('ems1', type=Path, help='Path to compiled portrait .ems1 file')
    parser.add_argument('--target', choices=('quick_face_showcase', 'roster_showcase', 'xiaozhi_dafeiyu'), required=True)
    parser.add_argument('--id', required=True, help='Lowercase identifier (e.g. my_avatar)')
    parser.add_argument('--name', required=True, help='Display name shown on device')
    parser.add_argument('--parent-role', default='dafeiyu',
                        help='Parent role for xiaozhi_dafeiyu outfit target (default: dafeiyu)')
    parser.add_argument('--scale', type=float, help='Scale (Quick Face 0.83, Roster 1.0)')
    parser.add_argument('--floor-shadow', action='store_true',
                        help='Draw full-body floor shadow in roster_showcase (default: disabled for bust portraits)')
    parser.add_argument('--force', action='store_true', help='Overwrite existing file/entry')
    args = parser.parse_args(argv)

    if args.target in ('quick_face_showcase', 'roster_showcase'):
        if args.floor_shadow and args.target == 'quick_face_showcase':
            parser.error('--floor-shadow only applies to roster_showcase')
        out = register_roster_showcase(
            args.ems1, args.id, args.name,
            quick_face=args.target == 'quick_face_showcase',
            scale=args.scale, floor_shadow=args.floor_shadow, force=args.force,
        )
    else:
        out = register_xiaozhi_outfit(
            args.ems1, args.id, args.name, parent_role=args.parent_role, force=args.force
        )
    print(f'Registered {args.id!r} ({args.name}) -> {out}')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
