"""Render one idle cycle and two speaking cycles through the native player."""
import argparse
import math
from pathlib import Path
import subprocess
import tempfile
import tempfile

root = Path(__file__).resolve().parent
parser = argparse.ArgumentParser()
parser.add_argument('--player', type=Path, default=root.parents[1] / 'tools/quick_face/build/rig_frame')
args = parser.parse_args()
player = args.player.resolve()
out = root / 'build'
# Each entry specifies the peak time, half-duration, and normalized talk level.
peaks = [
    (.17,.13,.65), (.44,.16,.94), (.72,.15,.56), (.94,.11,.34),
    (1.42,.15,.77), (1.68,.17,.45), (2.02,.19,.98), (2.32,.14,.59),
    (2.9,.11,.44), (3.12,.14,.85), (3.35,.12,.48), (3.6,.13,.78),
    (4.06,.18,.92), (4.38,.15,.53)
]
commands = []
for i in range(252):
    t = (i - 108) / 30
    level = sum(v * (.5 + .5 * math.cos(math.pi * (t - c) / w))
                for c, w, v in peaks if abs(t - c) < w)
    dt = round((i + 1) * 1000 / 30) - round(i * 1000 / 30)
    commands.append(f'240 240 0 {level} {dt} {int(i >= 108)}\n')
with tempfile.TemporaryFile() as frames:
    subprocess.run([player, out / 'front.ems1', '0', '0', '0', 'live'],
                   input=''.join(commands).encode(), stdout=frames, check=True)
    if frames.tell() != len(commands) * 480 * 480 * 2:
        raise SystemExit('Unexpected frame count')
    frames.seek(0)
    subprocess.run(['ffmpeg', '-y', '-loglevel', 'error', '-f', 'rawvideo',
                    '-pix_fmt', 'rgb565le', '-video_size', '480x480', '-r', '30',
                    '-i', '-', '-vf', 'format=yuv420p', '-c:v', 'libx264',
                    '-crf', '15', '-threads', '2', '-movflags', '+faststart',
                    out / 'live.mp4'], stdin=frames, check=True)
