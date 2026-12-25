"""Build the concert assets and play the original 12-second choreography in the stage renderer."""
import argparse
from math import cos, pi, radians, sin, tau
from pathlib import Path
import struct
import subprocess
import sys
import zlib

ART = Path(__file__).resolve().parent
ROOT = ART.parents[2]
sys.path.insert(0, str(ROOT / "tools/rig2"))
from hand_atlas import compile_hands
from registered_art import compile_sheet

FPS = 30
DURATION = 12


def sample(t, keys):
    """Ease to each target, including the end of the loop."""
    for (a, *start), (b, *end) in zip(keys, keys[1:]):
        if t <= b:
            x = max(0, (t - a) / (b - a))
            x = x * x * (3 - 2 * x)
            return [u + (v - u) * x for u, v in zip(start, end)]
    return keys[-1][1:]


def rotation(roll=0, yaw=0, pitch=0):
    a, b, c = (radians(x) / 2 for x in (roll, yaw, pitch))
    return (
        cos(a)*cos(b)*sin(c) - sin(a)*sin(b)*cos(c),
        cos(a)*sin(b)*cos(c) + sin(a)*cos(b)*sin(c),
        sin(a)*cos(b)*cos(c) - cos(a)*sin(b)*sin(c),
        cos(a)*cos(b)*cos(c) + sin(a)*sin(b)*sin(c),
    )


def segment(angle, depth, side):
    # The player fits these directions to each character's bone lengths.
    a, b = radians(angle), radians(depth)
    return side * 3*cos(a)*cos(b), 3*sin(a)*cos(b), -3*sin(b)


def key(pos=(0, 0, 0), q=(0, 0, 0, 1)):
    return struct.pack("<7h", *(round(512*f) for f in pos), *(round(32767*f) for f in q))


# Seconds, two arms (upper angle, forearm angle, upper and lower depth, wrist roll),
# chest lean, head tilt, heading and root sway. Arm angles start at horizontal.
ARMS = [
    (   0,  -80,  -64,    8,   10,   -4,  -62,  -72,    9,   22,    3,   -3,    3,   10, -.26),
    (   1,  -75,  -54,    9,   19,    2,  -56, -208,    9,   43,   -9,   -6,    6,   12, -.32),
    (   2,  -50,  -27,   10,   14,   14,  -49, -220,   13,   36,   18,   -4,    2,    7, -.15),
    (   3,  -26,  -11,    7,   11,   21,  -47, -168,   19,   49,    4,    2,    6,    2,  .11),
    ( 3.5,    4,   19,   13,   12,    2,  -20,  -60,   25,   52,    5,   -1,    9,   -1,  .08),
    (   4,   19,   25,    3,    5,  -31,   15,   19,    5,    5,  -30,    0,   14,   -3,  .08),
    (   5,   21,   18,    3,    5,  -33,   17,   19,    5,    5,  -30,    2,   15,   -5,  .04),
    (   6,   17,   10,    6,    5,   -2,   26,   32,    4,    7,   -4,   -2,    8,   -1, -.12),
    (   7,  -24,   -8,   13,   20,    2,   16,   35,    2,    5,    4,   -4,    4,    7, -.28),
    (   8,  -69,  -49,   17,   18,    3,  -34,   72,   19,   23,   14,   -6,    7,   13, -.26),
    (   9,  -74,  -58,    7,   15,    3,  -43,   95,   12,   13,    6,   -4,    9,   11, -.24),
    (  10,  -76,  -60,    8,    9,    0,  -55,   34,   16,   36,    2,    0,    6,    4, -.03),
    (  11,  -80,  -67,    6,   11,    1,  -67,  -31,    5,    9,    0,    2,    1,   -3,  .14),
    (  12,  -80,  -64,    8,   10,   -4,  -62,  -72,    9,   22,    3,   -3,    3,   10, -.26),
]

# Seconds, weight shift, knee dip, pelvis yaw, outward step and heel lift.
FOOTWORK = [
    (0,-.6,.1, 7,0,0), (.75,-.84,.18, 10,0,0), (1.6,-.56,.05,4,0,0),
    (2.7,.02,.36,-8,0,0), (3.5,-.28,.16,-2,0,0), (4.4,-.14,.01,3,0,0),
    (5.7,.2,.08,-3,0,0), (6.3,.61,.24,-8,0,0), (6.75,.84,.05,-13,.1,.14),
    (7.28,.92,.03,-17,1,2.4), (7.68,.64,.21,-8,.22,.26), (7.95,.35,.29,1,0,0),
    (8.6,-.63,.06,12,0,0), (9.42,-.75,.19,7,0,0),
    (10.55,.06,.44,-8,0,0), (11.34,-.34,.06,-3,0,0), (12,-.6,.1,7,0,0),
]


def joints(t):
    *arms, lean, tilt, turn, sway = sample(t, ARMS)
    weight, dip, pelvis, step, lift = sample(t, FOOTWORK)
    u = sin(t*pi)
    frame = key((.82*weight + .18*sway, 7.95 - dip + .06*u, .18*u))
    frame += key(q=rotation(lean + .7*u, turn*.7, 1.4*sin(t*tau)))
    frame += key() + key(q=rotation(tilt - lean + 1.1*u, turn*.45, 2.6*sin(t*tau)))
    frame += key(q=rotation(-weight*4, pelvis))
    for side, (upper, lower, z, forearm_z, wrist) in ((-1, arms[:5]), (1, arms[5:])):
        upper += 1.6*sin(t*pi + side*.35)
        lower += 2*sin(t*pi + side*.5)
        if side == 1 and 8 < t < 10:
            wave = t*tau*1.75
            envelope = sin((t-8)*pi/2)**2
            wrist += 44*sin(wave)*envelope
            lower += 6*sin(wave-.5)*envelope
        frame += key()*3 + key(segment(upper, z, side))
        frame += key() + key(segment(lower, forearm_z, side), rotation(side*(90 + lower + wrist)))
    frame += key((-1.65 - 1.62*step, 1.34 + lift, .45 + 1.75*step)) + key((1.23, 1.34, -.45))
    return frame


def cue(t):
    """Silent SNG1 expression track. Closure and lip aperture are independent."""
    level, = sample(t, [
        (0,0), (.5,0), (.86,.6), (1.7,.44), (2.4,.84), (2.7,0), (3,0), (3.7,.78),
        (4,.96), (5.6,.86), (6,.6), (6.15,0), (6.42,.68), (7,.86), (7.5,0),
        (8,.35), (8.56,.1), (9,.65), (9.78,0), (12,0),
    ])
    closed, = sample(t, [
        (0,0), (1.22,0), (1.51,1), (2.12,1), (2.35,0), (5.9,0),
        (6.01,1), (6.2,0), (10.43,0), (10.59,1), (10.8,0),
    ])
    level *= 1 - (.14 if 3.6 < t < 5.9 else .68)*(.5 + .5*cos(2.5*t*tau))
    return bytes([round(255*level), round(90*level*(1 + sin(t*tau*2))), 100, round(255*closed), 0])


def controls(t, full):
    zoom, focus = sample(t, [
        (0,1,240), (1,1,240), (2,1.56,143), (3.13,1.4,161), (4,1.53,143), (5.7,1.53,144),
        (6.92,1,240), (7.7,1,240), (8.4,1.74,141), (9.7,1.72,139), (11.14,1,240),
    ])
    grip, = sample(t, [
        (0,.2), (1.1,.09), (2,.15), (3.5,.06), (4.1,0), (7,0), (8.4,.05), (9.7,0), (12,.2),
    ])
    if full:
        zoom, focus = 1, 240
    return zoom, focus, 0, grip, grip


def build(out):
    out.mkdir(parents=True, exist_ok=True)
    (out / "concert.rig2").write_bytes(compile_sheet(ART / "concert.json"))
    (out / "palms.bin").write_bytes(compile_hands(ART / "palms.json"))
    rgb = subprocess.check_output([
        "ffmpeg", "-loglevel", "error", "-i", ART / "garden.png", "-vf", "scale=480:480:flags=lanczos",
        "-pix_fmt", "rgb565le", "-f", "rawvideo", "-",
    ])
    if len(rgb) != 480*480*2:
        raise ValueError("Expected one 480x480 RGB565 frame")
    (out / "garden.bg").write_bytes(b"ZBG1" + struct.pack("<I", len(rgb)) + zlib.compress(rgb, 9))

    # Native motion bank. ROOT, CHEST, NECK, HEAD, PELVIS, two six-joint arms and foot targets.
    parents = [-1, 0, 1, 2, 0, 1, 5, 6, 7, 8, 9, 1, 11, 12, 13, 14, 15, -1, -1]
    motion = bytearray(b"".join(struct.pack("<i3f", p, 0, 0, 0) for p in parents))
    lips = bytearray(b"SNG1")
    for i in range(20*FPS + 1):
        t = (i / FPS) % DURATION
        motion += joints(t)
        lips += cue(t)
    (out / "motion.bin").write_bytes(motion)
    (out / "voice.bin").write_bytes(lips)


def capture(out, player, full):
    target = out / ("full.mp4" if full else "concert.mp4")
    rows = "".join(" ".join(map(str, (i, *controls(i/FPS, full)))) + "\n"
                   for i in range(FPS*DURATION))
    command = [player, out / "concert.rig2", out]
    with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as render:
        with subprocess.Popen([
            "ffmpeg", "-loglevel", "error", "-y", "-f", "rawvideo", "-pix_fmt", "rgb565le",
            "-s", "480x480", "-r", str(FPS), "-i", "-", "-an", "-c:v", "libx264", "-crf", "13",
            "-pix_fmt", "yuv420p", "-movflags", "+faststart", target,
        ], stdin=render.stdout) as encode:
            render.stdout.close()
            render.stdin.write(rows.encode("ascii"))
            render.stdin.close()
            if encode.wait() or render.wait():
                raise RuntimeError("Concert capture failed")
    print(target)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--player", type=Path, help="stage_concert executable for video preview")
    args = parser.parse_args()
    build(args.output)
    if args.player:
        for full_shot in (False, True):
            capture(args.output, args.player.resolve(), full_shot)
