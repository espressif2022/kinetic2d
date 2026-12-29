"""RIG2 source inventory, native checks and reproducible stage handoff."""
import hashlib
import io
import json
from pathlib import Path
import zipfile

from projects.tianyi_stage.scripts import pack_assets as stage
from release_io import read_zip_member

ROOT = Path(__file__).resolve().parents[1]
BANKS = ('dance.bin', 'extra.bin', 'fingers.bin', 'idle_vrma.bin')
SCHEMA = 'kinetic2d.stage/1'
MOTION = 'kinetic2d.motion/1'


def digest(data):
    return hashlib.sha256(data).hexdigest()


def local(root, name):
    if not isinstance(name, str) or not name or '\\' in name or ':' in name:
        raise ValueError(f'Invalid project path: {name!r}')
    path = Path(name)
    if path.is_absolute() or '..' in path.parts or path.as_posix() != name:
        raise ValueError(f'Not a relative project file: {name!r}')
    result = (root / path).resolve()
    if not result.is_relative_to(root.resolve()):
        raise ValueError(f'Dependency outside project: {name}')
    return result


def inventory(path, doc):
    from registered_art import validate_manifest
    validate_manifest(doc)
    refs = set(doc.get('face_layers', {}).values()) | set(doc.get('expressions', {}).values())
    heads = set()
    for direction in doc['directions']:
        slots = {**doc.get('defaults', {}), **doc['views'][direction]['slots']}
        refs.update(slots.values())
        heads.add(slots['head'])
    if 'wing_pair' in doc:
        refs.add(doc['wing_pair']['part'])
    names = set()
    for ref in refs - {None}:
        if ref not in doc['parts']:
            raise ValueError(f'Unknown part {ref!r}')
        part = doc['parts'][ref]
        names.add(part['sheet'])
        if ref in heads:
            names.update(part[k] for k in ('rest_sheet', 'smile_sheet') if k in part)
    missing = [n for n in sorted(names) if not local(path.parent, n).is_file()]
    if missing:
        raise ValueError(f'{path}: missing sheets: {", ".join(missing)}')
    return dict(sheets=sorted(names), directions=doc['directions'],
                referenced_views=len(set(doc['directions'])), slots=len(doc['directions']),
                head_density=doc.get('head_density', 1), body_density=doc.get('body_density', 1))


def model(path, density, sources, prefix, output, used=None):
    from registered_art import compile_sheet
    doc = json.loads(path.read_bytes())
    declared = inventory(path, doc)
    sheet_paths = {local(path.parent, n) for n in declared['sheets']}
    if used is not None:
        used.add(path.resolve())
        used.update(sheet_paths)
    if output and output.resolve() in ({path.resolve()} | sheet_paths):
        raise ValueError('Output would overwrite a RIG2 input or sheet')
    dependencies = set()
    data = compile_sheet(path, body_density_override=density, dependencies=dependencies)
    sources[prefix + path.name] = path.read_bytes()
    for name in declared['sheets']:
        dep = local(path.parent, name)
        sources[prefix + name] = dep.read_bytes()
    if dependencies != sheet_paths:
        raise ValueError('The compiler and source inventory disagree about texture dependencies')
    return data


def configuration(directory):
    doc = json.loads((directory / 'project.json').read_bytes())
    if doc.get('schema') not in (SCHEMA, MOTION):
        raise ValueError('Unsupported project.json schema')
    allowed = {'schema', 'entry', 'compiler_sha256', 'scope', 'hardware', 'visual_review', 'sha256'}
    if doc['schema'] == SCHEMA:
        allowed.update(('profile', 'companion', 'hands', 'dependencies'))
        if doc.get('profile', 'source') not in ('source', 'body1', 'body2'):
            raise ValueError('project.json: invalid profile')
        if doc.get('scope', 'stage') not in ('model', 'stage'):
            raise ValueError('project.json: invalid scope')
    if doc.keys() - allowed:
        raise ValueError(f'project.json: unknown fields {sorted(doc.keys() - allowed)}')
    for key, prefix in [('entry', 'source'), ('companion', 'companion'), ('hands', 'hands')]:
        if key == 'entry' or key in doc:
            entry = local(directory, doc[key])
            if entry.parent != (directory / prefix).resolve():
                raise ValueError(f'project.json: expected {key} in {prefix}/')
    return doc


def stage_inputs(path, kind, args):
    """Build stage runtime inputs and editable archive sources.

    Model-scoped exports package only the user's own model, companion and hand
    sources. Stage-scoped projects are closed collections and never fall back
    to checkout stage assets.
    """
    directory = path if kind == 'stage_project' else None
    cfg = configuration(directory) if directory else {}
    project_scope = cfg.get('scope', 'stage') if directory else 'model'
    export_scope = getattr(args, 'scope', None) or project_scope
    sources = {}
    used = set()
    if directory:
        used.add((directory / 'project.json').resolve())
        path = local(directory, cfg['entry'])
    used.add(path.resolve())
    closed_stage = bool(directory and project_scope == 'stage')
    stage_dir = getattr(args, 'stage_dir', None)
    if closed_stage:
        banks = stage_dir.resolve() if stage_dir else local(directory, 'stage')
        bg = args.background.resolve() if args.background else local(directory, 'stage/live_stage.bg')
    else:
        banks = stage_dir.resolve() if stage_dir else (ROOT / 'projects/tianyi_vmd/main').resolve()
        bg = args.background.resolve() if args.background else (ROOT / 'projects/tianyi_stage/wardrobe/live_stage.bg').resolve()
    if not banks.is_dir():
        raise FileNotFoundError(f'Stage motion directory not found: {banks}')
    bank_paths = {name: local(banks, name) for name in BANKS}
    used.update(bank_paths.values())
    used.add(bg)
    if args.out and args.out.resolve() in used:
        raise ValueError(f'Output would overwrite an input dependency: {args.out}')
    profile = args.profile or cfg.get('profile', 'source')
    density = {'source': None, 'body1': 1, 'body2': 2}[profile]
    if kind == 'rig2':
        if density:
            raise ValueError('Density changes require the editable RIG2 manifest')
        primary = path.read_bytes()
        stage.rig_info(primary, path)
    else:
        primary = model(path, density, sources, 'source/', args.out, used)
    files = {'stage_primary.rig2': primary}
    manifest = dict(schema=SCHEMA, entry='source/' + path.name, profile=profile, scope=export_scope)
    for field in ('companion', 'hands'):
        ref = getattr(args, field, None)
        if ref is None and field in cfg:
            ref = local(directory, cfg[field])
        if not ref:
            continue
        used.add(ref.resolve())
        folder = field + '/'
        manifest[field] = folder + ref.name
        if field == 'companion':
            files['stage_role.rig2'] = model(ref, None, sources, folder, args.out, used)
        else:
            from hand_atlas import compile_hands
            atlas = json.loads(ref.read_bytes())
            sheet = atlas['sheet']
            sheet_path = local(ref.parent, sheet)
            used.add(sheet_path)
            if args.out and args.out.resolve() in used:
                raise ValueError(f'Output would overwrite an input dependency: {args.out}')
            sources[folder + ref.name] = ref.read_bytes()
            sources[folder + sheet] = sheet_path.read_bytes()
            files['hands.bin'] = compile_hands(ref)
    if args.out and args.out.resolve() in used:
        raise ValueError(f'Output would overwrite an input dependency: {args.out}')
    for name, bank_path in bank_paths.items():
        files[name] = bank_path.read_bytes()
    files['live_stage.bg'] = stage.read_background(bg)
    if export_scope == 'stage':
        for name in (*BANKS, 'live_stage.bg'):
            sources['stage/' + name] = files[name]
    return files, sources, manifest


def record_budget(files, result, caches):
    result['budget']['roles'] = {
        name: stage.rig_info(data, name) for name, data in files.items() if name.endswith('.rig2')}
    for name, role in result['budget']['roles'].items():
        role['face_cache_bytes'] = caches[name]
    result['checks'].append('native_stage_load')
    if len(caches) > 1:
        result['checks'].append('native_role_switch')


def probe(files, result, preview=False, ms=0):
    caches, frame = stage.validate_stage(files, preview=preview, ms=ms)
    record_budget(files, result, caches)
    return frame


def archive(files, sources, manifest, png, report):
    entries = dict(sources)
    for key in ('stage_primary.rig2', 'stage_role.rig2', 'hands.bin'):
        if key in files:
            entries['runtime/' + key] = files[key]
    entries['review/full.png'] = png
    entries['review/budget.json'] = json.dumps(report['budget'], indent=2).encode()
    import cv2
    import numpy
    manifest.update(compiler_sha256=digest((ROOT / 'tools/rig2/registered_art.py').read_bytes()),
                    dependencies={'opencv': cv2.__version__, 'numpy': numpy.__version__})
    manifest.setdefault('scope', 'model')
    return package(entries, manifest)


def check_inventory(names, size):
    if len(names) > 512 or len(names) != len(set(names)) or 'project.json' not in names:
        raise ValueError('Invalid project ZIP inventory')
    if size > 128 << 20:
        raise ValueError('Uncompressed project ZIP exceeds 128 MiB')
    for name in names:
        if any(part.startswith('.') for part in Path(name).parts):
            raise ValueError(f'Hidden project entry: {name}')
        if name not in ('project.json', 'THIRD_PARTY_NOTICES.md') and not name.startswith(
                ('source/', 'companion/', 'hands/', 'stage/', 'runtime/', 'review/')):
            raise ValueError(f'Unexpected project file: {name}')


def package(entries, manifest):
    entries['THIRD_PARTY_NOTICES.md'] = (ROOT / 'THIRD_PARTY_NOTICES.md').read_bytes()
    manifest.update(hardware='unverified', visual_review='pending',
                    sha256={name: digest(data) for name, data in entries.items()})
    entries['project.json'] = json.dumps(manifest, ensure_ascii=False, indent=2).encode()
    check_inventory(entries, sum(map(len, entries.values())))
    if len(entries['project.json']) > 1 << 20:
        raise ValueError('Oversized project.json')
    stream = io.BytesIO()
    with zipfile.ZipFile(stream, 'w', zipfile.ZIP_DEFLATED) as z:
        for name, data in sorted(entries.items()):
            z.writestr(name, data)
    return stream.getvalue()


def unpack(path, directory):
    """Only write regular files to an isolated, empty staging directory."""
    with zipfile.ZipFile(path) as z:
        names = z.namelist()
        check_inventory(names, sum(i.file_size for i in z.infolist()))
        remaining = 128 << 20
        for name in names:
            dest = local(directory, name)
            dest.parent.mkdir(parents=True, exist_ok=True)
            limit = min(remaining, 1 << 20) if name == 'project.json' else remaining
            data = read_zip_member(z, name, limit)
            remaining -= len(data)
            dest.write_bytes(data)
    cfg = configuration(directory)
    hashes = cfg['sha256']
    if not isinstance(hashes, dict) or set(hashes) != set(names) - {'project.json'}:
        raise ValueError('Project inventory mismatch')
    if cfg.get('scope', 'stage') == 'model' and any(n.startswith('stage/') for n in names):
        raise ValueError('Model-scoped project must not contain stage/ assets')
    for name, expected in hashes.items():
        if digest(local(directory, name).read_bytes()) != expected:
            raise ValueError(f'Project digest mismatch: {name}')
