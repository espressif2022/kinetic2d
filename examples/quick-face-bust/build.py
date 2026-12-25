"""Compile the Lihe portrait in an isolated workspace using Kinetic2D."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
parser = argparse.ArgumentParser()
parser.add_argument('--image', type=Path, default=HERE / 'lihe.png')
parser.add_argument('--calibration', type=Path, default=HERE / 'calibration.json')
parser.add_argument('--output-dir', type=Path, default=HERE / 'build')
args = parser.parse_args()
tools = HERE.parents[1] / 'tools'
quick = tools / 'quick_face'
out = args.output_dir.resolve()
out.mkdir(parents=True, exist_ok=True)
cfg = json.loads(args.calibration.read_text(encoding='utf-8'))
sys.dont_write_bytecode = True

with tempfile.TemporaryDirectory() as tmp:
    work = Path(tmp)
    # Patch a private copy only. The checkout and its Quick Face library stay intact.
    subprocess.run(['patch', '--batch', '--fuzz=0', '-o', work / 'portrait_art.py',
                    quick / 'portrait_art.py', HERE / 'eyelid.patch'], check=True)
    sys.path[:0] = [str(work), str(quick), str(tools)]
    import quick_face as q
    from avatar_ems1_gate import run_ems1_gate

    q.PROJECTS = work / 'projects'
    q.PROJECTS.mkdir()
    meta = q.build_face(q.open_rgba_image(args.image), {
        'name': cfg['name'], 'anchors': cfg['anchors'], 'boxes': cfg['boxes'],
        'method': '手动三点定位',
    })
    scene_file = q.path_for(meta['id']) / 'avatar.scene.json'
    scene = json.loads(scene_file.read_text())
    bindings = scene['node_bindings']
    next(b for b in bindings if b['channel'] == 'breath')['scale'] = cfg['breath']
    if not scene['portrait_mouth'].get('torso'):
        bindings.append(dict(node='stage', attr='rot', channel='body_lean', scale=1, bias=0))
    for action in scene['actions']:
        if action['id'] not in cfg['lean']:
            continue
        t = action['duration_ms']
        amount = cfg['lean'][action['id']]
        for track in action['tracks']:
            gain = cfg.get(track['channel'] + '_gain')
            if gain is not None:
                for key in track['keys']:
                    key[1] *= gain
        action['tracks'].append(dict(channel='body_lean', interpolation='smooth', keys=[
            [0, 0], [round(t * .26), amount], [round(t * .72), -amount], [t, 0]]))
    scene_file.write_text(json.dumps(scene, ensure_ascii=False), encoding='utf-8')
    blob, _ = q.compile_scene_ems1(scene_file, all_views=True)
    target = out / 'front.ems1'
    target.write_bytes(blob)
    report = run_ems1_gate(target, mode='portrait')
    (out / 'gate.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
    if not report['ok']:
        raise SystemExit('Portrait gate failed. See build/gate.json.')
    print(target, len(blob), hashlib.sha256(blob).hexdigest())
    meta['ems1Bytes'] = len(blob)
    (out / 'meta.json').write_text(json.dumps(meta, ensure_ascii=False, indent=2), encoding='utf-8')
    if q.FRAME_BIN.is_file():
        for label, clip, ms, level in [('idle', 'idle', 0, 0), ('blink', 'idle', 2770, 0),
                                       ('talk', 'speak', 120, 1)]:
            (out / f'{label}.png').write_bytes(
                q.render_ems1_frame(target, clip=clip, ms=ms, talk=level))
