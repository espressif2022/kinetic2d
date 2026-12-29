#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generate original procedural stage dance banks, finger curls, VRMA idle clips,
phrase tables and transition bridges for the 2.5D RIG2 Bluetooth stage.

All motion data produced by this script is synthesized procedurally from
analytic keyframe curves and contains no third-party MMD, VMD or VRMA assets.
"""
from __future__ import annotations

import argparse
from math import cos, pi, radians, sin, tau
from pathlib import Path
import re
import struct

import numpy as np

ROOT = Path(__file__).resolve().parents[2]
VMD_MAIN = ROOT / "projects/tianyi_vmd/main"

FPS = 30
FRAMES = 601  # 20.0 s at 30 Hz (40 beats at 120 BPM) + closing sample
BONES = 19
BRIDGE_SAMPLES = 24

# Canonical symmetric 19-bone humanoid hierarchy (Y-up, -Z front):
# 0:ROOT, 1:CHEST, 2:NECK, 3:HEAD, 4:PELVIS,
# 5..10:RIGHT arm chain, 11..16:LEFT arm chain, 17:FOOT_R, 18:FOOT_L.
PARENTS = (-1, 0, 1, 2, 0, 1, 5, 6, 7, 8, 9, 1, 11, 12, 13, 14, 15, -1, -1)
BIND_OFFSETS = (
    (0.0, 8.0, 0.0),      # 0 ROOT
    (0.0, 5.5, 0.0),      # 1 CHEST
    (0.0, 3.0, 0.0),      # 2 NECK
    (0.0, 0.75, 0.0),     # 3 HEAD
    (0.0, 5.5, 0.0),      # 4 PELVIS
    (0.0, 2.8, 0.0),      # 5 RIGHT shoulder
    (-0.85, -0.25, 0.0),  # 6 RIGHT upper arm anchor
    (0.0, 0.0, 0.0),      # 7 RIGHT upper twist
    (-0.80, -2.88, 0.0),  # 8 RIGHT elbow rest offset
    (0.0, 0.0, 0.0),      # 9 RIGHT forearm twist
    (-0.52, -2.95, 0.0),  # 10 RIGHT wrist rest offset
    (0.0, 2.8, 0.0),      # 11 LEFT shoulder
    (0.85, -0.25, 0.0),   # 12 LEFT upper arm anchor
    (0.0, 0.0, 0.0),      # 13 LEFT upper twist
    (0.80, -2.88, 0.0),   # 14 LEFT elbow rest offset
    (0.0, 0.0, 0.0),      # 15 LEFT forearm twist
    (0.52, -2.95, 0.0),   # 16 LEFT wrist rest offset
    (-0.95, 1.34, 0.0),   # 17 FOOT_R rest target
    (0.95, 1.34, 0.0),    # 18 FOOT_L rest target
)

HAND_POSES = {
    "open":  (0.05, 0.04, 0.04, 0.06, 0.08),
    "soft":  (0.22, 0.18, 0.24, 0.30, 0.34),
    "point": (0.65, 0.04, 0.84, 0.88, 0.90),
    "v":     (0.72, 0.04, 0.04, 0.88, 0.90),
    "fist":  (0.80, 0.92, 0.94, 0.94, 0.92),
}


def smoothstep(x: float) -> float:
    x = max(0.0, min(1.0, x))
    return x * x * (3.0 - 2.0 * x)


def sample_curve(t: float, keys: list[tuple[float, ...]]) -> list[float]:
    for a, b in zip(keys, keys[1:]):
        if t <= b[0]:
            u = smoothstep((t - a[0]) / max(1e-6, b[0] - a[0]))
            return [x + (y - x) * u for x, y in zip(a[1:], b[1:])]
    return list(keys[-1][1:])


def rotation(roll: float = 0.0, yaw: float = 0.0, pitch: float = 0.0) -> tuple[float, float, float, float]:
    """Build unit quaternion (x, y, z, w) from degrees (Z roll, Y yaw, X pitch)."""
    a, b, c = (radians(v) * 0.5 for v in (roll, yaw, pitch))
    ca, sa = cos(a), sin(a)
    cb, sb = cos(b), sin(b)
    cc, sc = cos(c), sin(c)
    return (
        ca * cb * sc - sa * sb * cc,
        ca * sb * cc + sa * cb * sc,
        sa * cb * cc - ca * sb * sc,
        ca * cb * cc + sa * sb * sc,
    )


def arm_segment(angle_deg: float, depth_deg: float, side: int) -> tuple[float, float, float]:
    """3-unit local direction for an upper arm or forearm segment."""
    a, b = radians(angle_deg), radians(depth_deg)
    return (side * 3.0 * cos(a) * cos(b), 3.0 * sin(a) * cos(b), -3.0 * sin(b))


def pack_bind_header() -> bytes:
    return b"".join(
        struct.pack("<i3f", parent, *offset)
        for parent, offset in zip(PARENTS, BIND_OFFSETS, strict=True)
    )


def pack_frame(
    *,
    root_delta: tuple[float, float, float],
    chest_rot: tuple[float, float, float],
    head_rot: tuple[float, float, float],
    pelvis_rot: tuple[float, float, float],
    right_arm: tuple[float, float, float, float, float],
    left_arm: tuple[float, float, float, float, float],
    foot_r: tuple[float, float, float],
    foot_l: tuple[float, float, float],
) -> np.ndarray:
    """Return one (19, 7) int16 keyframe array matching demo.c's Key struct."""
    frame = np.zeros((BONES, 7), dtype=np.float64)
    frame[:, 6] = 1.0

    frame[0, :3] = root_delta
    frame[1, 3:] = rotation(*chest_rot)
    frame[3, 3:] = rotation(*head_rot)
    frame[4, 3:] = rotation(*pelvis_rot)

    for base, side, params in ((5, -1, right_arm), (11, 1, left_arm)):
        upper_deg, lower_deg, upper_z, lower_z, wrist_deg = params
        upper_vec = arm_segment(upper_deg, upper_z, side)
        lower_vec = arm_segment(lower_deg, lower_z, side)
        frame[base + 3, :3] = np.subtract(upper_vec, BIND_OFFSETS[base + 3])
        frame[base + 5, :3] = np.subtract(lower_vec, BIND_OFFSETS[base + 5])
        frame[base + 5, 3:] = rotation(side * (90.0 + lower_deg + wrist_deg), 0.0, 0.0)

    frame[17, :3] = np.subtract(foot_r, BIND_OFFSETS[17])
    frame[18, :3] = np.subtract(foot_l, BIND_OFFSETS[18])

    frame[:, :3] = np.clip(np.rint(frame[:, :3] * 512.0), -32767, 32767)
    frame[:, 3:] = np.clip(np.rint(frame[:, 3:] * 32767.0), -32767, 32767)
    return frame.astype("<i2")


def blend_hand(a: str, b: str, u: float) -> tuple[float, ...]:
    w = smoothstep(u)
    return tuple(x + (y - x) * w for x, y in zip(HAND_POSES[a], HAND_POSES[b], strict=True))


def pack_fingers(right: tuple[float, ...], left: tuple[float, ...]) -> np.ndarray:
    vals = np.clip(np.rint(np.array((*right, *left)) * 255.0), 0, 255)
    return vals.astype("u1")


# ---------------------------------------------------------------------------
# Four original 20-second (40-beat @ 120 BPM) dance banks
# ---------------------------------------------------------------------------

def bank_groove(t: float) -> tuple[np.ndarray, np.ndarray]:
    """Bank 0 ('groove'): upbeat idol step-touch, alternating waves & quarter turns."""
    beat = t * 2.0
    # Smooth envelope fading to neutral at t=0 and t=20 for clean looping
    env = sin(pi * t / 20.0) ** 0.35
    bounce = -0.26 * (0.5 - 0.5 * cos(tau * beat))
    sway = 0.85 * sin(tau * beat / 4.0) * env
    body_yaw = 24.0 * sin(tau * t / 10.0) + 12.0 * sin(tau * t / 5.0)
    pelvis_yaw = 0.72 * body_yaw - 9.0 * cos(tau * beat / 4.0) * env
    head_yaw = -0.35 * body_yaw + 14.0 * sin(tau * t / 6.6667)
    chest_roll = 5.5 * sin(tau * beat / 4.0)
    head_roll = -8.0 * sin(tau * beat / 4.0) + 4.0 * sin(tau * beat / 8.0)
    head_pitch = 3.0 * sin(tau * beat / 2.0)

    # Right & left arm alternating high cheer wave and hip-level beat bounce
    phase_r = sin(tau * t / 4.0)
    phase_l = sin(tau * t / 4.0 + pi)
    r_upper = -42.0 + 48.0 * max(0.0, phase_r) - 14.0 * max(0.0, -phase_r)
    r_lower = -20.0 + 78.0 * max(0.0, phase_r) + 16.0 * sin(tau * beat) * max(0.0, phase_r)
    l_upper = -42.0 + 48.0 * max(0.0, phase_l) - 14.0 * max(0.0, -phase_l)
    l_lower = -20.0 + 78.0 * max(0.0, phase_l) + 16.0 * sin(tau * beat + pi) * max(0.0, phase_l)

    r_wrist = 24.0 * sin(tau * beat) * max(0.0, phase_r)
    l_wrist = 24.0 * sin(tau * beat + pi) * max(0.0, phase_l)

    step_r = max(0.0, sin(tau * beat / 4.0))
    step_l = max(0.0, -sin(tau * beat / 4.0))
    foot_r = (-1.05 - 0.55 * step_r, 1.34 + 0.55 * (step_r ** 2) * (0.5 + 0.5 * sin(tau * beat)), 0.35 * step_r)
    foot_l = (1.05 + 0.55 * step_l, 1.34 + 0.55 * (step_l ** 2) * (0.5 - 0.5 * sin(tau * beat)), -0.35 * step_l)

    frame = pack_frame(
        root_delta=(sway, bounce, 0.25 * sin(tau * t / 5.0)),
        chest_rot=(chest_roll, body_yaw, 2.5 * sin(tau * beat / 2.0)),
        head_rot=(head_roll, head_yaw, head_pitch),
        pelvis_rot=(-3.5 * sin(tau * beat / 4.0), pelvis_yaw, 0.0),
        right_arm=(r_upper, r_lower, 12.0 + 10.0 * max(0.0, phase_r), 16.0 + 14.0 * max(0.0, phase_r), r_wrist),
        left_arm=(l_upper, l_lower, 12.0 + 10.0 * max(0.0, phase_l), 16.0 + 14.0 * max(0.0, phase_l), l_wrist),
        foot_r=foot_r,
        foot_l=foot_l,
    )
    rh = blend_hand("soft", "open", max(0.0, phase_r))
    lh = blend_hand("soft", "v", max(0.0, phase_l))
    return frame, pack_fingers(rh, lh)


def bank_sway(t: float) -> tuple[np.ndarray, np.ndarray]:
    """Bank 1 ('sway'): lyrical wide-arm sway; front-facing at t=5.0s (ms=25000)."""
    beat = t * 2.0
    # At t=5.0s (beat=10), sin(pi * (t - 5) / 5) = 0 -> crisp front-facing portrait!
    yaw_wave = sin(tau * (t - 5.0) / 10.0)
    body_yaw = 18.0 * yaw_wave
    pelvis_yaw = 14.0 * yaw_wave
    head_yaw = -6.0 * yaw_wave + 8.0 * sin(tau * (t - 5.0) / 20.0)

    sway = 0.72 * sin(tau * t / 8.0)
    dip = -0.18 * (0.5 - 0.5 * cos(tau * beat / 2.0))
    chest_roll = 4.5 * sin(tau * t / 8.0)
    head_roll = -7.0 * sin(tau * t / 8.0)

    arc = 0.5 + 0.5 * sin(tau * (t - 2.5) / 10.0)
    r_upper = -62.0 + 78.0 * arc + 8.0 * sin(tau * t / 4.0)
    r_lower = -48.0 + 76.0 * arc + 10.0 * sin(tau * t / 4.0 - 0.6)
    l_upper = -54.0 + 68.0 * (1.0 - arc) + 8.0 * cos(tau * t / 4.0)
    l_lower = -40.0 + 72.0 * (1.0 - arc) + 10.0 * cos(tau * t / 4.0 - 0.6)

    shift = sin(tau * t / 8.0)
    foot_r = (-1.15 - 0.35 * max(0.0, -shift), 1.34 + 0.30 * max(0.0, shift), 0.28 * shift)
    foot_l = (1.15 + 0.35 * max(0.0, shift), 1.34 + 0.30 * max(0.0, -shift), -0.28 * shift)

    frame = pack_frame(
        root_delta=(sway, dip, 0.20 * cos(tau * t / 10.0)),
        chest_rot=(chest_roll, body_yaw, 1.8 * sin(tau * t / 4.0)),
        head_rot=(head_roll, head_yaw, 2.2 * sin(tau * t / 5.0)),
        pelvis_rot=(-2.5 * shift, pelvis_yaw, 0.0),
        right_arm=(r_upper, r_lower, 10.0 + 14.0 * arc, 14.0 + 16.0 * arc, -14.0 * arc),
        left_arm=(l_upper, l_lower, 10.0 + 14.0 * (1.0 - arc), 14.0 + 16.0 * (1.0 - arc), -14.0 * (1.0 - arc)),
        foot_r=foot_r,
        foot_l=foot_l,
    )
    rh = blend_hand("soft", "open", arc)
    lh = blend_hand("open", "soft", arc)
    return frame, pack_fingers(rh, lh)


def bank_spark(t: float) -> tuple[np.ndarray, np.ndarray]:
    """Bank 2 ('spark'): energetic chorus cheer, double-beat hops & a mid-bank 360 spin."""
    beat = t * 2.0
    # Smooth 360-degree turn between t=8.0s and t=12.0s
    if 8.0 <= t <= 12.0:
        spin = 360.0 * smoothstep((t - 8.0) / 4.0)
    else:
        spin = 0.0
    body_yaw = spin + 16.0 * sin(tau * t / 4.0)
    pelvis_yaw = spin + 12.0 * sin(tau * t / 4.0 + 0.3)
    head_yaw = -10.0 * sin(tau * t / 4.0)

    hop = 0.42 * max(0.0, sin(tau * beat)) - 0.30 * (0.5 - 0.5 * cos(tau * beat))
    sway = 0.65 * sin(tau * beat / 2.0)

    # Double-arm chorus pumps alternating with crossed-chest accent
    pump = 0.5 + 0.5 * sin(tau * beat / 2.0)
    r_upper = -18.0 + 52.0 * pump
    r_lower = 10.0 + 65.0 * pump + 12.0 * sin(tau * beat)
    l_upper = -18.0 + 52.0 * (1.0 - pump)
    l_lower = 10.0 + 65.0 * (1.0 - pump) - 12.0 * sin(tau * beat)

    lift_r = 0.85 * max(0.0, sin(tau * beat / 2.0)) ** 2
    lift_l = 0.85 * max(0.0, -sin(tau * beat / 2.0)) ** 2
    foot_r = (-1.10 - 0.40 * lift_r, 1.34 + lift_r, 0.45 * lift_r)
    foot_l = (1.10 + 0.40 * lift_l, 1.34 + lift_l, 0.45 * lift_l)

    frame = pack_frame(
        root_delta=(sway, hop, 0.30 * sin(tau * beat / 4.0)),
        chest_rot=(6.5 * sin(tau * beat / 2.0), body_yaw, 3.5 * sin(tau * beat)),
        head_rot=(-7.5 * sin(tau * beat / 2.0), head_yaw, 3.0 * cos(tau * beat)),
        pelvis_rot=(-4.0 * sin(tau * beat / 2.0), pelvis_yaw, 0.0),
        right_arm=(r_upper, r_lower, 16.0 + 14.0 * pump, 22.0 + 16.0 * pump, 18.0 * sin(tau * beat)),
        left_arm=(l_upper, l_lower, 16.0 + 14.0 * (1.0 - pump), 22.0 + 16.0 * (1.0 - pump), -18.0 * sin(tau * beat)),
        foot_r=foot_r,
        foot_l=foot_l,
    )
    rh = blend_hand("fist", "v", pump)
    lh = blend_hand("v", "fist", pump)
    return frame, pack_fingers(rh, lh)


STARLIGHT_KEYS = [
    # t,  ru,   rl,  rz,  rfz, rw,   lu,   ll,  lz,  lfz, lw, lean, tilt,  yaw, sway,  dip, step, lift
    ( 0.0, -70, -52,  10,  14,  0,  -66, -58,  10,  18,  0,   -2,    3,    6, -.30, .10, 0.0, 0.0),
    ( 2.5, -24,  18,  20,  28, 12,  -52, -16,  14,  24,  6,    3,   -5,  -18,  .35, .24, 0.0, 0.0),
    ( 5.0,  20,  34,  10,  12,-24,   18,  30,  10,  12,-24,    0,    8,   -6,  .10, .06, 0.0, 0.0),
    ( 7.5,  14,  26,  14,  18, -8,   28,  52,  12,  16, 10,   -4,    6,   22, -.45, .18, 0.8, 1.1),
    (10.0, -45,  54,  22,  34, 20,  -45,  54,  22,  34, 20,    0,   -4,  -26,  .50, .32, 0.0, 0.0),
    (12.5, -60, -28,  12,  18,  6,   22,  66,  16,  24, 24,    5,   -7,   16, -.20, .14, 0.6, 0.8),
    (15.0,  26,  62,  14,  22, 18,  -55, -22,  12,  18,  4,   -5,    7,  -14,  .40, .20, 0.0, 0.0),
    (17.5, -18,  12,  16,  24,-10,  -18,  12,  16,  24,-10,    2,    4,    8, -.15, .28, 0.0, 0.0),
    (20.0, -70, -52,  10,  14,  0,  -66, -58,  10,  18,  0,   -2,    3,    6, -.30, .10, 0.0, 0.0),
]


def bank_starlight(t: float) -> tuple[np.ndarray, np.ndarray]:
    """Bank 3 ('starlight'): showcase spotlight gestures, point cues & sweeping arcs."""
    vals = sample_curve(t, STARLIGHT_KEYS)
    r_arm = tuple(vals[0:5])
    l_arm = tuple(vals[5:10])
    lean, tilt, yaw, sway, dip, step, lift = vals[10:17]
    micro = sin(tau * t)
    frame = pack_frame(
        root_delta=(sway, -dip + 0.08 * micro, 0.16 * cos(tau * t / 4.0)),
        chest_rot=(lean + 1.0 * micro, yaw * 0.8, 2.0 * micro),
        head_rot=(tilt - lean, yaw * 0.35, 2.5 * sin(tau * t / 2.0)),
        pelvis_rot=(-sway * 5.0, yaw * 0.65, 0.0),
        right_arm=(r_arm[0] + 2.0 * micro, r_arm[1] + 2.5 * micro, r_arm[2], r_arm[3], r_arm[4]),
        left_arm=(l_arm[0] - 2.0 * micro, l_arm[1] - 2.5 * micro, l_arm[2], l_arm[3], l_arm[4]),
        foot_r=(-1.05 - 0.90 * step, 1.34 + lift, 0.40 + 0.95 * step),
        foot_l=(1.05 + 0.35 * max(0.0, sway), 1.34, -0.30),
    )
    if 11.5 < t < 16.0:
        rh = HAND_POSES["point"]
        lh = HAND_POSES["open"]
    elif 4.0 < t < 9.0:
        rh = HAND_POSES["open"]
        lh = HAND_POSES["open"]
    else:
        rh = HAND_POSES["soft"]
        lh = HAND_POSES["soft"]
    return frame, pack_fingers(rh, lh)


BANK_FUNCS = (bank_groove, bank_sway, bank_spark, bank_starlight)


# ---------------------------------------------------------------------------
# Six original procedural idle clips (VRMA container for demo_idle_clips)
# 0: Breathing Loop, 1: Relax Stretch, 2: Look Around,
# 3: Thinking Pose, 4: Friendly Wave, 5: Shy Pat / Blush Reaction
# ---------------------------------------------------------------------------

def idle_breathing(t: float, dur: float) -> np.ndarray:
    u = sin(tau * t / dur)
    return pack_frame(
        root_delta=(0.14 * u, 0.07 * sin(tau * t / (dur * 0.5)), 0.0),
        chest_rot=(1.4 * u, 3.0 * u, 1.2 * sin(tau * t / (dur * 0.5))),
        head_rot=(-2.2 * u, 4.0 * sin(tau * t / dur + 0.4), 1.5 * u),
        pelvis_rot=(-1.0 * u, 2.0 * u, 0.0),
        right_arm=(-76.0 + 3.0 * u, -68.0 + 3.5 * u, 8.0, 12.0, 0.0),
        left_arm=(-76.0 - 3.0 * u, -68.0 - 3.5 * u, 8.0, 12.0, 0.0),
        foot_r=(-0.95, 1.34, 0.0),
        foot_l=(0.95, 1.34, 0.0),
    )


def idle_relax(t: float, dur: float) -> np.ndarray:
    w = sin(pi * t / dur) ** 2
    return pack_frame(
        root_delta=(0.25 * w, 0.16 * w, 0.0),
        chest_rot=(3.0 * w, 6.0 * w, -3.0 * w),
        head_rot=(-6.0 * w, -5.0 * w, -4.0 * w),
        pelvis_rot=(-2.0 * w, 4.0 * w, 0.0),
        right_arm=(-76.0 + 62.0 * w, -68.0 + 82.0 * w, 8.0 + 10.0 * w, 12.0 + 14.0 * w, -12.0 * w),
        left_arm=(-76.0 + 58.0 * w, -68.0 + 78.0 * w, 8.0 + 10.0 * w, 12.0 + 14.0 * w, -12.0 * w),
        foot_r=(-1.02, 1.34, 0.0),
        foot_l=(1.02, 1.34, 0.0),
    )


def idle_look_around(t: float, dur: float) -> np.ndarray:
    sweep = sin(tau * t / dur) * sin(pi * t / dur)
    return pack_frame(
        root_delta=(0.22 * sweep, 0.04 * sin(tau * t / dur), 0.0),
        chest_rot=(2.0 * sweep, 14.0 * sweep, 0.0),
        head_rot=(-4.0 * sweep, 26.0 * sweep, 3.0 * sin(pi * t / dur)),
        pelvis_rot=(-1.5 * sweep, 9.0 * sweep, 0.0),
        right_arm=(-75.0 + 8.0 * abs(sweep), -64.0 + 14.0 * abs(sweep), 10.0, 14.0, 0.0),
        left_arm=(-75.0 + 8.0 * abs(sweep), -64.0 + 14.0 * abs(sweep), 10.0, 14.0, 0.0),
        foot_r=(-0.96, 1.34, 0.12 * sweep),
        foot_l=(0.96, 1.34, -0.12 * sweep),
    )


def idle_thinking(t: float, dur: float) -> np.ndarray:
    w = sin(pi * t / dur) ** 1.6
    return pack_frame(
        root_delta=(-0.22 * w, -0.08 * w, 0.0),
        chest_rot=(-3.5 * w, -10.0 * w, 2.0 * w),
        head_rot=(10.0 * w, 8.0 * w, 5.0 * w),
        pelvis_rot=(2.0 * w, -6.0 * w, 0.0),
        right_arm=(-76.0 + 42.0 * w, -68.0 + 142.0 * w, 10.0 + 18.0 * w, 14.0 + 28.0 * w, 10.0 * w),
        left_arm=(-76.0 + 10.0 * w, -68.0 + 18.0 * w, 10.0, 14.0, 0.0),
        foot_r=(-0.92, 1.34, 0.10 * w),
        foot_l=(1.02, 1.34, -0.10 * w),
    )


def idle_wave(t: float, dur: float) -> np.ndarray:
    w = sin(pi * t / dur) ** 1.4
    flutter = sin(tau * t * 2.2) * w
    return pack_frame(
        root_delta=(0.24 * w, 0.08 * w, 0.0),
        chest_rot=(3.0 * w, 8.0 * w, 0.0),
        head_rot=(-6.0 * w, -4.0 * w, -2.0 * w),
        pelvis_rot=(-2.0 * w, 5.0 * w, 0.0),
        right_arm=(-76.0 + 4.0 * w, -66.0 + 6.0 * w, 9.0, 12.0, 0.0),
        left_arm=(-76.0 + 96.0 * w, -68.0 + 146.0 * w + 16.0 * flutter, 10.0 + 10.0 * w, 14.0 + 14.0 * w, 28.0 * flutter),
        foot_r=(-0.95, 1.34, 0.0),
        foot_l=(1.04, 1.34, 0.08 * w),
    )


def idle_shy(t: float, dur: float) -> np.ndarray:
    w = sin(pi * t / dur) ** 1.5
    sway = sin(tau * t * 1.3) * w
    return pack_frame(
        root_delta=(0.18 * sway, -0.12 * w, 0.0),
        chest_rot=(4.0 * sway, -8.0 * w, 4.0 * w),
        head_rot=(12.0 * w, 6.0 * sway, 7.0 * w),
        pelvis_rot=(-2.5 * sway, -5.0 * w, 0.0),
        right_arm=(-76.0 + 36.0 * w, -68.0 + 126.0 * w, 10.0 + 18.0 * w, 14.0 + 24.0 * w, 6.0 * w),
        left_arm=(-76.0 + 36.0 * w, -68.0 + 126.0 * w, 10.0 + 18.0 * w, 14.0 + 24.0 * w, 6.0 * w),
        foot_r=(-0.90, 1.34, 0.0),
        foot_l=(0.90, 1.34, 0.0),
    )


IDLE_SPECS = (
    (idle_breathing, 4.0),
    (idle_relax, 4.0),
    (idle_look_around, 4.0),
    (idle_thinking, 4.0),
    (idle_wave, 4.0),
    (idle_shy, 3.0),
)


# ---------------------------------------------------------------------------
# Derived phrase_table.inc and pose_bridge tables
# ---------------------------------------------------------------------------

def build_phrase_table(all_keys: np.ndarray, *, generator: str = "tools/rig2/generate_stage_motion.py") -> str:
    keys = all_keys.astype(np.float64)
    positions = keys[..., :3] / 512.0
    rot = keys[..., 3:]
    rot = rot / np.maximum(np.linalg.norm(rot, axis=-1, keepdims=True), 1e-9)

    def angles(a: np.ndarray, b: np.ndarray) -> np.ndarray:
        return 2.0 * np.arccos(np.clip(np.abs((a * b).sum(axis=-1)), 0.0, 1.0))

    speed = angles(rot[:, 1:], rot[:, :-1])
    intensity = speed.reshape(len(keys), 5, 120, BONES).mean(axis=(2, 3))
    lo, hi = np.percentile(intensity, [5, 95])
    levels = np.clip((intensity - lo) / max(1e-6, hi - lo), 0.0, 1.0)

    cost = []
    for bank in range(len(keys)):
        for end in range(120, 601, 120):
            gap = angles(rot[bank, end], rot[:, :600:120]).mean(axis=-1)
            delta = np.linalg.norm(positions[bank, end] - positions[:, :600:120], axis=-1).mean(axis=-1)
            dv = np.abs(speed[bank, end - 4:end].mean(axis=0) - speed.reshape(len(keys), 5, 120, BONES)[:, :, :4].mean(axis=2)).mean(axis=-1)
            cost.append((gap + 3.0 * dv + 0.1 * delta).flatten())
    cost_arr = np.stack(cost)
    cost_arr -= cost_arr.min(axis=1, keepdims=True)
    cost_arr = np.minimum(cost_arr, 1.0)

    def fmt(name: str, arr: np.ndarray) -> str:
        rows = ["    {" + ", ".join(str(round(x * 255)) for x in row) + "}," for row in arr]
        return f"constexpr uint8_t {name}[{len(arr)}][{arr.shape[1]}] = {{\n" + "\n".join(rows) + "\n};\n"

    return (
        f"// Generated by {generator}\n"
        + fmt("activity", levels)
        + fmt("transition", cost_arr)
    )


def build_pose_bridge(
    all_keys: np.ndarray,
    all_fingers: np.ndarray,
    src_bank: int,
    src_frame: int,
    dst_bank: int,
    dst_frame: int,
) -> np.ndarray:
    """Build a 24-sample smooth inertial bridge between two procedural bank cuts."""
    out = np.zeros((BRIDGE_SAMPLES, BONES * 14 + 10), dtype="u1")
    for k in range(BRIDGE_SAMPLES):
        u = smoothstep(k / float(BRIDGE_SAMPLES - 1))
        fa = min(FRAMES - 1, src_frame + k)
        fb = min(FRAMES - 1, dst_frame + k)
        ka = all_keys[src_bank, fa].astype(np.float64)
        kb = all_keys[dst_bank, fb].astype(np.float64)
        pos = (1.0 - u) * ka[:, :3] + u * kb[:, :3]
        qa = ka[:, 3:]
        qb = kb[:, 3:]
        sign = np.where((qa * qb).sum(axis=-1, keepdims=True) < 0.0, -1.0, 1.0)
        q = (1.0 - u) * qa + u * sign * qb
        q /= np.maximum(np.linalg.norm(q, axis=-1, keepdims=True), 1e-9)
        merged = np.empty((BONES, 7), dtype="<i2")
        merged[:, :3] = np.clip(np.rint(pos), -32767, 32767).astype("<i2")
        merged[:, 3:] = np.clip(np.rint(q * 32767.0), -32767, 32767).astype("<i2")
        dig = np.rint((1.0 - u) * all_fingers[src_bank, fa] + u * all_fingers[dst_bank, fb]).clip(0, 255).astype("u1")
        out[k, : BONES * 14] = merged.view("u1").reshape(-1)
        out[k, BONES * 14 :] = dig
    return out.reshape(-1)


def update_stage_corrections(
    path: Path,
    bridges: list[np.ndarray],
    *,
    generator: str = "tools/rig2/generate_stage_motion.py",
) -> None:
    """Replace pose_bridge in stage_corrections.inc while preserving head_field."""
    existing = path.read_text(encoding="utf-8")
    match = re.search(r"static const int8_t head_field\[", existing)
    if not match:
        raise ValueError(f"Expected head_field table in {path}")
    head_field_tail = existing[match.start():]
    lines = [
        f"// pose_bridge generated by {generator}",
        f"static const uint8_t pose_bridge[{len(bridges)}][{bridges[0].size}] = {{",
    ]
    for block in bridges:
        lines.append("    {")
        for row in block.reshape(BRIDGE_SAMPLES, -1):
            lines.append("        " + ",".join(map(str, row.tolist())) + ",")
        lines.append("    },")
    lines.append("};")
    lines.append("")
    path.write_text("\n".join(lines) + head_field_tail, encoding="utf-8")


def generate(out_dir: Path, update_tables: bool = True) -> None:
    out_dir.mkdir(parents=True, exist_ok=True)
    header = pack_bind_header()
    all_keys = np.zeros((4, FRAMES, BONES, 7), dtype="<i2")
    all_fingers = np.zeros((4, FRAMES, 10), dtype="u1")
    for b, fn in enumerate(BANK_FUNCS):
        for i in range(FRAMES):
            k, f = fn(i / float(FPS))
            all_keys[b, i] = k
            all_fingers[b, i] = f

    (out_dir / "dance.bin").write_bytes(header + all_keys[0].tobytes())
    (out_dir / "extra.bin").write_bytes(all_keys[1:].tobytes())
    (out_dir / "fingers.bin").write_bytes(all_fingers.tobytes())

    # Pack 6 procedural VRMA idle clips
    clips = []
    for fn, dur in IDLE_SPECS:
        nframes = int(round(dur * FPS)) + 1
        body = np.stack([fn(i / float(FPS), dur) for i in range(nframes)], axis=0)
        clips.append(struct.pack("<I", nframes) + header + body.tobytes())

    count = len(clips)
    offset = 8 + count * 8
    offsets, sizes = [], []
    for blob in clips:
        offsets.append(offset)
        sizes.append(len(blob))
        offset += len(blob)
    vrma = bytearray(b"VRMA")
    vrma += struct.pack("<I", count)
    vrma += struct.pack(f"<{count}I", *offsets)
    vrma += struct.pack(f"<{count}I", *sizes)
    for blob in clips:
        vrma += blob
    (out_dir / "idle_vrma.bin").write_bytes(vrma)

    if update_tables:
        (out_dir / "phrase_table.inc").write_text(build_phrase_table(all_keys), encoding="utf-8")
        # Bridge 1: bank 2 end (beat 40 -> frame 576) to bank 3 beat 16 (frame 240)
        # Bridge 2: bank 3 beat 32 (frame 480) to bank 0 beat 8 (frame 120)
        bridges = [
            build_pose_bridge(all_keys, all_fingers, 2, 576, 3, 240),
            build_pose_bridge(all_keys, all_fingers, 3, 480, 0, 120),
        ]
        update_stage_corrections(out_dir / "stage_corrections.inc", bridges)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=VMD_MAIN, help="Target directory (default: projects/tianyi_vmd/main)")
    parser.add_argument("--no-tables", action="store_true", help="Write only the four .bin banks")
    args = parser.parse_args()
    generate(args.out, update_tables=not args.no_tables)


if __name__ == "__main__":
    main()
