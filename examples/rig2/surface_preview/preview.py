"""Host visual experiment on the original registered artwork and player pose."""
import argparse
import json
from pathlib import Path
import subprocess

import cv2
import numpy as np

from .face import Face
from .locks import Locks
from .outfit import Outfit
from .surface import Canvas, project

FPS = 30


def decode(frame):
    return cv2.cvtColor(frame.view('u1').reshape(480, 480, 2), cv2.COLOR_BGR5652BGR)


class Take:
    def __init__(self, folder, name):
        self.poses = [json.loads(line) for line in (folder / f'{name}.jsonl').read_text().splitlines()]
        def frames(suffix, dtype):
            path = folder / f'{name}.{suffix}'
            return np.memmap(path, dtype, 'r', shape=(len(self.poses), 480, 480))
        self.reference = frames('raw', '<u2')
        self.plate = frames('limbs.raw', '<u2')
        self.depth = frames('limbs.depth.raw', '<i2')


class Preview:
    def __init__(self, folder, library, ss=3):
        self.canvas = Canvas(library, ss)
        self.face = Face(folder)
        self.outfit = Outfit(folder)
        self.locks = Locks(folder)

    @staticmethod
    def head(pose):
        # Use the origin of the continuous shoulder frame. A discrete collar
        # choice must not change the pivot of all three head surfaces.
        body = pose['torso']
        pivot = project(np.array([[[-1.8*np.sin(body['chestYaw']), -81]]]),
                        body['waist'], body['scale'], body['tilt'])[0, 0]
        return dict(pose['head'], pivot=pivot)

    def render(self, take, i, offsets):
        pose = take.poses[i]
        head = self.head(pose)
        self.canvas.start(decode(take.plate[i]), take.depth[i].astype('f')/16)
        self.outfit.draw(self.canvas, pose, head)
        self.locks.draw(self.canvas, head, pose['torso'], offsets)
        points = self.face.draw(self.canvas, head, pose['mimic'])
        return self.canvas.finish(), points

    def frames(self, take):
        self.locks.sim.reset()
        for i, pose in enumerate(take.poses):
            head = self.head(pose)
            offsets = self.locks.step(head)
            frame, points = self.render(take, i, offsets)
            yield np.hstack((decode(take.reference[i]), frame)), offsets, points


def render_take(player, take, name, out, ffmpeg):
    filename = out / f'{name}.mp4'
    command = [ffmpeg, '-loglevel', 'error', '-y', '-f', 'rawvideo', '-pix_fmt', 'bgr24',
               '-s', '960x480', '-r', str(FPS), '-i', '-', '-an', '-c:v', 'libx264',
               '-preset', 'medium', '-crf', '12', '-g', '15', '-pix_fmt', 'yuv420p',
               '-movflags', '+faststart', str(filename)]
    differences, tips, markers = [], [], []
    prev = None
    with subprocess.Popen(command, stdin=subprocess.PIPE) as encoder:
        for i, (pair, offsets, _) in enumerate(player.frames(take)):
            # Fixed upper-body ROIs. Measure the two sides before video coding.
            areas = pair.reshape(480, 2, 480, 3)[35:255, :, 100:380].astype('f')
            if prev is not None:
                differences.append(np.abs(areas-prev).mean((0, 2, 3)))
            prev = areas
            tips.append(offsets[:5, -1, 0])
            if name == 'dance' and i in (48, 49):
                markers.append(np.hstack(areas.transpose(1, 0, 2, 3)).astype('u1'))
            encoder.stdin.write(pair.tobytes())
        encoder.stdin.close()
        if encoder.wait():
            raise RuntimeError(f'Encoding {filename} failed')
    if markers:
        still = cv2.resize(np.vstack(markers), None, fx=2, fy=2, interpolation=cv2.INTER_CUBIC)
        if not cv2.imwrite(str(out / 'boundary.png'), still):
            raise OSError('Could not save comparison still')
    differences = np.asarray(differences)
    results = {
        'frames': len(take.poses),
        'max_adjacent_mae': differences.max(0).tolist(),
        'p95_adjacent_mae': np.percentile(differences, 95, axis=0).tolist(),
        'peak_rear_guide_dx_px': float(np.max(np.abs(tips))),
    }
    if name == 'dance':
        results['frame_48_to_49_mae'] = differences[48].tolist()
    return results


def main():
    import shutil
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--capture', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--art', type=Path, default=Path('examples/rig2/ningxiaoyou'))
    parser.add_argument('--ffmpeg', default='ffmpeg')
    args = parser.parse_args()
    here = Path(__file__).resolve().parent
    args.out.mkdir(exist_ok=True, parents=True)
    cv2.setNumThreads(1)
    player = Preview(args.art, args.capture / '.build' / 'libsurface.so')
    report = {}
    for name in ('turn', 'idle', 'dance'):
        take = Take(args.capture, name)
        report[name] = render_take(player, take, name, args.out, args.ffmpeg)
        print(name, report[name], flush=True)
    (args.out / 'report.json').write_text(json.dumps(report, indent=2)+'\n')
    shutil.copyfile(here / 'index.html', args.out / 'index.html')


if __name__ == '__main__':
    main()
