#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Retarget CC-BY-4.0 exptech/g1-moves (MOVIN TRACIN 60 FPS 51-joint BVH)
humanoid dance captures into Kinetic2D's 19-bone stage motion format
(dance.bin, extra.bin, fingers.bin) and derived tables (phrase_table.inc,
pose_bridge in stage_corrections.inc).

Pure NumPy + Python stdlib (no SciPy dependency).

Upstream dataset:
  https://huggingface.co/datasets/exptech/g1-moves
  Revision: 9ed267dcd6d1938e31eb4068dfead483b76f817c
  License:  CC-BY-4.0 (Experiential Technologies / Mitch Chaiet;
            dance performances by Jasmine Coro)
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
from pathlib import Path
import sys
import urllib.request

import numpy as np

THIS_DIR = Path(__file__).resolve().parent
if str(THIS_DIR) not in sys.path:
    sys.path.insert(0, str(THIS_DIR))

from generate_stage_motion import (
    BIND_OFFSETS,
    BONES,
    FPS,
    FRAMES,
    VMD_MAIN,
    build_phrase_table,
    build_pose_bridge,
    pack_bind_header,
    update_stage_corrections,
)

G1_MOVES_REPO = "https://huggingface.co/datasets/exptech/g1-moves"
G1_MOVES_REVISION = "9ed267dcd6d1938e31eb4068dfead483b76f817c"
CANONICAL_OFFSETS = np.asarray(BIND_OFFSETS, dtype=np.float64)

FINGER_PREFIXES = (
    ("Right", ("Thumb", "Index", "Middle", "Ring", "Pinky")),
    ("Left",  ("Thumb", "Index", "Middle", "Ring", "Pinky")),
)


@dataclass(frozen=True)
class BankSpec:
    label: str
    clip: str
    sha256: str
    start_s: float
    speed: float = 1.0
    max_root_x: float = 5.5
    smooth_win: int = 9

    @property
    def filename(self) -> str:
        return f"{self.clip}.bvh"

    @property
    def repo_relpath(self) -> str:
        return f"dance/{self.clip}/capture/{self.clip}.bvh"

    @property
    def url(self) -> str:
        return f"{G1_MOVES_REPO}/resolve/{G1_MOVES_REVISION}/{self.repo_relpath}"


# Six contrasting real-dancer pop/stage choreography banks (Jasmine Coro, CC-BY-4.0):
#   Bank 0 (groove):    upbeat pop groove with 355 deg spin
#   Bank 1 (sway):      graceful lyrical stage passage
#   Bank 2 (spark):     high-energy chorus with wide travel & 357 deg spin
#   Bank 3 (starlight): expressive cheer/idol showcase with high kicks & 210 deg turns
BANK_SPECS: tuple[BankSpec, ...] = (
    BankSpec(
        label="groove",
        clip="J_Dance12_LushLife",
        sha256="91204ffe59ebf824c73e925b15ff0c32f8bf40b880d41f4b08f6e2816c748cb3",
        start_s=3.0,
        speed=1.0,
        max_root_x=5.5,
        smooth_win=9,
    ),
    BankSpec(
        label="sway",
        clip="J_Dance23_MidnightSun",
        sha256="b3683fbe1b12c5b146160dfe06b4d376bcc6bebebe8c322ba110d108be5263ef",
        start_s=4.0,
        speed=1.0,
        max_root_x=4.5,
        smooth_win=9,
    ),
    BankSpec(
        label="spark",
        clip="J_Dance5_Hype",
        sha256="ec51fc60154e8c011e1da3b3f1327c07419552fd47be5f5419330d0d2fecf76c",
        start_s=2.0,
        speed=1.0,
        max_root_x=6.0,
        smooth_win=9,
    ),
    BankSpec(
        label="starlight",
        clip="J_Dance19_LetsGO",
        sha256="0d5293d9ed2cc567408392321bc26837a3730c2edc78a18fd8d7c03d7ffeb8cc",
        start_s=1.0,
        speed=1.0,
        max_root_x=5.5,
        smooth_win=9,
    ),
    BankSpec(label="salsa", clip="J_Dance2_Salsa",
             sha256="a73461e17dc470956f150e4921028cd0158590b2d20ff4a1efc83f02b29f684e", start_s=15.5),
    BankSpec(label="shuffle", clip="J_Dance17_Shuffle",
             sha256="f644570f5ac8a576a75c2c99793c51f1ba099dd82d914e9a7cd881122ae3eb17", start_s=11.75),
)

# Exact symmetric Savitzky-Golay FIR weights (polyorder 2/3, zero phase lag)
_SAVGOL_KERNELS = {
    5: np.array([-3, 12, 17, 12, -3], dtype=np.float64) / 35.0,
    7: np.array([-2, 3, 6, 7, 6, 3, -2], dtype=np.float64) / 21.0,
    9: np.array([-21, 14, 39, 54, 59, 54, 39, 14, -21], dtype=np.float64) / 231.0,
}


def savgol_smooth(arr: np.ndarray, window: int) -> np.ndarray:
    """Zero-phase quadratic/cubic Savitzky-Golay smoothing along axis 0."""
    if window < 5 or arr.shape[0] < window:
        return arr
    kernel = _SAVGOL_KERNELS[window]
    half = window // 2
    padded = np.pad(arr, ((half, half), (0, 0)), mode="reflect")
    out = np.zeros_like(arr, dtype=np.float64)
    for k, w in enumerate(kernel):
        out += w * padded[k : k + arr.shape[0]]
    return out


def axis_rot_matrix(axis: str, rad: np.ndarray) -> np.ndarray:
    """Vectorized (F, 3, 3) elementary right-handed rotation matrix around X, Y or Z."""
    c = np.cos(rad)
    s = np.sin(rad)
    z = np.zeros_like(c)
    o = np.ones_like(c)
    if axis == "X":
        rows = [(o, z, z), (z, c, -s), (z, s, c)]
    elif axis == "Y":
        rows = [(c, z, s), (z, o, z), (-s, z, c)]
    elif axis == "Z":
        rows = [(c, -s, z), (s, c, z), (z, z, o)]
    else:
        raise ValueError(f"Unsupported rotation axis: {axis}")
    return np.stack([np.stack(r, axis=-1) for r in rows], axis=-2)


def euler_to_matrices(axes: list[str], deg_cols: list[np.ndarray]) -> np.ndarray:
    """Compose intrinsic Euler rotations in BVH channel order -> (F, 3, 3)."""
    mat = axis_rot_matrix(axes[0], np.deg2rad(deg_cols[0]))
    for ax, col in zip(axes[1:], deg_cols[1:]):
        mat = np.einsum("fij,fjk->fik", mat, axis_rot_matrix(ax, np.deg2rad(col)))
    return mat


def matrices_to_quats(R: np.ndarray) -> np.ndarray:
    """Convert (F, 3, 3) proper rotation matrices to unit quaternions (x, y, z, w)."""
    F = R.shape[0]
    q = np.empty((F, 4), dtype=np.float64)
    m00, m01, m02 = R[:, 0, 0], R[:, 0, 1], R[:, 0, 2]
    m10, m11, m12 = R[:, 1, 0], R[:, 1, 1], R[:, 1, 2]
    m20, m21, m22 = R[:, 2, 0], R[:, 2, 1], R[:, 2, 2]
    tr = m00 + m11 + m22

    for i in range(F):
        if tr[i] > 0.0:
            s = np.sqrt(tr[i] + 1.0) * 2.0
            q[i] = ((m21[i] - m12[i]) / s, (m02[i] - m20[i]) / s, (m10[i] - m01[i]) / s, 0.25 * s)
        elif m00[i] >= m11[i] and m00[i] >= m22[i]:
            s = np.sqrt(max(1e-12, 1.0 + m00[i] - m11[i] - m22[i])) * 2.0
            q[i] = (0.25 * s, (m01[i] + m10[i]) / s, (m02[i] + m20[i]) / s, (m21[i] - m12[i]) / s)
        elif m11[i] >= m22[i]:
            s = np.sqrt(max(1e-12, 1.0 + m11[i] - m00[i] - m22[i])) * 2.0
            q[i] = ((m01[i] + m10[i]) / s, 0.25 * s, (m12[i] + m21[i]) / s, (m02[i] - m20[i]) / s)
        else:
            s = np.sqrt(max(1e-12, 1.0 + m22[i] - m00[i] - m11[i])) * 2.0
            q[i] = ((m02[i] + m20[i]) / s, (m12[i] + m21[i]) / s, 0.25 * s, (m10[i] - m01[i]) / s)

    q /= np.maximum(np.linalg.norm(q, axis=-1, keepdims=True), 1e-12)
    # Enforce temporal hemisphere continuity for clean SLERP/nlerp in demo.c
    for i in range(1, F):
        if np.dot(q[i - 1], q[i]) < 0.0:
            q[i] = -q[i]
    return q


def parse_bvh(path: Path):
    """Parse ASCII BVH hierarchy and motion frames."""
    lines = [
        line.strip()
        for line in path.read_text(encoding="utf-8", errors="replace").splitlines()
        if line.strip()
    ]
    joints = []
    stack: list[int] = []
    in_end_site = False
    i = 0
    while i < len(lines):
        line = lines[i]
        if line == "MOTION":
            i += 1
            break
        parts = line.split()
        if parts[0] in ("ROOT", "JOINT"):
            parent = stack[-1] if stack else -1
            idx = len(joints)
            joints.append({
                "name": parts[1],
                "parent": parent,
                "offset": np.zeros(3, dtype=np.float64),
                "channels": [],
            })
            stack.append(idx)
        elif parts[0] == "End" and len(parts) > 1 and parts[1] == "Site":
            in_end_site = True
            stack.append(-2)
        elif parts[0] == "OFFSET" and not in_end_site:
            joints[stack[-1]]["offset"] = np.array([float(x) for x in parts[1:4]], dtype=np.float64)
        elif parts[0] == "CHANNELS" and not in_end_site:
            joints[stack[-1]]["channels"] = parts[2:]
        elif parts[0] == "}":
            popped = stack.pop()
            if popped == -2:
                in_end_site = False
        i += 1

    n_frames = int(lines[i].split(":")[1].strip())
    frame_time = float(lines[i + 1].split(":")[1].strip())
    data = np.loadtxt(lines[i + 2 : i + 2 + n_frames], dtype=np.float64)
    if data.ndim == 1:
        data = data[None, :]
    return joints, frame_time, data


def eval_bvh_fk(joints, frame_data: np.ndarray) -> tuple[dict[str, np.ndarray], dict[str, np.ndarray]]:
    """Evaluate world positions (F, 3) and world rotation matrices (F, 3, 3) for every joint."""
    F = frame_data.shape[0]
    world_pos: list[np.ndarray] = [np.empty(0)] * len(joints)
    world_rot: list[np.ndarray] = [np.empty(0)] * len(joints)
    ch_col = 0
    for idx, j in enumerate(joints):
        chs = j["channels"]
        local_pos = np.broadcast_to(j["offset"], (F, 3)).copy()
        rot_axes: list[str] = []
        rot_vals: list[np.ndarray] = []
        for k, ch in enumerate(chs):
            col = frame_data[:, ch_col + k]
            if ch == "Xposition":
                local_pos[:, 0] += col
            elif ch == "Yposition":
                local_pos[:, 1] += col
            elif ch == "Zposition":
                local_pos[:, 2] += col
            elif ch == "Xrotation":
                rot_axes.append("X")
                rot_vals.append(col)
            elif ch == "Yrotation":
                rot_axes.append("Y")
                rot_vals.append(col)
            elif ch == "Zrotation":
                rot_axes.append("Z")
                rot_vals.append(col)
        ch_col += len(chs)
        if rot_axes:
            local_rot = euler_to_matrices(rot_axes, rot_vals)
        else:
            local_rot = np.broadcast_to(np.eye(3), (F, 3, 3)).copy()
        p = j["parent"]
        if p < 0:
            world_pos[idx] = local_pos
            world_rot[idx] = local_rot
        else:
            world_pos[idx] = world_pos[p] + np.einsum("fij,fj->fi", world_rot[p], local_pos)
            world_rot[idx] = np.einsum("fij,fjk->fik", world_rot[p], local_rot)
    return (
        {j["name"]: world_pos[i] for i, j in enumerate(joints)},
        {j["name"]: world_rot[i] for i, j in enumerate(joints)},
    )


def retarget_bvh(
    bvh_path: Path,
    *,
    start_s: float = 0.0,
    speed: float = 1.0,
    max_root_x: float = 5.5,
    smooth_win: int = 9,
) -> tuple[np.ndarray, np.ndarray]:
    """Retarget a Y-up, +Z-front humanoid BVH into (601, 19, 7) int16 keys and (601, 10) uint8 fingers."""
    joints, dt, raw = parse_bvh(bvh_path)
    dur_s = (len(raw) - 1) * dt
    if dur_s >= 20.0 / speed + start_s:
        t_src = start_s + np.arange(FRAMES) / float(FPS) * speed
    elif dur_s >= 20.0 / speed:
        t_src = np.linspace(0.0, 20.0 / speed, FRAMES)
    else:
        t_out = np.arange(FRAMES) / float(FPS) * speed
        cycle = 2.0 * max(dur_s, 0.5)
        u = np.mod(t_out, cycle)
        t_src = np.where(u <= dur_s, u, cycle - u)

    idx_f = np.clip(t_src / dt, 0, len(raw) - 1)
    i0 = np.floor(idx_f).astype(int)
    i1 = np.minimum(i0 + 1, len(raw) - 1)
    frac = (idx_f - i0)[:, None]

    unwrapped = raw.copy()
    ch_col = 0
    for j in joints:
        for ch in j["channels"]:
            if "rotation" in ch:
                unwrapped[:, ch_col] = np.rad2deg(np.unwrap(np.deg2rad(unwrapped[:, ch_col])))
            ch_col += 1
    sampled = unwrapped[i0] * (1.0 - frac) + unwrapped[i1] * frac
    sampled = savgol_smooth(sampled, smooth_win)

    zero_pose = np.zeros((1, raw.shape[1]), dtype=np.float64)
    tpose_pos, _ = eval_bvh_fk(joints, zero_pose)
    pos, rot = eval_bvh_fk(joints, sampled)

    # Mirror Z (M = diag(1, 1, -1)) to map (+X Left, +Y Up, +Z Front) -> demo.c (+X Left, +Y Up, -Z Front)
    M = np.diag([1.0, 1.0, -1.0])
    for k in pos:
        pos[k] = pos[k] @ M
        rot[k] = np.einsum("ij,fjk,kl->fil", M, rot[k], M)
        tpose_pos[k] = tpose_pos[k] @ M

    t_feet_y = 0.5 * (tpose_pos["LeftFoot"][0, 1] + tpose_pos["RightFoot"][0, 1])
    t_head_y = tpose_pos["Head"][0, 1]
    scale = 16.5 / max(0.5, t_head_y - t_feet_y)

    # Align average chest facing toward -Z (viewer)
    fwd = rot["Spine1"] @ np.array([0.0, 0.0, -1.0])
    mean_yaw = float(np.arctan2(np.mean(fwd[:, 0]), np.mean(-fwd[:, 2])))
    align_R = axis_rot_matrix("Y", np.array([mean_yaw]))[0]

    for k in pos:
        pos[k] = (pos[k] @ align_R.T) * scale
        rot[k] = np.einsum("ij,fjk->fik", align_R, rot[k])

    cx = float(np.median(pos["Hips"][:, 0]))
    cz = float(np.median(pos["Hips"][:, 2]))
    floor_y = float(np.percentile(np.minimum(pos["LeftFoot"][:, 1], pos["RightFoot"][:, 1]), 5))
    shift = np.array([cx, floor_y - 1.34, cz])
    for k in pos:
        pos[k] = pos[k] - shift

    hx = pos["Hips"][:, 0]
    hz = pos["Hips"][:, 2]
    clamped_x = max_root_x * np.tanh(hx / max_root_x)
    clamped_z = 3.0 * np.tanh(hz / 3.0)
    dx = hx - clamped_x
    dz = hz - clamped_z
    for k in pos:
        pos[k][:, 0] -= dx
        pos[k][:, 2] -= dz

    R_pelvis = rot["Hips"]
    R_chest = rot["Spine1"]
    R_neck = rot["Neck"]
    R_head = rot["Head"]
    R_neck_loc = np.einsum("fji,fjk->fik", R_chest, R_neck)
    R_head_loc = np.einsum("fji,fjk->fik", R_neck, R_head)

    out = np.zeros((FRAMES, BONES, 7), dtype=np.float64)
    out[:, :, 6] = 1.0

    hip_med_y = float(np.median(pos["Hips"][:, 1]))
    out[:, 0, 0] = pos["Hips"][:, 0]
    out[:, 0, 1] = np.clip(pos["Hips"][:, 1] - hip_med_y, -3.5, 3.5)
    out[:, 0, 2] = pos["Hips"][:, 2]

    out[:, 1, 3:] = matrices_to_quats(R_chest)
    out[:, 2, 3:] = matrices_to_quats(R_neck_loc)
    out[:, 3, 3:] = matrices_to_quats(R_head_loc)
    out[:, 4, 3:] = matrices_to_quats(R_pelvis)

    R_chest_T = np.transpose(R_chest, (0, 2, 1))
    chest_p = pos["Spine1"]
    for base, side_name in ((5, "Right"), (11, "Left")):
        sh = pos[f"{side_name}Arm"]
        el = pos[f"{side_name}ForeArm"]
        wr = pos[f"{side_name}Hand"]
        sh_loc = np.einsum("fij,fj->fi", R_chest_T, sh - chest_p)
        sh_delta = sh_loc - np.median(sh_loc, axis=0, keepdims=True)
        out[:, base, :3] = np.clip(sh_delta, -1.2, 1.2)

        u_world = el - sh
        f_world = wr - el
        u_len = np.maximum(np.linalg.norm(u_world, axis=-1, keepdims=True), 1e-4)
        f_len = np.maximum(np.linalg.norm(f_world, axis=-1, keepdims=True), 1e-4)
        u_loc = np.einsum("fij,fj->fi", R_chest_T, (u_world / u_len) * 3.0)
        f_loc = np.einsum("fij,fj->fi", R_chest_T, (f_world / f_len) * 3.0)
        out[:, base + 3, :3] = u_loc - CANONICAL_OFFSETS[base + 3]
        out[:, base + 5, :3] = f_loc - CANONICAL_OFFSETS[base + 5]
        angle = np.arctan2(f_loc[:, 1], f_loc[:, 0])
        wrist_roll = angle + (np.pi * 0.5 if side_name == "Left" else -np.pi * 0.5)
        out[:, base + 5, 3:] = matrices_to_quats(axis_rot_matrix("Z", wrist_roll))

    rf = pos["RightFoot"].copy()
    lf = pos["LeftFoot"].copy()
    rf[:, 1] = np.clip(rf[:, 1], 1.1, 10.5)
    lf[:, 1] = np.clip(lf[:, 1], 1.1, 10.5)
    out[:, 17, :3] = rf - CANONICAL_OFFSETS[17]
    out[:, 18, :3] = lf - CANONICAL_OFFSETS[18]

    out[:, :, :3] = np.clip(np.rint(out[:, :, :3] * 512.0), -32767, 32767)
    out[:, :, 3:] = np.clip(np.rint(out[:, :, 3:] * 32767.0), -32767, 32767)
    keys_i16 = out.astype("<i2")

    fingers_f = np.zeros((FRAMES, 10), dtype=np.float64)
    col = 0
    for side_name, digits in FINGER_PREFIXES:
        hand_R_T = np.transpose(rot[f"{side_name}Hand"], (0, 2, 1))
        for di, dname in enumerate(digits):
            total_ang = np.zeros(FRAMES, dtype=np.float64)
            parent_R_T = hand_R_T
            for ji in (1, 2, 3):
                jname = f"{side_name}Hand{dname}{ji}"
                if jname in rot:
                    rel_R = np.einsum("fij,fjk->fik", parent_R_T, rot[jname])
                    tr = np.clip((rel_R[:, 0, 0] + rel_R[:, 1, 1] + rel_R[:, 2, 2] - 1.0) * 0.5, -1.0, 1.0)
                    total_ang += np.arccos(tr)
                    parent_R_T = np.transpose(rot[jname], (0, 2, 1))
            denom = 1.5 if di == 0 else 3.2
            fingers_f[:, col] = 255.0 * np.clip(total_ang / denom, 0.0, 1.0)
            col += 1

    fingers_f = savgol_smooth(fingers_f, 7)
    fingers = np.clip(np.rint(fingers_f), 0, 255).astype("u1")
    return keys_i16, fingers


def verify_sha256(path: Path, expected: str) -> None:
    actual = hashlib.sha256(path.read_bytes()).hexdigest()
    if actual != expected:
        raise ValueError(
            f"SHA-256 mismatch for {path.name}: expected {expected}, got {actual}"
        )


def resolve_source(spec: BankSpec, source_dir: Path, *, download: bool) -> Path:
    candidate = source_dir / spec.filename
    if not candidate.is_file():
        nested = source_dir / spec.repo_relpath
        if nested.is_file():
            candidate = nested
        elif download:
            source_dir.mkdir(parents=True, exist_ok=True)
            print(f"Downloading {spec.url} -> {candidate}")
            urllib.request.urlretrieve(spec.url, candidate)
        else:
            raise FileNotFoundError(
                f"Missing {spec.filename} in {source_dir} (pass --download to fetch pinned {G1_MOVES_REVISION[:8]})"
            )
    verify_sha256(candidate, spec.sha256)
    return candidate


def retarget_all(
    source_dir: Path,
    out_dir: Path,
    *,
    download: bool = False,
    update_tables: bool = True,
) -> None:
    out_dir.mkdir(parents=True, exist_ok=True)
    all_keys = np.zeros((len(BANK_SPECS), FRAMES, BONES, 7), dtype="<i2")
    all_fingers = np.zeros((len(BANK_SPECS), FRAMES, 10), dtype="u1")

    for b, spec in enumerate(BANK_SPECS):
        bvh_path = resolve_source(spec, source_dir, download=download)
        keys_i16, fingers = retarget_bvh(
            bvh_path,
            start_s=spec.start_s,
            speed=spec.speed,
            max_root_x=spec.max_root_x,
            smooth_win=spec.smooth_win,
        )
        all_keys[b] = keys_i16
        all_fingers[b] = fingers

    header = pack_bind_header()
    (out_dir / "dance.bin").write_bytes(header + all_keys[0].tobytes())
    (out_dir / "extra.bin").write_bytes(all_keys[1:].tobytes())
    (out_dir / "fingers.bin").write_bytes(all_fingers.tobytes())

    if update_tables:
        gen_tag = "tools/rig2/retarget_stage_motion.py"
        (out_dir / "phrase_table.inc").write_text(
            build_phrase_table(all_keys, generator=gen_tag),
            encoding="utf-8",
        )
        bridges = [
            build_pose_bridge(all_keys, all_fingers, 2, 576, 3, 240),
            build_pose_bridge(all_keys, all_fingers, 3, 480, 0, 120),
        ]
        update_stage_corrections(out_dir / "stage_corrections.inc", bridges, generator=gen_tag)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--source-dir",
        type=Path,
        required=True,
        help="Directory holding the pinned exptech/g1-moves BVH files (or destination when using --download)",
    )
    parser.add_argument(
        "--out",
        type=Path,
        default=VMD_MAIN,
        help="Target directory (default: projects/tianyi_vmd/main)",
    )
    parser.add_argument(
        "--download",
        action="store_true",
        help="Download missing BVH files from the pinned exptech/g1-moves HuggingFace revision and verify SHA-256",
    )
    parser.add_argument(
        "--no-tables",
        action="store_true",
        help="Write only dance.bin, extra.bin and fingers.bin",
    )
    args = parser.parse_args()
    retarget_all(
        args.source_dir,
        args.out,
        download=args.download,
        update_tables=not args.no_tables,
    )


if __name__ == "__main__":
    main()
