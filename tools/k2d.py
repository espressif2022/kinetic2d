#!/usr/bin/env python3
"""Kinetic2D host tools. Creating an artifact never registers it or flashes a device."""
import argparse
import contextlib
import io
import json
import math
from pathlib import Path
import struct
import zlib
from xml.etree import ElementTree as ET
import subprocess
import sys
import tempfile
import zipfile

sys.dont_write_bytecode = True
TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parent
sys.path[:0] = [str(TOOLS / 'quick_face'), str(TOOLS / 'rig2'), str(ROOT)]
from catalog_release import check_header
from release_io import atomic_write, read_zip_member
import k2d_stage as rig

ROUTES = {'image': 'quick_face', 'quick_zip': 'quick_face', 'quick_project': 'quick_face', 'recipe': 'quick_face',
          'scene': 'motion_rig', 'motion_zip': 'motion_rig', 'motion_project': 'motion_rig', 'svg': 'motion_rig', 'actions': 'motion_rig',
          'ems1': 'ems1', 'rig2': 'rig2', 'manifest': 'rig2', 'stage_project': 'rig2',
          'stage_zip': 'rig2', 'hand_manifest': 'hands', 'hnd1': 'hands',
          'rig1': 'legacy', 'zbg1': 'background', 'sng1': 'singing'}
SHOWCASES = ('quick_face_showcase', 'roster_showcase', 'xiaozhi_dafeiyu')
BANK = ROOT / 'projects/tianyi_vmd/main'


def classify(path):
    if path.is_dir():
        if not (path / 'project.json').exists() and (path / 'recipe.json').is_file():
            return 'quick_project'
        return 'motion_project' if rig.configuration(path)['schema'] == rig.MOTION else 'stage_project'
    with path.open('rb') as f:
        start = f.read(32)
    if start[:4] in (b'EMS1', b'RIG2', b'RIG1', b'HND1', b'SNG1', b'ZBG1'):
        return start[:4].decode().lower()
    if start.startswith(b'PK'):
        with zipfile.ZipFile(path) as z:
            if 'project.json' in z.namelist():
                if z.getinfo('project.json').file_size > 1 << 20:
                    raise ValueError('Oversized project.json')
                schema = json.loads(read_zip_member(z, 'project.json', 1 << 20))['schema']
                return {rig.SCHEMA: 'stage_zip', rig.MOTION: 'motion_zip'}[schema]
            if {'recipe.json', 'source.png', 'meta.json'} <= set(z.namelist()):
                return 'quick_zip'
        raise ValueError('Unknown project ZIP')
    if start.startswith((b'\x89PNG\r\n\x1a\n', b'\xff\xd8\xff')) or start[8:12] == b'WEBP':
        return 'image'
    if path.suffix.lower() == '.svg' and start.lstrip().startswith(b'<'):
        return 'svg'
    if start.lstrip().startswith(b'{') or path.suffix == '.json':
        doc = json.loads(path.read_bytes())
        if 'directions' in doc or 'parts' in doc and 'profile' in doc:
            return 'manifest'
        if 'sheet' in doc and 'poses' in doc:
            return 'hand_manifest'
        if doc.get('schema') == 'kinetic2d.quick-face/1' or 'anchors' in doc and 'views' not in doc:
            return 'recipe'
        schema = doc.get('schema')
        if schema in ('motion.scene/1', 'motion.actions/1'):
            return 'scene' if schema == 'motion.scene/1' else 'actions'
    raise ValueError(f'Unsupported input: {path}')


def scene_files(path):
    from compile_scene import parse_svg
    doc = json.loads(path.read_bytes())
    views = doc.get('views', {'0': doc})
    refs = {v['svg'] for v in views.values()}
    for name in tuple(refs):
        _, shapes, *_ = parse_svg(rig.local(path.parent, name), normalize=doc.get('normalize_svg', False))
        refs.update(s['image'] for s in shapes if s.get('image'))
    refs.update(t['file'] for t in doc.get('textures', []))
    if 'motion' in doc:
        refs.add(doc['motion'])
    edits = path.with_suffix('.rig-edits.json')
    if edits.exists():
        refs.add(edits.name)
    for name in refs:
        if not rig.local(path.parent, name).is_file():
            raise ValueError(f'Missing scene dependency: {name}')
    return sorted(map(float, views)), sorted(refs | {path.name})


def view_table(data):
    count, start, strings, length = struct.unpack_from('<4I', data, 20)
    if not count or start + count*16 > len(data) or strings + length > len(data):
        raise ValueError('Invalid EMS1 view table')
    by_skin = {}
    for i in range(count):
        angle, off, size, skin = struct.unpack_from('<fIII', data, start + 16*i)
        if not math.isfinite(angle) or off + size > len(data) or skin >= length:
            raise ValueError(f'Invalid EMS1 view record {i}')
        end = data.find(b'\0', strings + skin, strings + length)
        if end < 0:
            raise ValueError(f'Unterminated skin in view record {i}')
        name = data[strings + skin:end].decode('utf-8')
        by_skin.setdefault(name, []).append(angle)
    return by_skin


def inspect(path, r):
    kind = classify(path)
    route = ROUTES[kind]
    r.update(input_type=kind, route=route, source_available=kind in
             ('scene', 'motion_project', 'motion_zip', 'manifest', 'image', 'hand_manifest', 'stage_project', 'stage_zip', 'quick_zip'))
    if kind == 'quick_project':
        import recipe
        recipe.settings(json.loads(rig.local(path, 'recipe.json').read_bytes()))
        if not rig.local(path, 'source.png').is_file():
            raise ValueError('Missing source.png')
        r['source_available'] = True
    r['candidate_targets'] = {
        'quick_face': ['ems1', *SHOWCASES], 'motion_rig': ['ems1', *SHOWCASES],
        'ems1': ['ems1', *SHOWCASES, 'tianyi_stage'],
        'rig2': ['tianyi_stage'], 'hands': ['tianyi_stage']
    }.get(route, []) if r['source_available'] or kind in ('ems1', 'rig2', 'hnd1') else []
    r['checks'].append('input_type')
    if path.is_file():
        r['input_sha256'] = rig.digest(path.read_bytes())
        r['budget']['input_bytes'] = path.stat().st_size
    if kind == 'ems1':
        data = path.read_bytes()
        check_header(data, path.name)
        by_skin = view_table(data)
        r.update(views=sum(map(len, by_skin.values())), angles_by_skin=by_skin)
        r['checks'].append('ems1_header_crc')
    elif kind == 'rig2':
        r['budget']['role'] = rig.stage.rig_info(path.read_bytes(), path)
    elif kind == 'manifest':
        r['inventory'] = rig.inventory(path, json.loads(path.read_bytes()))
    elif kind in ('scene', 'motion_project'):
        if kind == 'motion_project':
            path = rig.local(path, rig.configuration(path)['entry'])
        r['angles'], r['dependencies'] = scene_files(path)
    elif kind == 'hand_manifest':
        sheet = json.loads(path.read_bytes())['sheet']
        if not rig.local(path.parent, sheet).is_file():
            raise ValueError(f'Missing hand sheet: {sheet}')
    elif kind == 'stage_project':
        cfg = rig.configuration(path)
        scope = cfg.get('scope', 'stage')
        r['scope'] = scope
        entry = rig.local(path, cfg['entry'])
        r['inventory'] = rig.inventory(entry, json.loads(entry.read_bytes()))
        if 'companion' in cfg:
            other = rig.local(path, cfg['companion'])
            r['companion'] = rig.inventory(other, json.loads(other.read_bytes()))
        if 'hands' in cfg:
            hands = rig.local(path, cfg['hands'])
            sheet = json.loads(hands.read_bytes())['sheet']
            if not rig.local(hands.parent, sheet).is_file():
                raise ValueError(f'Missing hand sheet: {sheet}')
        if scope == 'stage':
            for name in rig.BANKS:
                if not rig.local(path, 'stage/' + name).is_file():
                    raise ValueError(f'Missing motion bank: {name}')
            rig.stage.read_background(rig.local(path, 'stage/live_stage.bg'))
        elif (path / 'stage').exists():
            raise ValueError('Model-scoped project must not contain stage/ assets')
    elif kind == 'image':
        from quick_face import open_rgba_image
        r['dimensions'] = open_rgba_image(path).size
    elif kind == 'zbg1':
        rig.stage.read_background(path)
    elif kind == 'recipe':
        import recipe
        recipe.settings(json.loads(path.read_bytes()))
    r['next'] = {
        'svg': 'Create a motion.scene/1 file with node pivots and view references.',
        'actions': 'Supply the motion.scene/1 that references these actions.',
        'recipe': 'Supply an image and pass this JSON via --recipe.',
        'rig1': 'Use the legacy stage packer with explicit --allow-rig1.',
        'ems1': 'Validate with the intended player. Original source cannot be inferred.',
        'rig2': 'Validate with tianyi_stage. Original source cannot be inferred.',
        'motion_zip': 'Import into a new directory to verify all digests and recompile.',
        'stage_zip': 'Import into a new directory to verify all digests and recompile.',
    }.get(kind, 'Validate the input with the intended target.')
    return kind


def ems_model(path, kind, args, work, r):
    if kind == 'ems1':
        return path
    model = work / 'avatar.ems1'
    if kind in ('scene', 'motion_project'):
        if kind == 'motion_project':
            path = rig.local(path, rig.configuration(path)['entry'])
        from compile_scene import compile_scene_ems1
        blob, _ = compile_scene_ems1(path, all_views=True)
        model.write_bytes(blob)
        r['checks'].append('all_views_compiled')
    elif kind in ('image', 'quick_zip', 'quick_project'):
        import quick_face as q
        if args.recipe and args.anchors:
            raise ValueError('Use --recipe or --anchors, not both')
        if kind == 'quick_project':
            args.recipe = rig.local(path, 'recipe.json')
            path = rig.local(path, 'source.png')
        if kind == 'quick_zip':
            copy = work / 'input.zip'
            copy.write_bytes(path.read_bytes())
            path = copy
        info = q.compile_portrait_cli(path, model, preset=json.loads(args.recipe.read_bytes()) if args.recipe else None,
                               anchors=q._parse_anchors_arg(args.anchors) if args.anchors else None,
                               archive=work / 'project.zip' if args.command in ('export', 'import') else None,
                               include_original=args.include_original)
        r['anchors'] = info['anchors']
        r['checks'].append('portrait_compiled')
    else:
        raise ValueError(r['next'])
    return model


def ems_preview(path, ms, angle, clip):
    import quick_face as q
    if not q.FRAME_BIN.is_file():
        raise ValueError('Build rig_frame first: cmake -S tools/quick_face -B tools/quick_face/build && '
                         'cmake --build tools/quick_face/build')
    raw = subprocess.check_output([q.FRAME_BIN, path, str(clip), str(ms), str(angle), '-'], timeout=20)
    return q._rgb565_to_png(raw)


def publish(path, args, r):
    import register_avatar as reg
    if args.target not in SHOWCASES or not args.id or not args.name:
        raise ValueError('register requires --target, --id and --name')
    if not args.dry_run and not args.write:
        raise ValueError('Select --dry-run or --write explicitly')
    options = dict(force=args.force, dry_run=args.dry_run)
    if args.target == 'xiaozhi_dafeiyu':
        out = reg.register_xiaozhi_outfit(path, args.id, args.name, parent_role=args.parent_role or 'dafeiyu',
                                         base_assets=args.base_assets, **options)
    else:
        out = reg.register_roster_showcase(path, args.id, args.name, font_file=args.font_file,
                                          quick_face=args.target == SHOWCASES[0], **options)
    if args.dry_run:
        r['plan'] = out['paths']
        r['budget'].update(packed_bytes=out['packed_bytes'], remaining_bytes=out['remaining_bytes'])
    else:
        r['outputs'].append(str(out))
    r['checks'].append('trial_pack')


def run_ems(path, kind, args, work, r):
    from avatar_ems1_gate import _run_native
    model = ems_model(path, kind, args, work, r)
    data = model.read_bytes()
    check_header(data, model.name)
    target = args.target
    r['runtime_sha256'] = rig.digest(data)
    r['budget']['runtime_bytes'] = len(data)
    if target == 'tianyi_stage':
        files = {name: (BANK / name).read_bytes() for name in rig.BANKS}
        files['tianyi_live.ems1'] = data
        files['live_stage.bg'] = rig.stage.read_background(ROOT / 'projects/tianyi_stage/wardrobe/live_stage.bg')
        try:
            frame = rig.probe(files, r, args.command == 'preview', args.ms)
        except ValueError as exc:
            raise ValueError(f'{path.name}: native stage loader rejected EMS1 (bust or missing stage parts)') from exc
        if frame:
            from quick_face import _rgb565_to_png
            return _rgb565_to_png(frame)
        return data
    elif target not in (None, 'ems1', *SHOWCASES):
        raise ValueError(f'EMS1 cannot target {target}')
    portrait = target == SHOWCASES[0] or kind in ('image', 'quick_zip', 'quick_project')
    mode = 'catalog-portrait' if portrait else 'catalog'
    probe = _run_native(model, mode, None, {}, [])
    if not probe['ok']:
        raise ValueError(probe['errors'])
    r.update(skins=probe['skins'], views=probe['views'])
    r['checks'].append('native_' + mode)
    if target in SHOWCASES and args.command != 'register':
        r['skipped'].append('catalog_and_partition: use register --dry-run')
    if args.command == 'preview':
        angles = r.get('angles_by_skin') or view_table(data)
        r['angles_by_skin'] = angles
        if not any(abs(math.remainder(a - args.angle, 360)) < 1e-4
                   for values in angles.values() for a in values):
            r['diagnostics'].append(f'No exact view at {args.angle:g} degrees. '
                                    'The player uses the nearest available angle.')
        return ems_preview(model, args.ms, args.angle, args.clip)
    if args.command in ('export', 'import'):
        if kind in ('scene', 'motion_project'):
            if kind == 'motion_project':
                path = rig.local(path, rig.configuration(path)['entry'])
            entries = {'source/' + n: rig.local(path.parent, n).read_bytes() for n in r['dependencies']}
            entries['runtime/avatar.ems1'] = data
            entries['review/full.png'] = ems_preview(model, 0, 0, 0)
            return rig.package(entries, dict(schema=rig.MOTION, scope='model', entry='source/' + path.name,
                               compiler_sha256=rig.digest((TOOLS / 'compile_scene.py').read_bytes())))
        if kind not in ('image', 'quick_zip', 'quick_project'):
            raise ValueError('Editable portrait export requires an image or Quick Face project')
        return (work / 'project.zip').read_bytes()
    if args.command == 'register':
        if kind != 'ems1':
            raise ValueError('Build the EMS1 before registering it')
        publish(model, args, r)
    return data


def run_stage(path, kind, args, r):
    if args.target not in (None, 'tianyi_stage'):
        raise ValueError('RIG2 requires tianyi_stage')
    if args.command == 'register':
        raise ValueError('RIG2 is a stage role, not a wardrobe portrait')
    if args.command in ('import', 'export') and kind == 'rig2':
        raise ValueError('Runtime RIG2 has no editable sources')
    files, sources, manifest = rig.stage_inputs(path, kind, args)
    preview = args.command in ('preview', 'export', 'import')
    if args.command != 'pack':
        frame = rig.probe(files, r, preview, args.ms)
    primary = files['stage_primary.rig2']
    r['runtime_sha256'] = rig.digest(primary)
    r['profile'] = manifest['profile']
    r['scope'] = manifest['scope']
    if args.command == 'pack':
        import register_avatar
        project = ROOT / 'projects/tianyi_stage'
        font = args.font_file or project / 'managed_components/78__xiaozhi-fonts' / 'cbin/font_noto_sans_common_16_4.bin'
        labels = project / 'main/stage_ui_text.h'
        if args.out.resolve() in {font.resolve(), labels.resolve()}:
            raise ValueError(f'Output would overwrite an input dependency: {args.out}')
        files['font_stage_ui.bin'] = rig.stage.load_full_ui_font(font, labels)
        limit = register_avatar.partition_limit(project / 'partitions.csv')
        entries = sorted(files.items(), key=lambda entry: rig.stage.sort_key(entry[0]))
        caches = rig.stage.pack_assets(entries, args.out, limit)
        rig.record_budget(files, r, caches)
        size = args.out.stat().st_size
        r['budget'].update(packed_bytes=size, remaining_bytes=limit-size)
        r['outputs'].append(str(args.out))
        r['checks'].append('partition')
        return
    if preview:
        from quick_face import _rgb565_to_png
        png = _rgb565_to_png(frame)
        if args.command == 'preview':
            return png
        return rig.archive(files, sources, manifest, png, r)
    return primary


def execute(args, r, work):
    path = args.input.resolve()
    kind = inspect(path, r)
    cmd = args.command
    if args.route and args.route != r['route']:
        raise ValueError(f"Detected {r['route']}, requested {args.route}")
    if cmd != 'register' and (args.dry_run or args.write or args.force or args.id or args.name or args.base_assets):
        raise ValueError('Registration options are only valid for register')
    if args.parent_role is not None and (cmd != 'register' or args.target != 'xiaozhi_dafeiyu'):
        raise ValueError('--parent-role requires XiaoZhi registration')
    if args.base_assets and args.target != 'xiaozhi_dafeiyu':
        raise ValueError('--base-assets requires XiaoZhi registration')
    if args.font_file and args.target == 'xiaozhi_dafeiyu':
        raise ValueError('XiaoZhi uses --base-assets, not --font-file')
    if args.font_file and cmd not in ('pack', 'register'):
        raise ValueError('--font-file requires pack or register')
    if args.include_original and cmd not in ('import', 'export'):
        raise ValueError('--include-original requires import or export')
    if args.target and cmd not in ('validate', 'register', 'preview', 'pack'):
        raise ValueError('Use --target with validate, preview, pack or register')
    if cmd not in ('preview', 'build', 'import', 'export', 'pack') and args.out:
        raise ValueError(f'{cmd} does not write --out')
    if cmd == 'register' and kind != 'ems1':
        raise ValueError('register requires a compiled EMS1 portrait')
    if args.ms < 0 or args.ms > 3600000 or (cmd != 'preview' and (args.ms or args.angle or args.clip)):
        raise ValueError('Use --ms (0..3600000), --angle and --clip for preview only')
    if (r['route'] == 'rig2' or args.target == 'tianyi_stage') and (args.clip or args.angle):
        raise ValueError('Stage previews sample the dance bank by --ms')
    if not math.isfinite(args.angle) or not 0 <= args.clip <= 65535:
        raise ValueError('Expected a finite angle and a clip index in 0..65535')
    if cmd == 'inspect':
        if any((args.profile, args.hands, args.companion, args.background, args.stage_dir, args.scope, args.recipe, args.anchors)):
            raise ValueError('inspect checks the input as supplied. Use validate to test overrides.')
        r['skipped'].append('native_load')
        return
    if args.scope and (cmd not in ('export', 'import') or r['route'] != 'rig2'):
        raise ValueError('--scope is only valid for RIG2 export or import')
    if args.out and args.out.resolve() in {p.resolve() for p in
            (path, args.recipe, args.hands, args.background, args.stage_dir, args.companion, args.font_file) if p}:
        raise ValueError('Output would overwrite the input')
    if cmd in ('preview', 'build', 'import', 'export', 'pack') and not args.out:
        raise ValueError(f'{cmd} requires --out')
    if args.out:
        dest = args.out.resolve()
        managed = [ROOT / 'projects' / name / 'assets' for name in SHOWCASES]
        managed.append(ROOT / 'projects/tianyi_stage/wardrobe')
        if dest.name == 'catalog.json' or any(dest.is_relative_to(d.resolve()) for d in managed):
            raise ValueError('Output would overwrite managed assets. Use a build directory.')
        if dest in {BANK / n for n in rig.BANKS} or dest == ROOT / 'projects/tianyi_stage/wardrobe/live_stage.bg':
            raise ValueError('Output would overwrite a built-in stage dependency')
        if path.is_dir() and dest.is_relative_to(path) and dest.exists():
            raise ValueError('Use a new output path to preserve the editable project')
        if kind == 'scene' and dest in {rig.local(path.parent, n) for n in r['dependencies']}:
            raise ValueError('Output would overwrite a scene dependency')
        if kind == 'hand_manifest' and dest == rig.local(path.parent, json.loads(path.read_bytes())['sheet']):
            raise ValueError('Output would overwrite the hand sheet')
    if cmd == 'import' and kind not in ('scene', 'image', 'quick_zip', 'manifest', 'motion_zip', 'stage_zip'):
        raise ValueError('Import requires editable sources or a handoff archive')
    if cmd == 'pack' and r['route'] != 'rig2':
        raise ValueError('pack requires RIG2 stage input')
    if r['route'] != 'rig2' and (args.profile or args.hands or args.background or args.stage_dir or args.companion):
        raise ValueError('Stage options require RIG2 input')
    if cmd == 'export' and r['route'] == 'rig2' and (args.background or args.stage_dir):
        resolved_scope = args.scope or (rig.configuration(path).get('scope', 'stage') if kind == 'stage_project' else 'model')
        if resolved_scope != 'stage':
            raise ValueError('--background and --stage-dir require --scope stage when exporting')
    if kind != 'image' and (args.recipe or args.anchors):
        raise ValueError('Only an image accepts external calibration')
    if r['route'] != 'quick_face' and args.include_original:
        raise ValueError('Portrait options require image input')
    if cmd == 'export' and kind not in ('image', 'quick_zip', 'quick_project', 'manifest', 'stage_project', 'scene', 'motion_project'):
        raise ValueError('Export requires editable sources')
    if kind in ('stage_zip', 'motion_zip'):
        if cmd != 'import' or any((args.profile, args.companion, args.hands, args.background, args.stage_dir, args.scope)):
            raise ValueError('Use import --out NEW_DIRECTORY without overrides')
        if args.out.exists():
            raise FileExistsError(f'Destination already exists: {args.out}')
        args.out.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=args.out.parent) as tmp:
            project = Path(tmp) / 'verified'
            rig.unpack(path, project)
            if kind == 'motion_zip':
                model = ems_model(project, 'motion_project', args, work, r)
                if model.read_bytes() != (project / 'runtime/avatar.ems1').read_bytes():
                    raise ValueError('Rebuild mismatch: avatar.ems1')
                r['runtime_sha256'] = rig.digest(model.read_bytes())
            else:
                files, _, manifest = rig.stage_inputs(project, 'stage_project', args)
                rig.probe(files, r)
                for name in ('stage_primary.rig2', 'stage_role.rig2', 'hands.bin'):
                    ref = project / 'runtime' / name
                    if (name in files) != ref.exists() or (name in files and files[name] != ref.read_bytes()):
                        raise ValueError(f'Rebuild mismatch: {name}')
                r['runtime_sha256'] = rig.digest(files['stage_primary.rig2'])
                r['scope'] = manifest['scope']
            r['checks'].append('rebuild_identical')
            r['next'] = 'Edit the source manifest in the imported directory and build again.'
            project.rename(args.out)
        r['outputs'].append(str(args.out))
        return
    if r['route'] == 'rig2':
        data = run_stage(path, kind, args, r)
    elif r['route'] == 'hands':
        if cmd not in ('build', 'validate') or args.target not in (None, 'tianyi_stage'):
            raise ValueError('Hands support build/validate for tianyi_stage')
        from hand_atlas import compile_hands
        data = compile_hands(path) if kind == 'hand_manifest' else path.read_bytes()
        files = {name: (BANK / name).read_bytes() for name in rig.BANKS}
        files.update({'hands.bin': data, 'tianyi_live.ems1':
                      (ROOT / 'projects/tianyi_stage/wardrobe/tianyi_live.ems1').read_bytes()})
        rig.probe(files, r)
    else:
        data = run_ems(path, kind, args, work, r)
    if cmd == 'import':
        if args.out.exists():
            raise FileExistsError(f'Destination already exists: {args.out}')
        args.out.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=args.out.parent) as tmp:
            project = Path(tmp) / 'editable'
            # This archive was freshly generated here, never extract a supplied ZIP directly.
            if kind in ('image', 'quick_zip', 'quick_project'):
                with zipfile.ZipFile(io.BytesIO(data)) as generated:
                    generated.extractall(project)
            else:
                rig.unpack(io.BytesIO(data), project)
            project.rename(args.out)
        r['outputs'].append(str(args.out))
    if cmd in ('preview', 'build', 'export'):
        atomic_write(args.out, data)
        r['outputs'].append(str(args.out))
        r['output_sha256'] = rig.digest(data)
    r['next'] = 'Review actual frames before device deployment.'


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise ValueError(message)


def main():
    p = Parser(description=__doc__, allow_abbrev=False)
    p.add_argument('command', choices=('inspect', 'validate', 'build', 'preview', 'export', 'import', 'register', 'pack'))
    p.add_argument('input', type=Path)
    for opt in ('out', 'recipe', 'hands', 'background', 'stage-dir', 'companion', 'font-file', 'base-assets'):
        p.add_argument('--' + opt, type=Path)
    p.add_argument('--route', choices=sorted(set(ROUTES.values())))
    p.add_argument('--profile', choices=['source', 'body1', 'body2'])
    p.add_argument('--scope', choices=['model', 'stage'])
    p.add_argument('--target', choices=['ems1', 'tianyi_stage', *SHOWCASES])
    p.add_argument('--anchors')
    p.add_argument('--ms', type=int, default=0)
    p.add_argument('--clip', type=int, default=0)
    p.add_argument('--angle', type=float, default=0)
    p.add_argument('--shot', choices=['full'], default='full')
    p.add_argument('--id')
    p.add_argument('--name')
    p.add_argument('--parent-role')
    for opt in ('json', 'force', 'include-original'):
        p.add_argument('--' + opt, action='store_true')
    mode = p.add_mutually_exclusive_group()
    mode.add_argument('--dry-run', action='store_true')
    mode.add_argument('--write', action='store_true')
    r = dict(schema='kinetic2d.result/1', ok=False, command=None, next='Check diagnostics and retry.', input_type=None, route=None,
             outputs=[], diagnostics=[], checks=[], skipped=['hardware', 'visual_review'], budget={})
    try:
        args = p.parse_args()
        r.update(command=args.command, target=args.target)
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(sys.stderr):
            execute(args, r, Path(tmp))
        r['ok'] = True
    except (zlib.error, ET.ParseError, OverflowError, OSError, ValueError, TypeError, RuntimeError, KeyError, IndexError, AttributeError,
            subprocess.SubprocessError, zipfile.BadZipFile, struct.error, ImportError, argparse.ArgumentTypeError) as exc:
        r['diagnostics'].append(str(exc) or type(exc).__name__)
        r['next'] = 'Check diagnostics and retry.'
    print(json.dumps(r, ensure_ascii=False, indent=None if '--json' in sys.argv else 2))
    return 0 if r['ok'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
