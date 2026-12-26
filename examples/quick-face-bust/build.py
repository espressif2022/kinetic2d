"""Compile the Lihe portrait in an isolated workspace using Kinetic2D."""
import argparse
import json
from pathlib import Path
import sys
import zipfile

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

sys.path[:0] = [str(quick), str(tools)]
import quick_face as q

target = out / 'front.ems1'
archive = out / 'project.zip'
result = q.compile_portrait_cli(args.image, target, preset=cfg, archive=archive, run_gate=True)
(out / 'gate.json').write_text(json.dumps(result['gate'], indent=2), encoding='utf-8')
with zipfile.ZipFile(archive) as z:
    (out / 'meta.json').write_bytes(z.read('meta.json'))
print(target, result['bytes'], result['sha256'])
if q.FRAME_BIN.is_file():
    for label, clip, ms, level in [('idle', 'idle', 0, 0), ('blink', 'idle', 2770, 0),
                                   ('talk', 'speak', 120, 1)]:
        (out / f'{label}.png').write_bytes(
            q.render_ems1_frame(target, clip=clip, ms=ms, talk=level))
