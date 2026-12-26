"""Validate the exact catalog and payloads that will go into flash."""
import json
import math
from pathlib import Path
import struct
import tempfile
import zlib

from avatar_ems1_gate import _ensure_gate_binary, _run_native


def asset_name(name):
    if (not isinstance(name, str) or name in ('', '.', '..') or
            any(c in name for c in ('/', '\\', '\0')) or len(name.encode()) > 32):
        raise ValueError(f'Invalid mmap filename: {name!r}')
    return name


def read_catalog(data):
    def unique_fields(pairs):
        result = dict(pairs)
        if len(result) != len(pairs):
            raise ValueError('Duplicate JSON field in wardrobe catalog')
        return result
    catalog = json.loads(data, object_pairs_hook=unique_fields)
    if catalog.get('schema', 'motion.wardrobe-catalog/1') != 'motion.wardrobe-catalog/1':
        raise ValueError('Unsupported wardrobe catalog schema')
    return catalog


def looks(catalog):
    def unique(items, key):
        seen = set()
        for item in items:
            value = item.get(key)
            if not isinstance(value, str) or not value or value in seen:
                raise ValueError(f'Missing or duplicate {key}: {value!r}')
            seen.add(value)
            yield item
    for avatar in unique(catalog['avatars'], 'avatar_id'):
        yield avatar, avatar
        for outfit in unique(avatar.get('outfits', []), 'id'):
            yield avatar, outfit


def check_header(data, name):
    if len(data) < 64 or data[:4] != b'EMS1':
        raise ValueError(f'{name}: expected EMS1')
    version, _, header, size, crc = struct.unpack_from('<HHIII', data, 4)
    if (version, header, size) != (1, 64, len(data)) or zlib.crc32(data[20:]) != crc:
        raise ValueError(f'{name}: invalid EMS1 version, size or CRC')


def validate_catalog(files, target, *, portrait=None):
    catalog = read_catalog(files['catalog.json'])
    quick = target == 'quick_face_showcase'
    gate = None
    models = {}
    with tempfile.TemporaryDirectory() as tmp:
        for avatar, look in looks(catalog):
            name = asset_name(look.get('scene_file'))
            if not name.endswith('.ems1') or name not in files:
                raise ValueError(f'Expected EMS1 scene: {name}')
            if 'default_scale' in look:
                scale = look['default_scale']
                if type(scale) not in (int, float) or not math.isfinite(scale) or not .6 <= scale <= 1:
                    raise ValueError(f'{name}: default_scale outside 0.6..1.0')
            prop = look.get('prop_file')
            if prop and (not asset_name(prop).endswith('.prp') or prop not in files):
                raise ValueError(f'Invalid prop_file: {prop}')
            key = name, prop
            if key not in models:
                check_header(files[name], name)
                scene = Path(tmp) / name
                scene.write_bytes(files[name])
                if prop:
                    (Path(tmp) / prop).write_bytes(files[prop])
                gate = gate or _ensure_gate_binary()
                mode = 'catalog-portrait' if quick or name == portrait else 'catalog'
                report = _run_native(scene, mode, Path(tmp) / prop if prop else None, {}, [], gate)
                if not report['ok']:
                    raise ValueError(f"{name}: {report['errors']}")
                models[key] = {s['skin']: s['clips'] for s in report['skins']}
            skins = models[key]
            skin = look.get('scene_skin', '')
            # XiaoZhi uses 00 to select the unnamed default skin.
            if target == 'xiaozhi_dafeiyu' and skin == '00' and list(skins) == ['']:
                skin = ''
            if skin not in skins:
                raise ValueError(f'{name}: unknown scene_skin {skin!r}')
            available = set(skins[skin])
            if quick:
                # SyntheticExpressionDuration in Quick Face's roster_app.cc.
                available.update(('sparkle', 'angry', 'cry'))
            actions = look.get('opening_actions') or avatar.get('opening_actions', [])
            required = {item['id'] for item in actions}
            if len(required) != len(actions):
                raise ValueError(f'{name}: duplicate opening action')
            if quick or name == portrait:
                required.update(('idle', 'speak'))
            if required - available:
                raise ValueError(f'{name}: unavailable actions {required - available}')
