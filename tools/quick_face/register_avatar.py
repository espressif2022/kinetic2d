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
import tempfile
import runpy
import csv
import contextlib
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from catalog_release import asset_name, check_header, looks, read_catalog, validate_catalog
from release_io import directory_lock
import showcase_assets
from avatar_ems1_gate import _run_native

# Firmware mmap index table has fixed `char asset_name[32]`; `<id>_portrait.ems1` adds 14 bytes,
# so avatar/outfit IDs are strictly capped at 18 bytes (`[a-z][a-z0-9_]{1,17}`).
VALID_ID = re.compile(r'^[a-z][a-z0-9_]{1,17}$')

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


def partition_limit(path):
    with path.open() as stream:
        for row in csv.reader(stream, skipinitialspace=True):
            if row and row[0].strip() == 'assets':
                return int(row[4].strip(), 0)
    raise ValueError(f'No assets partition in {path}')


def trial_wardrobe(project, staged, base):
    # Keep the configured speech models, paged font and other fixed resources.
    builder = project.parent / '.xiaozhi_dafeiyu/scripts/build_default_assets.py'
    base = base or project / 'build/generated_assets.bin'
    if not builder.is_file() or not base.is_file():
        raise FileNotFoundError('Build XiaoZhi first or prepare.py and pass --base-assets')
    api = runpy.run_path(str(builder))
    fixed = api['read_assets_entries'](base)
    index = json.loads(fixed.pop('index.json')[0])
    old = index.pop('extra_files')
    if 'catalog.json' not in old or not index.get('srmodels') or not index.get('text_font_fcz1'):
        raise ValueError('Expected XiaoZhi wardrobe, speech models and paged font')
    for name in old:
        fixed.pop(name)
    for key in ('srmodels', 'text_font_fcz1'):
        if index[key] not in fixed:
            raise ValueError(f'Missing XiaoZhi {key} resource')
    names = sorted(p.name for p in staged.iterdir())
    for name in names:
        if not asset_name(name).isascii() or name in fixed or name in ('index.json', 'config.json'):
            raise ValueError(f'Invalid wardrobe asset: {name}')
    index['extra_files'] = names
    for name, (data, _, _) in fixed.items():
        (staged / asset_name(name)).write_bytes(data)
    (staged / 'index.json').write_text(json.dumps(index, indent=4))
    image = staged.parent / 'trial.bin'
    with contextlib.redirect_stdout(sys.stderr):
        api['pack_assets_simple'](str(staged), str(staged.parent / 'include'), str(image), 'assets')
    return image.stat().st_size


def _commit(staged, directory, names):
    # Readers take the same directory lock. Commit catalog last, roll back in reverse.
    backup = staged.parent / 'original'
    backup.mkdir()
    for name in names:
        if (directory / name).exists():
            shutil.copy2(directory / name, backup / name)
    journal = staged.parent / 'pending.json'
    journal.write_text(json.dumps(names))
    written = []
    try:
        for name in names:
            # Record intent before rename. An interrupt can arrive immediately after it.
            written.append(name)
            (staged / name).replace(directory / name)
        journal.unlink()
    except BaseException:
        for name in reversed(written):
            if (staged / name).exists():
                continue  # The rename never took place.
            if (backup / name).exists():
                (backup / name).replace(directory / name)
            else:
                (directory / name).unlink(missing_ok=True)
        journal.unlink()
        raise


def register(source, ident, display_name, target, project, *, parent_role='dafeiyu',
             scale=None, floor_shadow=False, force=False, dry_run=False, font_file=None,
             base_assets=None, bg_top='#F5F7FF', bg_bottom='#C8D6F0'):
    if not VALID_ID.fullmatch(ident) or not display_name.strip():
        raise ValueError(f'Invalid name or ID (expected {VALID_ID.pattern})')
    xz = target == 'xiaozhi_dafeiyu'
    quick = target == 'quick_face_showcase'
    directory = project / ('assets/wardrobe' if xz else 'assets')
    catalog_path = directory / 'catalog.json'
    filename = asset_name(f'{ident}_portrait.ems1')
    dest = directory / filename
    with directory_lock(directory):
        if catalog_path.is_symlink() or dest.is_symlink():
            raise ValueError('Refusing to replace symlink')
        if any(directory.parent.glob('.register-*/pending.json')):
            raise RuntimeError('Resolve interrupted registration in .register-*/original first')
        catalog = read_catalog(catalog_path.read_bytes())
        references = list(looks(catalog))
        entries = catalog['avatars']
        key = 'avatar_id'
        if xz:
            parent = next((a for a in entries if a['avatar_id'] == parent_role), None)
            if not parent:
                raise ValueError(f'Unknown parent_role: {parent_role}')
            entries = parent.setdefault('outfits', [])
            key = 'id'
        existing = next((e for e in entries if e[key] == ident), None)
        if (existing or dest.exists()) and not force:
            raise FileExistsError(f'{ident} already registered or {dest} exists')
        if any(e is not existing and e.get('scene_file') == filename for _, e in references):
            raise ValueError(f'Cannot replace shared scene {filename}')
        if dest.exists() and (not existing or existing.get('scene_file') != filename):
            raise FileExistsError(f'Unowned destination: {dest}')
        if scale is not None and not .6 <= scale <= 1.:
            raise ValueError('Expected scale in 0.6..1.0')
        data = source.read_bytes()
        check_header(data, source)
        added = existing is None
        if added:
            existing = {key: ident}
            entries.append(existing)
            if not xz:
                actions = ([{'id': 'idle', 'label': '待机'}, {'id': 'speak', 'label': '说话'}]
                           if quick else DEFAULT_PORTRAIT_ACTIONS)
                existing.update(parallax=True, curated_front_actions=True,
                                opening_actions=actions, outfits=[])
                if quick:
                    existing['bilinear'] = False
        existing.update(name=display_name, scene_file=filename)
        if xz:
            existing.update(scene_skin='00', background={'top': bg_top, 'bottom': bg_bottom})
        else:
            if scale is None:
                scale = existing.get('default_scale', .83 if quick else 1.)
            existing.update(default_name=display_name, default_scale=round(scale, 3),
                            floor_shadow=bool(floor_shadow))
            if quick:
                existing['scene_skin'] = ''
            else:
                existing.pop('scene_skin', None)
        if added and not quick and not xz:
            # Older portraits have fewer clips. Never edit a user's existing playlist.
            with tempfile.TemporaryDirectory() as work:
                sample = Path(work) / filename
                sample.write_bytes(data)
                report = _run_native(sample, 'catalog-portrait', None, {}, [])
                if not report['ok']:
                    raise ValueError(report['errors'])
                clips = set(report['skins'][0]['clips'])
                existing['opening_actions'] = [a for a in DEFAULT_PORTRAIT_ACTIONS if a['id'] in clips]
        cat = (json.dumps(catalog, ensure_ascii=False, indent=2, allow_nan=False) + '\n').encode()
        limit = partition_limit(project / ('overlay/partitions.csv' if xz else 'partitions.csv'))
        if len(data) + len(cat) > limit:
            raise ValueError('Portrait exceeds partition limit')
        tmp = Path(tempfile.mkdtemp(prefix='.register-', dir=None if dry_run else directory.parent))
        try:
            staged = tmp / 'assets'
            staged.mkdir()
            (staged / filename).write_bytes(data)
            (staged / 'catalog.json').write_bytes(cat)
            if xz:
                for p in directory.iterdir():
                    if p.name.startswith('.') or p in (dest, catalog_path):
                        continue
                    if not p.is_file() or p.is_symlink():
                        raise ValueError(f'Expected flat wardrobe: {p}')
                    shutil.copy2(p, staged / p.name)
                validate_catalog({p.name: p.read_bytes() for p in staged.iterdir()},
                                 target, portrait=filename)
                size = trial_wardrobe(project, staged, base_assets)
            else:
                overrides = {filename: staged / filename, 'catalog.json': staged / 'catalog.json'}
                items = showcase_assets.collect_inputs(project, font_file, overrides=overrides)
                size = len(showcase_assets.build_image(items, limit, target, portrait=filename))
            if size > limit:
                raise ValueError(f'{size} bytes exceeds partition limit {limit}')
            if dry_run:
                return dict(target=target, paths=[str(dest), str(catalog_path)],
                            packed_bytes=size, remaining_bytes=limit-size, dry_run=True)
            _commit(staged, directory, [filename, 'catalog.json'])
            return catalog_path
        finally:
            if not (tmp / 'pending.json').exists():
                shutil.rmtree(tmp)


def register_roster_showcase(ems1_path, avatar_id, display_name, *, project_root=None,
                             quick_face=False, **options):
    target = 'quick_face_showcase' if quick_face else 'roster_showcase'
    return register(ems1_path, avatar_id, display_name, target,
                    project_root or ROOT / 'projects' / target, **options)


def register_xiaozhi_outfit(ems1_path, outfit_id, display_name, *, project_root=None, **options):
    return register(ems1_path, outfit_id, display_name, 'xiaozhi_dafeiyu',
                    project_root or ROOT / 'projects/xiaozhi_dafeiyu', **options)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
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
    parser.add_argument('--dry-run', action='store_true')
    parser.add_argument('--font-file', type=Path, help='Configured Showcase font')
    parser.add_argument('--base-assets', type=Path, help='Configured XiaoZhi generated_assets.bin')
    args = parser.parse_args(argv)

    if args.target in ('quick_face_showcase', 'roster_showcase'):
        if args.floor_shadow and args.target == 'quick_face_showcase':
            parser.error('--floor-shadow only applies to roster_showcase')
        out = register_roster_showcase(
            args.ems1, args.id, args.name,
            quick_face=args.target == 'quick_face_showcase',
            scale=args.scale, floor_shadow=args.floor_shadow, force=args.force, dry_run=args.dry_run, font_file=args.font_file,
        )
    else:
        out = register_xiaozhi_outfit(
            args.ems1, args.id, args.name, parent_role=args.parent_role, force=args.force,
            dry_run=args.dry_run, base_assets=args.base_assets
        )
    if args.dry_run:
        print(json.dumps(out, ensure_ascii=False))
        return 0
    print(f'Registered {args.id!r} ({args.name}) -> {out}')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
