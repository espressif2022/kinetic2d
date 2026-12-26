#!/usr/bin/env python3
"""Single-portrait to EMS1 avatar generator (CLI + backend for tools/quick_face).

Pure NumPy + Pillow implementation (zero OpenCV dependency). Generates device-ready
EMS1 bundles compatible with both ``projects/roster_showcase`` and
``projects/xiaozhi_dafeiyu`` on ESP32-S31 Mosaico:
  - Layer 0 defaults to ``idle`` (mouth_open = 0, natural blink & breath)
  - 12 standard clips (idle, speak, listen, wave, happy, shy, think, surprise,
    sad, nod, shake, sleepy)
  - Full _portrait_face channels (mouth_smile, mouth_round, blush, eye_smile +
    happy_blink, head_y, roll, yaw, body_lean, squash, press_react=0)
  - Calibrated pointer pivot & pointer_radius=180 for touch & BMI270 2.5D parallax
"""
from __future__ import annotations

import argparse
import atexit
import base64
import functools
import hashlib
import io
import json
import math
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import wave
import zipfile
from xml.etree import ElementTree as ET

import numpy as np
from PIL import Image, ImageDraw, ImageOps

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
TOOLS = ROOT / 'tools'
for p in (str(HERE), str(TOOLS)):
    if p not in sys.path:
        sys.path.insert(0, p)

from compile_scene import compile_scene_ems1
import recipe
from portrait_art import add_drawables, limit_portrait_mouth, portrait_mouth_gain, skin_patch

VERSION = 8
STAGE_SIZE = 480
MAX_IMAGE_DIM = 4096
MAX_IMAGE_PIXELS = 16_777_216
PROJECTS = HERE / 'workspace' / 'projects'
FRAME_BIN = Path(os.environ.get('QUICK_FACE_FRAME_BIN', str(HERE / 'build' / 'rig_frame')))
VALID_ID = re.compile(r'^[0-9a-f]{12}$')

PUBLIC_CLIPS = (
    'idle', 'speak', 'listen', 'wave', 'happy', 'wink', 'sparkle', 'shy',
    'think', 'surprise', 'angry', 'sad', 'cry', 'nod', 'shake', 'sleepy',
)

_WRITE_LOCK = threading.Lock()


def _atomic_write_bytes(path: Path, data: bytes) -> None:
    tmp = path.with_name(f'.{path.name}.tmp.{os.getpid()}.{threading.get_ident()}')
    try:
        tmp.write_bytes(data)
        tmp.replace(path)
    except Exception:
        tmp.unlink(missing_ok=True)
        raise


def open_rgba_image(source) -> Image.Image:
    """Open an image file/stream with EXIF orientation normalization and pixel-count guard."""
    prev_max = Image.MAX_IMAGE_PIXELS
    Image.MAX_IMAGE_PIXELS = MAX_IMAGE_PIXELS
    try:
        with Image.open(source) as loaded:
            w, h = loaded.size
            if w <= 0 or h <= 0 or w > MAX_IMAGE_DIM or h > MAX_IMAGE_DIM or w * h > MAX_IMAGE_PIXELS:
                raise ValueError(
                    f'image dimensions {w}x{h} exceed limit ({MAX_IMAGE_DIM}px / {MAX_IMAGE_PIXELS:,} px)'
                )
            transposed = ImageOps.exif_transpose(loaded)
            return transposed.convert('RGBA')
    except Image.DecompressionBombError as exc:
        raise ValueError('image exceeds maximum pixel count') from exc
    finally:
        Image.MAX_IMAGE_PIXELS = prev_max


# ---------------------------------------------------------------------------
# Procedural preview audio (royalty-free synthesized vowel envelope, ~2.2 s)
# ---------------------------------------------------------------------------

@functools.lru_cache(maxsize=1)
def demo_line_wav() -> bytes:
    """Synthesize a clean 2.2 s 16 kHz mono WAV with speech-like amplitude bursts."""
    sr = 16000
    dur = 2.2
    n = int(sr * dur)
    t = np.arange(n, dtype=np.float32) / sr

    # Syllable-like envelope bursts so lip-sync preview opens and closes naturally.
    bursts = [
        (0.18, 0.24, 0.85, 220.0),
        (0.48, 0.22, 0.70, 255.0),
        (0.76, 0.30, 0.95, 235.0),
        (1.22, 0.20, 0.65, 260.0),
        (1.48, 0.26, 0.90, 240.0),
        (1.80, 0.22, 0.60, 210.0),
    ]
    env = np.zeros(n, dtype=np.float32)
    sig = np.zeros(n, dtype=np.float32)
    for start, width, amp, f0 in bursts:
        mask = (t >= start) & (t <= start + width)
        local = np.clip((t[mask] - start) / width, 0.0, 1.0)
        win = np.maximum(0.0, np.sin(np.pi * local)) ** 1.4
        env[mask] = np.maximum(env[mask], amp * win)
        # Soft harmonic tone (warm marimba/formant-like timbre, never harsh).
        tone = (
            0.55 * np.sin(2.0 * np.pi * f0 * t[mask])
            + 0.28 * np.sin(2.0 * np.pi * (f0 * 2.0) * t[mask])
            + 0.14 * np.sin(2.0 * np.pi * (f0 * 3.0) * t[mask])
        )
        sig[mask] += amp * win * tone

    pcm = np.clip(sig * 0.32 * 32767.0, -32767, 32767).astype('<i2')
    buf = io.BytesIO()
    with wave.open(buf, 'wb') as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(sr)
        wf.writeframes(pcm.tobytes())
    return buf.getvalue()


@functools.lru_cache(maxsize=1)
def demo_line_levels() -> list[float]:
    """Return 40 ms RMS talk levels in [0, 1] matching ``demo_line_wav()``."""
    with wave.open(io.BytesIO(demo_line_wav()), 'rb') as wf:
        sr = wf.getframerate()
        raw = wf.readframes(wf.getnframes())
    samples = np.frombuffer(raw, dtype='<i2').astype(np.float32) / 32768.0
    step = max(1, round(sr * 0.04))
    rms = [
        float(np.sqrt(np.mean(samples[i:i + step] ** 2)))
        for i in range(0, len(samples), step)
    ]
    peak = max(rms) if rms else 1.0
    return [
        round(max(0.0, min(1.0, (v / max(1e-3, peak) - 0.04) / 0.72)), 3)
        for v in rms
    ]


# ---------------------------------------------------------------------------
# Image preprocessing & pure-NumPy face/eye/mouth detection
# ---------------------------------------------------------------------------

def is_bust_portrait(image: Image.Image) -> bool:
    """Return True when the portrait reaches the bottom edge like a cropped half-body bust."""
    arr = np.asarray(image.convert('RGBA'))
    h, w = arr.shape[:2]
    if h < 4 or w < 4:
        return False
    fg = arr[:, :, 3] >= 128
    xs = np.where(fg.any(axis=0))[0]
    if xs.size == 0:
        return False
    fg_w = max(1, int(xs[-1] - xs[0] + 1))
    bot_cols = int(fg[-2:, :].any(axis=0).sum())
    return (bot_cols / fg_w) >= 0.25


def fit_stage(image: Image.Image) -> Image.Image:
    """Contain ``image`` into a 480x480 transparent RGBA stage without cropping.

    Bottom-cropped half-body busts are anchored flush to the bottom edge so their
    cut edge never floats mid-screen; full-body/floating sprites stay vertically centered.
    """
    rgba = image.convert('RGBA')
    w, h = rgba.size
    if w == STAGE_SIZE and h == STAGE_SIZE:
        return rgba
    bust = is_bust_portrait(rgba)
    scale = min(1.0, STAGE_SIZE / max(1, w), STAGE_SIZE / max(1, h))
    nw, nh = max(1, round(w * scale)), max(1, round(h * scale))
    resized = rgba.resize((nw, nh), Image.Resampling.LANCZOS) if (nw, nh) != (w, h) else rgba
    canvas = Image.new('RGBA', (STAGE_SIZE, STAGE_SIZE), (0, 0, 0, 0))
    paste_x = (STAGE_SIZE - nw) // 2
    paste_y = (STAGE_SIZE - nh) if bust else (STAGE_SIZE - nh) // 2
    canvas.paste(resized, (paste_x, paste_y))
    return canvas


def _box_sum(integral: np.ndarray, y0: np.ndarray, x0: np.ndarray, h: int, w: int) -> np.ndarray:
    """Evaluate sum of h×w rectangles starting at (y0, x0) using a padded 2D integral image."""
    return (
        integral[y0 + h, x0 + w]
        - integral[y0, x0 + w]
        - integral[y0 + h, x0]
        + integral[y0, x0]
    )


def large_eye_pair(image: Image.Image) -> list[list[float]] | None:
    """Pure-NumPy fallback detector for stylized / anime / illustration front portraits.

    Finds a symmetric pair of dark eye regions horizontally aligned in the upper-middle
    foreground of ``image`` and estimates ``[left_eye, right_eye, mouth]``. Returns ``None``
    when no reliable eye pair exists (triggering the 3-point manual click UI).
    """
    rgba = np.asarray(fit_stage(image))
    alpha = rgba[:, :, 3]
    fg = alpha >= 128
    ys, xs = np.where(fg)
    if len(ys) < 400:
        return None
    top, bot = int(ys.min()), int(ys.max())
    left, right = int(xs.min()), int(xs.max())
    fw, fh = right - left + 1, bot - top + 1
    if fw < 36 or fh < 40:
        return None

    # Composite foreground over neutral light gray for stable luminance on transparent edges.
    a_f = (alpha.astype(np.float32) / 255.0)[:, :, None]
    rgb = rgba[:, :, :3].astype(np.float32) * a_f + 235.0 * (1.0 - a_f)
    gray = 0.299 * rgb[:, :, 0] + 0.587 * rgb[:, :, 1] + 0.114 * rgb[:, :, 2]

    # Search the head band (top 10%..55% of foreground height).
    y_lo = max(4, top + int(fh * 0.10))
    y_hi = min(STAGE_SIZE - 12, top + int(fh * 0.58))
    x_lo = max(4, left + int(fw * 0.12))
    x_hi = min(STAGE_SIZE - 12, right - int(fw * 0.12))
    if y_hi - y_lo < 20 or x_hi - x_lo < 28:
        return None

    roi = gray[y_lo:y_hi, x_lo:x_hi]
    roi_fg = fg[y_lo:y_hi, x_lo:x_hi]
    if float(roi.std()) < 8.0:
        return None

    # 2D integral image of luminance and foreground coverage.
    integ = np.pad(roi, ((1, 0), (1, 0)), mode='constant').cumsum(axis=0).cumsum(axis=1)
    fg_int = np.pad(roi_fg.astype(np.float32), ((1, 0), (1, 0)), mode='constant').cumsum(axis=0).cumsum(axis=1)
    rh, rw = roi.shape

    best_score = 0.0
    best_pair: tuple[tuple[float, float], tuple[float, float]] | None = None

    # Sweep eye patch sizes appropriate for 480x480 portraits.
    for ew in (14, 20, 28, 36):
        eh = max(8, round(ew * 0.58))
        pad_y = max(4, eh // 2)
        total_h = eh + 2 * pad_y
        if total_h >= rh or ew >= rw:
            continue
        yy = np.arange(0, rh - total_h, dtype=np.int32)[:, None]
        xx = np.arange(0, rw - ew, dtype=np.int32)[None, :]

        above = _box_sum(integ, yy, xx, pad_y, ew) / (pad_y * ew)
        mid = _box_sum(integ, yy + pad_y, xx, eh, ew) / (eh * ew)
        below = _box_sum(integ, yy + pad_y + eh, xx, pad_y, ew) / (pad_y * ew)
        cov = _box_sum(fg_int, yy + pad_y, xx, eh, ew) / (eh * ew)

        # Eye candidates are significantly darker than surrounding skin/forehead & lower cheek.
        contrast = np.minimum(above - mid, below - mid)
        score_map = np.where((cov > 0.85) & (mid < 175.0) & (contrast > 18.0), contrast, 0.0)
        if float(score_map.max()) <= 0.0:
            continue

        # Look for symmetric left/right peaks on similar rows.
        cy_candidates = np.argsort(score_map.max(axis=1))[::-1][:10]
        for r_idx in cy_candidates:
            row = score_map[r_idx]
            if row.max() <= 0.0:
                continue
            mid_x = rw // 2
            l_half = row[:max(1, mid_x - ew // 3)]
            r_start = min(row.shape[0] - 1, mid_x + ew // 3)
            r_half = row[r_start:]
            if l_half.size == 0 or r_half.size == 0:
                continue
            lx_idx = int(np.argmax(l_half))
            rx_idx = r_start + int(np.argmax(r_half))
            if l_half[lx_idx] <= 18.0 or r_half[rx_idx - r_start] <= 18.0:
                continue

            lx = x_lo + lx_idx + ew * 0.5
            rx = x_lo + rx_idx + ew * 0.5
            ey = y_lo + r_idx + pad_y + eh * 0.5
            span = rx - lx
            if span < max(24.0, ew * 1.4) or span > min(210.0, fw * 0.72):
                continue
            # Require reasonable symmetry around the horizontal center of the head band.
            center_off = abs((lx + rx) * 0.5 - (x_lo + x_hi) * 0.5) / max(1.0, rw)
            if center_off > 0.22:
                continue
            pair_score = float(min(l_half[lx_idx], r_half[rx_idx - r_start])) * (1.0 - center_off)
            if pair_score > best_score:
                best_score = pair_score
                best_pair = ((lx, ey), (rx, ey))

    if best_pair is None or best_score < 22.0:
        return None

    (lx, ly), (rx, ry) = best_pair
    span = rx - lx
    mx = (lx + rx) * 0.5
    my = min(STAGE_SIZE - 16.0, (ly + ry) * 0.5 + span * 0.68)
    return refine_lip(image, [[round(lx, 1), round(ly, 1)], [round(rx, 1), round(ry, 1)], [round(mx, 1), round(my, 1)]])


def refine_lip(image: Image.Image, anchors: list[list[float]], *, tight: bool = False) -> list[list[float]]:
    """Snap the mouth Y coordinate onto the strongest horizontal lip line near ``anchors[2]``."""
    pts = validate_anchors(anchors)
    lx, ly = pts[0]
    rx, ry = pts[1]
    mx, my = pts[2]
    span = max(12.0, math.hypot(rx - lx, ry - ly))

    arr = np.asarray(image.convert('RGBA'))
    half_w = max(5, min(28, round(span * 0.20)))
    x0 = max(0, round(mx) - half_w)
    x1 = min(STAGE_SIZE - 1, round(mx) + half_w)
    if tight:
        # Tight window for MediaPipe landmarks so chibi / stylized faces are never pushed to chin.
        dy = max(4, round(span * 0.10))
        y0 = max(round(max(ly, ry)) + 2, round(my - dy))
        y1 = min(STAGE_SIZE - 4, round(my + dy))
    else:
        y0 = max(round(max(ly, ry)) + max(4, round(span * 0.14)), round(my - span * 0.20))
        y1 = min(STAGE_SIZE - 4, round(my + span * 0.20))
    if x1 <= x0 + 2 or y1 <= y0 + 2:
        return pts

    strip = arr[y0:y1 + 1, x0:x1 + 1]
    opaque = strip[:, :, 3] >= 128
    luma = (
        0.299 * strip[:, :, 0].astype(np.float32)
        + 0.587 * strip[:, :, 1].astype(np.float32)
        + 0.114 * strip[:, :, 2].astype(np.float32)
    )
    row_scores = np.full(y1 - y0 + 1, 255.0, dtype=np.float32)
    for idx in range(y1 - y0 + 1):
        valid = luma[idx, opaque[idx]]
        if valid.size >= max(3, (x1 - x0 + 1) // 3):
            row_scores[idx] = float(np.percentile(valid, 25))

    baseline = float(np.median(row_scores))
    best_idx = int(np.argmin(row_scores))
    if baseline - float(row_scores[best_idx]) >= 10.0:
        pts[2][1] = float(y0 + best_idx)
    return pts


def _validate_protect(protect) -> list[list[int] | None]:
    if protect is None:
        return [None, None]
    if not isinstance(protect, (list, tuple)) or len(protect) != 2:
        raise ValueError('protect must be a 2-element list of [x0, y0, x1, y1] or null')
    out: list[list[int] | None] = []
    for item in protect:
        if item is None:
            out.append(None)
            continue
        if not isinstance(item, (list, tuple)) or len(item) != 4:
            raise ValueError(f'invalid protect rectangle: {item!r}')
        try:
            x0, y0, x1, y1 = [int(round(float(v))) for v in item]
        except (TypeError, ValueError) as exc:
            raise ValueError(f'invalid protect coordinates: {item!r}') from exc
        if not (0 <= x0 <= x1 < STAGE_SIZE and 0 <= y0 <= y1 < STAGE_SIZE):
            raise ValueError(f'protect rectangle out of bounds: {item!r}')
        out.append([x0, y0, x1, y1])
    return out


def validate_anchors(anchors: list[list[float]]) -> list[list[float]]:
    if not isinstance(anchors, (list, tuple)) or len(anchors) != 3:
        raise ValueError('anchors must contain 3 [x, y] points: left_eye, right_eye, mouth')
    pts: list[list[float]] = []
    for p in anchors:
        if not isinstance(p, (list, tuple)) or len(p) != 2:
            raise ValueError('each anchor must be [x, y]')
        try:
            x, y = float(p[0]), float(p[1])
        except (TypeError, ValueError) as exc:
            raise ValueError(f'non-numeric anchor: {p!r}') from exc
        if not (math.isfinite(x) and math.isfinite(y) and 0 <= x < STAGE_SIZE and 0 <= y < STAGE_SIZE):
            raise ValueError(f'anchor out of bounds: {[x, y]}')
        pts.append([round(x, 2), round(y, 2)])
    # Ensure left eye is to the left of right eye.
    if pts[0][0] > pts[1][0]:
        pts[0], pts[1] = pts[1], pts[0]
    span = pts[1][0] - pts[0][0]
    if span < 8.0 or span > 260.0:
        raise ValueError(f'eye span {span:.1f}px out of supported range [8, 260]')
    if pts[2][1] <= min(pts[0][1], pts[1][1]):
        raise ValueError('mouth anchor must be below eyes')
    return pts


# ---------------------------------------------------------------------------
# Eye blink / happy-blink / mouth / head-body layering
# ---------------------------------------------------------------------------

def default_eye_boxes(points: list[list[float]]) -> list[list[int]]:
    span = max(12.0, math.hypot(points[1][0] - points[0][0], points[1][1] - points[0][1]))
    rx = max(6, min(42, round(span * 0.25)))
    ry = max(5, min(34, round(span * 0.19)))
    boxes: list[list[int]] = []
    for ex, ey in (points[0], points[1]):
        x0 = max(0, round(ex) - rx)
        y0 = max(0, round(ey) - ry)
        x1 = min(STAGE_SIZE - 1, round(ex) + rx)
        y1 = min(STAGE_SIZE - 1, round(ey) + ry)
        boxes.append([x0, y0, x1, y1])
    return boxes


def refined_patch(base_patch: Image.Image, retouch: dict | None, slot: str) -> Image.Image:
    """Apply an optional user-supplied PNG retouch overlay onto ``base_patch``.

    Preserves the alpha envelope of ``base_patch`` where the retouch image is opaque
    and keeps ``base_patch`` where the retouch image is transparent.
    """
    if not retouch or not retouch.get(slot):
        return base_patch
    raw = base64.b64decode(retouch[slot])
    with Image.open(io.BytesIO(raw)) as loaded:
        overlay = loaded.convert('RGBA')
    if overlay.size != base_patch.size:
        raise ValueError(f'retouch patch for slot {slot!r} size {overlay.size} != expected {base_patch.size}')
    base_arr = np.asarray(base_patch).copy()
    ov_arr = np.asarray(overlay)
    ov_alpha = ov_arr[:, :, 3]
    mask = ov_alpha > 0
    if np.any(mask):
        w = (ov_alpha[mask].astype(np.float32) / 255.0)[:, None]
        blended = ov_arr[mask, :3].astype(np.float32) * w + base_arr[mask, :3].astype(np.float32) * (1.0 - w)
        base_arr[mask, :3] = np.clip(blended, 0, 255).astype(np.uint8)
    return Image.fromarray(base_arr, 'RGBA')


def _validate_strokes(strokes: list | None) -> list[list[tuple[int, int]]]:
    cleaned: list[list[tuple[int, int]]] = []
    if not strokes:
        return cleaned
    for stroke in strokes:
        if not isinstance(stroke, (list, tuple)) or not stroke:
            raise ValueError('empty stroke')
        pts: list[tuple[int, int]] = []
        for p in stroke:
            if not isinstance(p, (list, tuple)) or len(p) != 2:
                raise ValueError('invalid stroke point')
            x, y = int(round(float(p[0]))), int(round(float(p[1])))
            if not (0 <= x < STAGE_SIZE and 0 <= y < STAGE_SIZE):
                raise ValueError(f'stroke point out of bounds: {(x, y)}')
            pts.append((x, y))
        cleaned.append(pts)
    return cleaned


def _patches_per_eye(
    image: Image.Image,
    points: list[list[float]],
    *,
    boxes: list[list[int]] | None = None,
    protect: list[list[int] | None] | None = None,
    strokes: list | None = None,
    retouch: dict | None = None,
    smile: bool = False,
    lid=None,
) -> tuple[Image.Image, list[Image.Image], list[list[int]]]:
    """Synthesize combined + per-eye 480x480 RGBA blink overlays and eye boxes.

    Splitting left and right eyes into separate layers prevents EMS1 from packing
    the wide transparent nose bridge between the two eyes into RGB565A8 RAM.
    """
    eye_boxes = [list(map(int, b)) for b in (boxes or default_eye_boxes(points))]
    if len(eye_boxes) != 2:
        raise ValueError('boxes must have 2 entries')
    for b in eye_boxes:
        if len(b) != 4 or b[0] < 0 or b[1] < 0 or b[2] >= STAGE_SIZE or b[3] >= STAGE_SIZE or b[2] <= b[0] or b[3] <= b[1]:
            raise ValueError(f'invalid eye box: {b}')

    clean_strokes = _validate_strokes(strokes)

    # Build global hair-protection mask from strokes + protect rectangles.
    prot_mask_img = Image.new('L', (STAGE_SIZE, STAGE_SIZE), 0)
    draw = ImageDraw.Draw(prot_mask_img)
    if protect:
        for rect in protect:
            if rect is not None:
                rx0, ry0, rx1, ry1 = [int(v) for v in rect]
                draw.rectangle((rx0, ry0, rx1, ry1), fill=255)
    for pts in clean_strokes:
        if len(pts) == 1:
            x, y = pts[0]
            draw.ellipse((x - 2, y - 2, x + 2, y + 2), fill=255)
        else:
            draw.line(pts, fill=255, width=5, joint='curve')
    prot_mask = np.asarray(prot_mask_img) > 0

    layer = Image.new('RGBA', (STAGE_SIZE, STAGE_SIZE), (0, 0, 0, 0))
    per_eye: list[Image.Image] = []
    any_opaque = False
    for idx, box in enumerate(eye_boxes):
        x0, y0, x1, y1 = box
        patch = skin_patch(image, (x0, y0, x1, y1), eye=True, smile=smile, lid=lid)
        if not smile:
            patch = refined_patch(patch, retouch, str(idx))
        arr = np.asarray(patch).copy()
        local_prot = prot_mask[y0:y1 + 1, x0:x1 + 1]
        arr[local_prot, 3] = 0
        arr[arr[:, :, 3] == 0, :3] = 0
        if int((arr[:, :, 3] > 0).sum()) > 0:
            any_opaque = True
        patch_img = Image.fromarray(arr, 'RGBA')
        eye_canvas = Image.new('RGBA', (STAGE_SIZE, STAGE_SIZE), (0, 0, 0, 0))
        eye_canvas.paste(patch_img, (x0, y0))
        per_eye.append(eye_canvas)
        layer.paste(patch_img, (x0, y0))

    if not any_opaque:
        raise ValueError('all eye blink pixels were masked out; leave at least one visible eye')
    return layer, per_eye, eye_boxes


def patches(
    image: Image.Image,
    points: list[list[float]],
    *,
    boxes: list[list[int]] | None = None,
    protect: list[list[int] | None] | None = None,
    strokes: list | None = None,
    retouch: dict | None = None,
    smile: bool = False,
) -> tuple[Image.Image, list[list[int]]]:
    """Synthesize a 480x480 RGBA eye blink (or happy_blink) overlay + eye boxes."""
    layer, _, eye_boxes = _patches_per_eye(
        image, points, boxes=boxes, protect=protect, strokes=strokes, retouch=retouch, smile=smile
    )
    return layer, eye_boxes


def _dilate3x3(mask: np.ndarray, iterations: int = 1) -> np.ndarray:
    """Pure-NumPy 3x3 binary dilation (replaces cv2.dilate)."""
    out = mask.astype(bool)
    for _ in range(iterations):
        p = np.pad(out, 1, mode='constant', constant_values=False)
        out = (
            p[:-2, :-2] | p[:-2, 1:-1] | p[:-2, 2:]
            | p[1:-1, :-2] | p[1:-1, 1:-1] | p[1:-1, 2:]
            | p[2:, :-2] | p[2:, 1:-1] | p[2:, 2:]
        )
    return out


def portrait_layers(
    image: Image.Image,
    mouth: list[float],
    eye_span: float,
    *,
    retouch: dict | None = None,
    lid=None,
) -> tuple[Image.Image, Image.Image, Image.Image, list[int]]:
    """Split a 480x480 portrait into ``(body, head, mouth_rest, mouth_box)``.

    The mouth region on ``head`` is filled with a smooth skin patch so the runtime
    vector mouth can open cleanly when talking; ``mouth_rest`` preserves the artist's
    original drawn mouth pixels when idle.
    """
    rgba = fit_stage(image)
    arr = np.asarray(rgba)
    mx, my = float(mouth[0]), float(mouth[1])

    # Mouth bounding box scaled to eye span.
    mw = max(7, min(36, round(eye_span * 0.28)))
    mh = max(5, min(26, round(eye_span * 0.19)))
    bx0 = max(0, round(mx) - mw)
    by0 = max(0, round(my) - mh)
    bx1 = min(STAGE_SIZE - 1, round(mx) + mw)
    by1 = min(STAGE_SIZE - 1, round(my) + mh)
    mouth_box = [bx0, by0, bx1, by1]

    # Cut head vs body along a soft curved neck line below the chin.
    # Extrude smooth neck/collar boundary pixels upward by 14px ONLY within the central
    # neck band and interior opaque silhouette so upward head_y/roll never opens a neck gap
    # AND never leaves a stationary double-chin or ghost side-hair copy behind the head.
    neck_y = min(STAGE_SIZE - 12, round(my + max(18.0, eye_span * 0.56)))
    yy, xx = np.mgrid[0:STAGE_SIZE, 0:STAGE_SIZE]
    dx = (xx.astype(np.float32) - mx) / max(36.0, eye_span * 1.45)
    seam_y = neck_y - 10.0 * np.clip(dx * dx, 0.0, 1.5)

    body_mask = yy >= seam_y
    body_arr = arr.copy()
    body_arr[~body_mask] = 0

    neck_half_w = max(18.0, eye_span * 0.85)
    x_lo = max(0, int(math.floor(mx - neck_half_w)))
    x_hi = min(STAGE_SIZE - 1, int(math.ceil(mx + neck_half_w)))
    opaque_interior = arr[:, :, 3] >= 245
    seam_row = np.rint(seam_y[0]).astype(np.int32)
    for col in range(x_lo, x_hi + 1):
        sy = int(seam_row[col])
        if sy <= 0 or sy >= STAGE_SIZE:
            continue
        s_end = min(STAGE_SIZE, sy + 3)
        band_a = arr[sy:s_end, col, 3]
        valid = band_a >= 245
        if not np.any(valid):
            continue
        neck_rgb = np.median(arr[sy:s_end, col, :3][valid], axis=0).astype(np.uint8)
        y_top = max(0, sy - 14)
        fill_mask = opaque_interior[y_top:sy, col]
        if np.any(fill_mask):
            ys_fill = np.flatnonzero(fill_mask) + y_top
            body_arr[ys_fill, col, :3] = neck_rgb
            body_arr[ys_fill, col, 3] = 255
    body_arr[body_arr[:, :, 3] == 0, :3] = 0

    head_arr = arr.copy()
    seam_dist = yy.astype(np.float32) - seam_y
    # Full alpha above seam_y, smooth 4px linear feather below seam_y so head overlaps cleanly.
    head_alpha_scale = np.clip((4.0 - seam_dist) / 4.0, 0.0, 1.0)
    head_arr[:, :, 3] = np.clip(
        head_arr[:, :, 3].astype(np.float32) * head_alpha_scale, 0, 255
    ).astype(np.uint8)
    head_arr[head_arr[:, :, 3] == 0, :3] = 0

    # Extract original mouth pixels into mouth_rest, and fill skin cavity on head.
    mouth_rest_arr = np.zeros_like(arr)
    mouth_rest_arr[by0:by1 + 1, bx0:bx1 + 1] = head_arr[by0:by1 + 1, bx0:bx1 + 1]

    cavity_patch = skin_patch(rgba, (bx0, by0, bx1, by1), eye=False, lid=lid)
    cavity_patch = refined_patch(cavity_patch, retouch, 'mouth')
    head_img = Image.fromarray(head_arr, 'RGBA')
    head_img.alpha_composite(cavity_patch, dest=(bx0, by0))

    # Feather mouth_rest alpha to match the cavity patch so transitions are seamless.
    cav_a = np.asarray(cavity_patch)[:, :, 3]
    mouth_rest_arr[by0:by1 + 1, bx0:bx1 + 1, 3] = np.minimum(
        mouth_rest_arr[by0:by1 + 1, bx0:bx1 + 1, 3], cav_a
    )
    mouth_rest_arr[mouth_rest_arr[:, :, 3] == 0, :3] = 0

    return (
        Image.fromarray(body_arr, 'RGBA'),
        head_img,
        Image.fromarray(mouth_rest_arr, 'RGBA'),
        mouth_box,
    )


# ---------------------------------------------------------------------------
# Standard action clip library (device-compatible with Showcase & XiaoZhi)
# ---------------------------------------------------------------------------

def _tr(channel: str, keys: list[list[float]], interp: str = 'smooth') -> dict:
    return {'channel': channel, 'interpolation': interp, 'keys': keys}


def _standard_actions() -> list[dict]:
    """Build 12 device-standard actions + 1 internal __blink action for thumbnail capture."""
    return [
        # 0: idle — Layer 0 default. mouth_open MUST stay 0 so XiaoZhi idle never moves lips!
        {
            'id': 'idle',
            'duration_ms': 3600,
            'loop': True,
            'tracks': [
                _tr('eye_open', [[0, 1.0], [2650, 1.0], [2740, 0.0], [2840, 1.0], [3600, 1.0]], 'hold'),
                _tr('breath', [[0, 0.0], [1800, 1.0], [3600, 0.0]], 'smooth'),
                _tr('squash', [[0, 0.0], [1800, 0.16], [3600, 0.0]], 'smooth'),
                _tr('head_y', [[0, 0.0], [1800, -1.6], [3600, 0.0]], 'smooth'),
                _tr('roll', [[0, 0.0], [1100, 0.018], [2500, -0.016], [3600, 0.0]], 'smooth'),
                _tr('mouth_open', [[0, 0.0], [3600, 0.0]], 'linear'),
            ],
        },
        # 1: speak — attentive conversational sway; talk_level input drives mouth_open
        {
            'id': 'speak',
            'duration_ms': 2400,
            'loop': True,
            'tracks': [
                _tr('eye_open', [[0, 1.0], [1850, 1.0], [1940, 0.0], [2040, 1.0], [2400, 1.0]], 'hold'),
                _tr('breath', [[0, 0.0], [1200, 1.0], [2400, 0.0]], 'smooth'),
                _tr('head_y', [[0, 0.0], [600, -2.5], [1200, 0.5], [1800, -2.0], [2400, 0.0]], 'smooth'),
                _tr('roll', [[0, 0.0], [700, 0.045], [1600, -0.040], [2400, 0.0]], 'smooth'),
                _tr('mouth_smile', [[0, 0.18], [1200, 0.25], [2400, 0.18]], 'linear'),
                _tr('squash', [[0, 0.0], [600, 0.22], [1200, -0.06], [1800, 0.18], [2400, 0.0]], 'smooth'),
            ],
        },
        # 2: listen — gentle attentive tilt + periodic blink
        {
            'id': 'listen',
            'duration_ms': 2600,
            'loop': True,
            'tracks': [
                _tr('eye_open', [[0, 1.0], [1900, 1.0], [2000, 0.0], [2100, 1.0], [2600, 1.0]], 'hold'),
                _tr('roll', [[0, 0.055], [1300, 0.085], [2600, 0.055]], 'smooth'),
                _tr('head_y', [[0, -1.0], [800, 2.2], [1500, -1.0], [2600, -1.0]], 'smooth'),
                _tr('mouth_smile', [[0, 0.15], [2600, 0.15]], 'linear'),
            ],
        },
        # 3: wave — friendly greeting bounce with playful ':3' cat smile + subtle sparkle
        {
            'id': 'wave',
            'duration_ms': 1600,
            'loop': False,
            'tracks': [
                _tr('eye_open', [[0, 1.0], [1600, 1.0]], 'hold'),
                _tr('roll', [[0, 0.0], [300, -0.075], [700, 0.068], [1100, -0.05], [1600, 0.0]], 'smooth'),
                _tr('body_lean', [[0, 0.0], [300, -0.03], [700, 0.028], [1100, -0.02], [1600, 0.0]], 'smooth'),
                _tr('head_y', [[0, 0.0], [350, -4.0], [800, -1.0], [1200, -3.2], [1600, 0.0]], 'smooth'),
                _tr('mouth_cat', [[0, 0.0], [220, 0.85], [1300, 0.85], [1600, 0.0]], 'linear'),
                _tr('fx_sparkle', [[0, 0.0], [260, 0.48], [1250, 0.48], [1600, 0.0]], 'linear'),
                _tr('blush', [[0, 0.0], [300, 0.48], [1200, 0.48], [1600, 0.0]], 'linear'),
            ],
        },
        # 4: happy — cheerful ^ ^ eyes + blush + bounce
        {
            'id': 'happy',
            'duration_ms': 1800,
            'loop': False,
            'tracks': [
                _tr('eye_open', [[0, 1.0], [1800, 1.0]], 'hold'),
                _tr('eye_smile', [[0, 0.0], [180, 1.0], [1450, 1.0], [1800, 0.0]], 'linear'),
                _tr('mouth_smile', [[0, 0.0], [200, 0.85], [1450, 0.85], [1800, 0.0]], 'linear'),
                _tr('mouth_open', [[0, 0.0], [250, 0.35], [900, 0.42], [1400, 0.25], [1800, 0.0]], 'linear'),
                _tr('blush', [[0, 0.0], [250, 0.78], [1450, 0.78], [1800, 0.0]], 'linear'),
                _tr('head_y', [[0, 0.0], [300, -4.5], [650, -0.8], [1000, -4.0], [1400, -0.8], [1800, 0.0]], 'smooth'),
                _tr('roll', [[0, 0.0], [450, 0.06], [1100, -0.06], [1800, 0.0]], 'smooth'),
                _tr('body_lean', [[0, 0.0], [450, 0.025], [1100, -0.025], [1800, 0.0]], 'smooth'),
            ],
        },
        # 5: wink — cheeky single-eye wink + ':3' cat mouth + open-eye glint
        {
            'id': 'wink',
            'duration_ms': 1800,
            'loop': False,
            'tracks': [
                _tr('eye_open', [[0, 1.0], [1800, 1.0]], 'hold'),
                _tr('wink_r', [[0, 0.0], [180, 1.0], [1350, 1.0], [1800, 0.0]], 'linear'),
                _tr('fx_sparkle', [[0, 0.0], [220, 0.62], [1300, 0.62], [1800, 0.0]], 'linear'),
                _tr('mouth_cat', [[0, 0.0], [200, 0.92], [1400, 0.92], [1800, 0.0]], 'linear'),
                _tr('blush', [[0, 0.0], [250, 0.58], [1350, 0.58], [1800, 0.0]], 'linear'),
                _tr('roll', [[0, 0.0], [280, -0.095], [1300, -0.08], [1800, 0.0]], 'smooth'),
                _tr('body_lean', [[0, 0.0], [280, -0.032], [1300, -0.028], [1800, 0.0]], 'smooth'),
                _tr('head_y', [[0, 0.0], [260, -3.5], [1300, -2.2], [1800, 0.0]], 'smooth'),
            ],
        },
        # 6: sparkle — starry-eyed excitement with twinkling golden eye stars
        {
            'id': 'sparkle',
            'duration_ms': 2000,
            'loop': False,
            'tracks': [
                _tr('eye_open', [[0, 1.0], [2000, 1.0]], 'hold'),
                _tr('fx_sparkle', [[0, 0.0], [180, 1.0], [600, 0.82], [1000, 1.0], [1450, 0.85], [2000, 0.0]], 'smooth'),
                _tr('mouth_smile', [[0, 0.0], [200, 0.90], [1600, 0.90], [2000, 0.0]], 'linear'),
                _tr('mouth_open', [[0, 0.0], [240, 0.34], [1000, 0.40], [1600, 0.22], [2000, 0.0]], 'linear'),
                _tr('blush', [[0, 0.0], [250, 0.48], [1600, 0.48], [2000, 0.0]], 'linear'),
                _tr('head_y', [[0, 0.0], [220, -5.0], [520, -1.5], [880, -4.6], [1350, -1.5], [2000, 0.0]], 'smooth'),
                _tr('squash', [[0, 0.0], [220, -0.35], [520, 0.16], [880, -0.28], [2000, 0.0]], 'smooth'),
                _tr('roll', [[0, 0.0], [450, 0.05], [1200, -0.05], [2000, 0.0]], 'smooth'),
            ],
        },
        # 7: shy — deep bashful blush (with anime /// slashes) + wobbly '~' mouth + head droop
        {
            'id': 'shy',
            'duration_ms': 2200,
            'loop': False,
            'tracks': [
                _tr('eye_open', [[0, 1.0], [2200, 1.0]], 'hold'),
                _tr('blush', [[0, 0.0], [280, 1.0], [1800, 1.0], [2200, 0.0]], 'linear'),
                _tr('eye_smile', [[0, 0.0], [320, 0.88], [1700, 0.88], [2200, 0.0]], 'linear'),
                _tr('mouth_wave', [[0, 0.0], [320, 0.85], [1750, 0.85], [2200, 0.0]], 'linear'),
                _tr('roll', [[0, 0.0], [450, -0.085], [1600, -0.07], [2200, 0.0]], 'smooth'),
                _tr('body_lean', [[0, 0.0], [450, -0.03], [1600, -0.025], [2200, 0.0]], 'smooth'),
                _tr('head_y', [[0, 0.0], [500, 4.8], [1600, 4.2], [2200, 0.0]], 'smooth'),
            ],
        },
        # 8: think — tilted head + slight yaw + curious 'o' mouth
        {
            'id': 'think',
            'duration_ms': 2400,
            'loop': False,
            'tracks': [
                _tr('roll', [[0, 0.0], [400, 0.085], [1800, 0.08], [2400, 0.0]], 'smooth'),
                _tr('body_lean', [[0, 0.0], [450, 0.032], [1800, 0.028], [2400, 0.0]], 'smooth'),
                _tr('yaw', [[0, 0.0], [450, 0.30], [1800, 0.26], [2400, 0.0]], 'smooth'),
                _tr('head_y', [[0, 0.0], [450, -2.5], [1800, -2.0], [2400, 0.0]], 'smooth'),
                _tr('mouth_round', [[0, 0.0], [400, 0.35], [1800, 0.30], [2400, 0.0]], 'linear'),
            ],
        },
        # 9: surprise — startled pop + round "o" mouth
        {
            'id': 'surprise',
            'duration_ms': 1400,
            'loop': False,
            'tracks': [
                _tr('head_y', [[0, 0.0], [160, -5.5], [500, -3.5], [1400, 0.0]], 'smooth'),
                _tr('squash', [[0, 0.0], [160, -0.50], [550, 0.16], [1400, 0.0]], 'smooth'),
                _tr('mouth_round', [[0, 0.0], [140, 0.92], [1000, 0.78], [1400, 0.0]], 'linear'),
            ],
        },
        # 10: angry — red anime forehead anger mark + pouty frown + irritated micro-shake
        {
            'id': 'angry',
            'duration_ms': 1800,
            'loop': False,
            'tracks': [
                _tr('eye_open', [[0, 1.0], [1800, 1.0]], 'hold'),
                _tr('fx_anger', [[0, 0.0], [160, 1.0], [1450, 1.0], [1800, 0.0]], 'linear'),
                _tr('mouth_smile', [[0, 0.0], [160, -0.88], [1450, -0.82], [1800, 0.0]], 'linear'),
                _tr('blush', [[0, 0.0], [200, 0.42], [1450, 0.42], [1800, 0.0]], 'linear'),
                _tr('head_y', [[0, 0.0], [180, 3.5], [1400, 3.0], [1800, 0.0]], 'smooth'),
                _tr('roll', [[0, 0.0], [180, -0.06], [360, 0.055], [540, -0.05], [760, 0.04], [1400, -0.035], [1800, 0.0]], 'smooth'),
                _tr('body_lean', [[0, 0.0], [220, -0.035], [600, 0.03], [1400, -0.02], [1800, 0.0]], 'smooth'),
            ],
        },
        # 11: sad — drooping head + watery eyes + downturned mouth
        {
            'id': 'sad',
            'duration_ms': 2400,
            'loop': False,
            'tracks': [
                _tr('head_y', [[0, 0.0], [500, 6.0], [1800, 5.5], [2400, 0.0]], 'smooth'),
                _tr('roll', [[0, 0.0], [600, -0.07], [1800, -0.055], [2400, 0.0]], 'smooth'),
                _tr('mouth_smile', [[0, 0.0], [350, -0.68], [1850, -0.62], [2400, 0.0]], 'linear'),
                _tr('fx_tears', [[0, 0.0], [350, 0.85], [1850, 0.85], [2400, 0.0]], 'linear'),
                _tr('eye_open', [[0, 1.0], [1200, 0.0], [1360, 1.0], [2400, 1.0]], 'hold'),
            ],
        },
        # 12: cry — brimming glossy tears + quivering '~' mouth + gentle sobbing tremble
        {
            'id': 'cry',
            'duration_ms': 2400,
            'loop': False,
            'tracks': [
                _tr('eye_open', [[0, 1.0], [2400, 1.0]], 'hold'),
                _tr('fx_tears', [[0, 0.0], [240, 1.0], [1950, 1.0], [2400, 0.0]], 'linear'),
                _tr('mouth_wave', [[0, 0.0], [260, 0.95], [1950, 0.95], [2400, 0.0]], 'linear'),
                _tr('blush', [[0, 0.0], [300, 0.38], [1900, 0.38], [2400, 0.0]], 'linear'),
                _tr('head_y', [[0, 0.0], [350, 5.5], [750, 3.2], [1150, 6.2], [1550, 3.8], [1950, 5.5], [2400, 0.0]], 'smooth'),
                _tr('roll', [[0, 0.0], [450, -0.06], [1000, 0.04], [1550, -0.055], [2400, 0.0]], 'smooth'),
            ],
        },
        # 13: nod — crisp double nod
        {
            'id': 'nod',
            'duration_ms': 1200,
            'loop': False,
            'tracks': [
                _tr('head_y', [[0, 0.0], [240, 7.0], [500, -1.2], [760, 6.0], [1200, 0.0]], 'smooth'),
                _tr('mouth_smile', [[0, 0.0], [250, 0.45], [900, 0.45], [1200, 0.0]], 'linear'),
                _tr('mouth_open', [[0, 0.0], [250, 0.08], [900, 0.08], [1200, 0.0]], 'linear'),
            ],
        },
        # 14: shake — left-right head shake
        {
            'id': 'shake',
            'duration_ms': 1400,
            'loop': False,
            'tracks': [
                _tr('yaw', [[0, 0.0], [250, -0.55], [650, 0.55], [1050, -0.40], [1400, 0.0]], 'smooth'),
                _tr('roll', [[0, 0.0], [250, -0.055], [650, 0.055], [1050, -0.04], [1400, 0.0]], 'smooth'),
            ],
        },
        # 15: sleepy — slow heavy eyelids, gentle sway & soft sleepy yawn
        {
            'id': 'sleepy',
            'duration_ms': 3000,
            'loop': True,
            'tracks': [
                _tr('eye_open', [[0, 1.0], [600, 0.0], [1900, 0.0], [2400, 1.0], [3000, 1.0]], 'hold'),
                _tr('head_y', [[0, 0.0], [1400, 6.0], [2200, 1.5], [3000, 0.0]], 'smooth'),
                _tr('roll', [[0, 0.0], [1500, 0.095], [3000, 0.0]], 'smooth'),
                _tr('mouth_round', [[0, 0.0], [900, 0.45], [1700, 0.40], [2300, 0.0], [3000, 0.0]], 'smooth'),
            ],
        },
        # 12: __blink — internal leading-__ clip for closed-eye thumbnail inspection
        {
            'id': '__blink',
            'duration_ms': 400,
            'loop': True,
            'tracks': [
                _tr('eye_open', [[0, 0.0], [400, 0.0]], 'hold'),
            ],
        },
    ]


# ---------------------------------------------------------------------------
# Scene assembly, EMS1 compilation & native rendering
# ---------------------------------------------------------------------------

def _write_scene_bundle(
    dest: Path,
    stage_img: Image.Image,
    points: list[list[float]],
    name: str,
    body_img: Image.Image,
    head_img: Image.Image,
    mouth_rest_img: Image.Image,
    blink_eyes: list[Image.Image],
    happy_blink_eyes: list[Image.Image],
    cfg: dict,
) -> bytes:
    lx, ly = points[0]
    rx, ry = points[1]
    mx, my = points[2]
    eye_span = max(12.0, math.hypot(rx - lx, ry - ly))
    eyes_y = 0.5 * (ly + ry)
    mouth_half_w = max(4.0, min(28.0, eye_span * 0.20))

    cheek_y = round(eyes_y + 0.58 * (my - eyes_y), 2)
    cheeks = [
        [round(lx - 0.14 * eye_span, 2), cheek_y],
        [round(rx + 0.14 * eye_span, 2), cheek_y],
    ]
    blush_rx = round(max(6.0, eye_span * 0.20), 2)
    blush_ry = round(max(3.5, eye_span * 0.11), 2)
    eye_half_w = round(max(5.0, eye_span * 0.22), 2)

    bbox = stage_img.getbbox() or (0, 0, STAGE_SIZE, STAGE_SIZE)
    neck_y = min(STAGE_SIZE - 12, round(my + max(18.0, eye_span * 0.56)))

    art = ET.Element('svg', xmlns='http://www.w3.org/2000/svg', viewBox=f'0 0 {STAGE_SIZE} {STAGE_SIZE}')
    nodes: list[dict] = [
        {'id': 'stage', 'pivot': [STAGE_SIZE // 2, bbox[3]]},
        {'id': 'portrait_torso', 'parent': 'stage', 'pivot': [round(mx), bbox[3]]},
        {'id': 'portrait_head', 'parent': 'portrait_torso', 'pivot': [round(mx), neck_y]},
    ]
    groups: list[dict] = []

    drawable_specs: list[tuple[str, Image.Image, str]] = [
        ('body', body_img, 'portrait_torso'),
        ('head_paint', head_img, 'portrait_head'),
        ('mouth_rest', mouth_rest_img, 'portrait_head'),
        ('blink_l', blink_eyes[0], 'portrait_head'),
        ('blink_r', blink_eyes[1], 'portrait_head'),
        ('happy_blink_l', happy_blink_eyes[0], 'portrait_head'),
        ('happy_blink_r', happy_blink_eyes[1], 'portrait_head'),
    ]

    for label, frame, parent in drawable_specs:
        if not frame.getbbox():
            continue
        nodes.append({'id': label, 'part': label, 'parent': parent})
        add_drawables(art, dest, nodes, label, frame)
        if label.startswith('blink_'):
            for n in nodes:
                if n.get('part') == label or n.get('parent') == label:
                    groups.append({'channel': 'eye_open', 'threshold': 0.45, 'below': n['part'], 'at_or_above': None})
        elif label.startswith('happy_blink_'):
            for n in nodes:
                if n.get('part') == label or n.get('parent') == label:
                    groups.append({'channel': 'eye_smile', 'threshold': 0.45, 'below': None, 'at_or_above': n['part']})

    ET.ElementTree(art).write(dest / 'front.svg')

    channel_specs = [
        {'id': 'eye_open', 'range': [0.0, 1.0], 'default': 1.0},
        {'id': 'eye_smile', 'range': [0.0, 1.0], 'default': 0.0},
        {'id': 'wink_r', 'range': [0.0, 1.0], 'default': 0.0},
        {'id': 'mouth_open', 'range': [0.0, 1.0], 'default': 0.0},
        {'id': 'mouth_smile', 'range': [-1.0, 1.0], 'default': 0.0},
        {'id': 'mouth_round', 'range': [0.0, 1.0], 'default': 0.0},
        {'id': 'mouth_cat', 'range': [0.0, 1.0], 'default': 0.0},
        {'id': 'mouth_wave', 'range': [0.0, 1.0], 'default': 0.0},
        {'id': 'blush', 'range': [0.0, 1.0], 'default': 0.0},
        {'id': 'fx_sparkle', 'range': [0.0, 1.0], 'default': 0.0},
        {'id': 'fx_tears', 'range': [0.0, 1.0], 'default': 0.0},
        {'id': 'fx_anger', 'range': [0.0, 1.0], 'default': 0.0},
        {'id': 'head_y', 'range': [-18.0, 18.0], 'default': 0.0},
        {'id': 'roll', 'range': [-0.35, 0.35], 'default': 0.0},
        {'id': 'yaw', 'range': [-1.0, 1.0], 'default': 0.0},
        {'id': 'body_lean', 'range': [-0.25, 0.25], 'default': 0.0},
        {'id': 'squash', 'range': [-1.0, 1.0], 'default': 0.0},
        {'id': 'breath', 'range': [0.0, 1.0], 'default': 0.0},
        {'id': 'press_react', 'range': [0.0, 1.0], 'default': 0.0},
    ]
    all_channel_ids = [c['id'] for c in channel_specs]

    scene = {
        'schema': 'motion.scene/1',
        'id': 'quick_face',
        'name': name,
        'views': {'0': {'svg': 'front.svg'}},
        'pointer': {
            'pivot': [round(mx, 1), round(0.5 * (eyes_y + my), 1)],
            'extent': [180, 180],
        },
        'nodes': nodes,
        'node_bindings': [
            {'node': 'stage', 'attr': 'sy', 'channel': 'breath', 'scale': 0.005, 'bias': 1.0},
        ],
        'portrait_mouth': {
            'torso': 'portrait_torso',
            'head': 'portrait_head',
            'center': [round(mx, 2), round(my, 2)],
            'half_width': round(mouth_half_w, 2),
            'eye_centers': [[round(lx, 2), round(ly, 2)], [round(rx, 2), round(ry, 2)]],
            'cheeks': cheeks,
            'blush_rx': blush_rx,
            'blush_ry': blush_ry,
            'eye_half_w': eye_half_w,
            'pointer_radius': 180,
            'tilt_look_gain': 0.85,
            'head_yaw_sx_loss': 0.04,
            'eye_yaw_px': 4.5,
        },
        'inputs': [
            {'id': 'talk_level', 'range': [0.0, 1.0], 'default': 0.0},
        ],
        'channels': channel_specs,
        'bindings': [
            {'input': 'talk_level', 'channel': 'mouth_open', 'scale': 1.0},
            {'input': 'talk_level', 'channel': 'squash', 'scale': 0.5},
        ],
        'layers': [
            {'id': 'base', 'channels': all_channel_ids, 'action': 'idle'},
            {'id': 'speech', 'channels': ['mouth_open', 'squash'], 'driver': 'talk_level', 'mode': 'add', 'priority': 1},
        ],
        'actions': _standard_actions(),
        'exclusive_groups': groups,
    }
    limit_portrait_mouth(scene, portrait_mouth_gain(eye_span))

    recipe.apply_motion(scene, cfg)
    scene_path = dest / 'avatar.scene.json'
    scene_path.write_text(json.dumps(scene, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    ems1_bytes, _ = compile_scene_ems1(scene_path, all_views=True)
    (dest / 'front.ems1').write_bytes(ems1_bytes)
    return ems1_bytes


def _rgb565_to_png(raw: bytes) -> bytes:
    px = np.frombuffer(raw, dtype='<u2').reshape((STAGE_SIZE, STAGE_SIZE))
    r = ((px >> 11) & 0x1F) * 255 // 31
    g = ((px >> 5) & 0x3F) * 255 // 63
    b = (px & 0x1F) * 255 // 31
    rgb = np.stack([r, g, b], axis=-1).astype(np.uint8)
    buf = io.BytesIO()
    Image.fromarray(rgb, 'RGB').save(buf, format='PNG', optimize=False)
    return buf.getvalue()


def _clip_index(clip_name: str | int) -> int:
    if isinstance(clip_name, int):
        return clip_name
    for idx, c in enumerate(_standard_actions()):
        if c['id'] == clip_name:
            return idx
    return 0


class _LiveFramePool:
    """Thread-safe persistent ``rig_frame ... live`` session pool for smooth Web preview."""

    def __init__(self, max_workers: int = 2):
        self._lock = threading.Lock()
        self._max = max_workers
        self._workers: dict[str, dict] = {}
        atexit.register(self.close_all)

    def _stop_entry(self, entry: dict | None) -> None:
        if not entry:
            return
        proc = entry.get('proc')
        if proc is None:
            return
        try:
            if proc.stdin and not proc.stdin.closed:
                proc.stdin.close()
        except Exception:
            pass
        try:
            proc.wait(timeout=1.5)
        except Exception:
            proc.kill()
            proc.wait(timeout=1.5)
        for stream in (proc.stdout, proc.stderr):
            try:
                if stream and not stream.closed:
                    stream.close()
            except Exception:
                pass

    def close_all(self) -> None:
        with self._lock:
            for entry in self._workers.values():
                self._stop_entry(entry)
            self._workers.clear()

    def invalidate(self, ems1_path: Path) -> None:
        key = str(ems1_path.resolve())
        with self._lock:
            entry = self._workers.pop(key, None)
            self._stop_entry(entry)

    def render(
        self,
        ems1_path: Path,
        *,
        clip: str | int = 'idle',
        dt_ms: int = 40,
        talk: float = 0.0,
        pointer: tuple[float, float, bool] | None = None,
    ) -> bytes:
        if not FRAME_BIN.is_file():
            raise RuntimeError(f'Native frame renderer not found at {FRAME_BIN}')
        key = str(ems1_path.resolve())
        mtime_ns = ems1_path.stat().st_mtime_ns
        c_idx = _clip_index(clip)
        px, py, pressed = pointer if pointer is not None else (240.0, 240.0, False)
        step = max(1, min(500, int(dt_ms)))
        t_val = max(0.0, min(1.0, float(talk)))
        line = f'{px:.1f} {py:.1f} {1 if pressed else 0} {t_val:.4f} {step} {c_idx}\n'.encode('ascii')
        expected = STAGE_SIZE * STAGE_SIZE * 2

        with self._lock:
            entry = self._workers.get(key)
            if entry is not None and (entry['mtime_ns'] != mtime_ns or entry['proc'].poll() is not None):
                self._stop_entry(self._workers.pop(key, None))
                entry = None
            if entry is None:
                while len(self._workers) >= self._max:
                    oldest_key = next(iter(self._workers))
                    self._stop_entry(self._workers.pop(oldest_key))
                proc = subprocess.Popen(
                    [str(FRAME_BIN), str(ems1_path), str(c_idx), '0', '0', 'live'],
                    stdin=subprocess.PIPE,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.DEVNULL,
                )
                entry = {'proc': proc, 'mtime_ns': mtime_ns}
                self._workers[key] = entry
            proc = entry['proc']
            try:
                assert proc.stdin and proc.stdout
                proc.stdin.write(line)
                proc.stdin.flush()
                raw = proc.stdout.read(expected)
                if len(raw) != expected:
                    raise RuntimeError('rig_frame live EOF')
                return _rgb565_to_png(raw)
            except Exception:
                self._stop_entry(self._workers.pop(key, None))
                return render_ems1_frame(ems1_path, clip=clip, ms=step, talk=t_val, pointer=pointer)


_LIVE_POOL = _LiveFramePool()


def render_ems1_frame(
    ems1_path: Path,
    *,
    clip: str | int = 'idle',
    ms: int = 0,
    talk: float = 0.0,
    pointer: tuple[float, float, bool] | None = None,
) -> bytes:
    """Render a 480x480 PNG frame from ``ems1_path`` using the native ``rig_frame`` C binary."""
    if not FRAME_BIN.is_file():
        raise RuntimeError(
            f'Native frame renderer not found at {FRAME_BIN}. '
            f'Build it with: cmake -S tools/quick_face -B tools/quick_face/build && '
            f'cmake --build tools/quick_face/build'
        )
    c_idx = _clip_index(clip)
    cmd = [
        str(FRAME_BIN), str(ems1_path), str(c_idx), str(max(0, int(ms))), '0', '-',
        f'{max(0.0, min(1.0, float(talk))):.4f}',
    ]
    if pointer is not None:
        px, py, pressed = pointer
        cmd.extend([f'{float(px):.1f}', f'{float(py):.1f}', '1' if pressed else '0'])
    res = subprocess.run(cmd, capture_output=True, check=False, timeout=15)
    if res.returncode != 0 or len(res.stdout) != STAGE_SIZE * STAGE_SIZE * 2:
        err = res.stderr.decode('utf-8', 'replace').strip()
        raise RuntimeError(f'rig_frame failed (rc={res.returncode}): {err}')
    return _rgb565_to_png(res.stdout)


def _render_inspection_frames(ems1_path: Path, out_dir: Path, fallback_imgs: tuple[Image.Image, ...] | None) -> str:
    """Write ``0.png`` (rest), ``1.png`` (talk), ``2.png`` (blink), ``3.png`` (blink+talk)."""
    if FRAME_BIN.is_file():
        specs = [
            ('idle', 0, 0.0),
            ('idle', 0, 1.0),
            ('__blink', 0, 0.0),
            ('__blink', 0, 1.0),
        ]
        for idx, (clip, ms, talk) in enumerate(specs):
            (out_dir / f'{idx}.png').write_bytes(render_ems1_frame(ems1_path, clip=clip, ms=ms, talk=talk))
        return 'native'
    else:
        # Pure-Python fallback when rig_frame hasn't been compiled yet.
        if fallback_imgs is None:
            raise RuntimeError('Native frame renderer disappeared during save')
        base, blink_layer = fallback_imgs
        for idx in range(4):
            frame = Image.new('RGBA', (STAGE_SIZE, STAGE_SIZE), (236, 234, 228, 255))
            frame.alpha_composite(base)
            if idx in (2, 3):
                frame.alpha_composite(blink_layer)
            frame.convert('RGB').save(out_dir / f'{idx}.png', format='PNG')
        return 'static'


# ---------------------------------------------------------------------------
# Workspace project management (used by serve.py & tests)
# ---------------------------------------------------------------------------

def path_for(project_id: str) -> Path:
    if not VALID_ID.fullmatch(project_id):
        raise ValueError(f'invalid project id: {project_id!r}')
    return PROJECTS / project_id


def _project_uid(image_bytes: bytes, spec: dict) -> str:
    h = hashlib.sha256()
    h.update(f'v{VERSION}\0'.encode())
    h.update(image_bytes)
    canonical = {
        k: spec.get(k)
        for k in ('anchors', 'boxes', 'protect', 'strokes', 'retouch', 'settings', 'originalSha256', 'name')
    }
    h.update(json.dumps(canonical, sort_keys=True, separators=(',', ':')).encode())
    return h.hexdigest()[:12]


def _replace_preview(target: Path, staged: Path, meta: dict) -> None:
    """Install already-rendered frames and their matching EMS1, then publish metadata."""
    _LIVE_POOL.invalidate(target / 'front.ems1')
    replaced = []
    try:
        for filename in ('front.ems1', '0.png', '1.png', '2.png', '3.png'):
            dest = target / filename
            old = staged / (filename + '.old')
            if dest.is_file():
                shutil.copy2(dest, old)
            (staged / filename).replace(dest)
            replaced.append((old, dest))
        _atomic_write_bytes(target / 'meta.json', (json.dumps(meta, ensure_ascii=False, indent=2) + '\n').encode())
    except Exception:
        for old, dest in reversed(replaced):
            if old.is_file():
                old.replace(dest)
            else:
                dest.unlink(missing_ok=True)
        raise


def _write_project(
    stage_img: Image.Image,
    anchors: list[list[float]],
    *,
    name: str = 'avatar',
    method: str = '三点定位',
    boxes: list[list[int]] | None = None,
    protect: list[list[int] | None] | None = None,
    strokes: list | None = None,
    retouch: dict | None = None,
    saved: bool = False,
    cfg=None, original=None, workspace=None, expected=None,
) -> dict:
    workspace = PROJECTS if workspace is None else workspace
    cfg = recipe.settings(cfg or {})
    lid = cfg['lid']
    name = (name or 'avatar').strip()[:48] or 'avatar'
    clean_anchors = validate_anchors(anchors)
    clean_protect = _validate_protect(protect)
    eye_span = math.hypot(clean_anchors[1][0] - clean_anchors[0][0], clean_anchors[1][1] - clean_anchors[0][1])

    blink_img, blink_eyes, eye_boxes = _patches_per_eye(
        stage_img, clean_anchors, boxes=boxes, protect=clean_protect, strokes=strokes, retouch=retouch, smile=False, lid=lid
    )
    _, happy_blink_eyes, _ = _patches_per_eye(
        stage_img, clean_anchors, boxes=eye_boxes, protect=clean_protect, strokes=strokes, retouch=None, smile=True, lid=lid
    )
    body_img, head_img, mouth_rest_img, mouth_box = portrait_layers(
        stage_img, clean_anchors[2], eye_span, retouch=retouch, lid=lid
    )

    png_buf = io.BytesIO()
    stage_img.save(png_buf, format='PNG')
    src_bytes = png_buf.getvalue()

    spec = {
        'settings': cfg,
        'name': name,
        'originalSha256': hashlib.sha256(original).hexdigest() if original else None,
        'anchors': clean_anchors,
        'boxes': eye_boxes,
        'protect': clean_protect,
        'strokes': strokes or [],
        'retouch': retouch or {},
    }
    pid = _project_uid(src_bytes, spec)
    target = workspace / pid

    with _WRITE_LOCK:
        workspace.mkdir(parents=True, exist_ok=True)
        stage_dir = Path(tempfile.mkdtemp(prefix=f'.tmp_{pid}_', dir=workspace))
        try:
            if original:
                (stage_dir / 'original.png').write_bytes(original)
            (stage_dir / 'source.png').write_bytes(src_bytes)
            ems1_bytes = _write_scene_bundle(
                stage_dir, stage_img, clean_anchors, name,
                body_img, head_img, mouth_rest_img, blink_eyes, happy_blink_eyes, cfg,
            )
            ems1_path = stage_dir / 'front.ems1'
            inspection = _render_inspection_frames(ems1_path, stage_dir, (stage_img, blink_img))
            digest = hashlib.sha256(ems1_bytes).hexdigest()
            if expected and expected != digest:
                raise ValueError('Recipe does not reproduce EMS1. Check compiler version or rebuild avatar.scene.json.')
            # Preserve edited source projects if a new compiler or calibration changes the bundle.
            if target.exists() and (target / 'front.ems1').read_bytes() != ems1_bytes:
                pid = hashlib.sha256((pid + digest).encode()).hexdigest()[:12]
                target = workspace / pid
            if target.exists():
                existing = json.loads((target / 'meta.json').read_bytes())
                if (target / 'front.ems1').read_bytes() != ems1_bytes:
                    raise ValueError(f'conflicting project: {pid}')
                existing.update(saved=bool(saved or existing.get('saved')), inspection=inspection,
                                ems1Sha256=digest, ems1Bytes=len(ems1_bytes))
                _replace_preview(target, stage_dir, existing)
                return existing

            meta = {
                'id': pid,
                'version': VERSION,
                'settings': cfg,
                'originalSha256': spec['originalSha256'],
                'name': name,
                'method': method,
                'bust': is_bust_portrait(stage_img),
                'saved': bool(saved),
                'anchors': clean_anchors,
                'boxes': eye_boxes,
                'mouthBox': mouth_box,
                'protect': spec['protect'],
                'strokes': spec['strokes'],
                'retouch': spec['retouch'],
                'clips': list(PUBLIC_CLIPS),
                'ems1Bytes': len(ems1_bytes),
                'ems1Sha256': digest,
                'inspection': inspection,
            }
            (stage_dir / 'meta.json').write_text(json.dumps(meta, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')

            stage_dir.rename(target)
            return meta
        finally:
            shutil.rmtree(stage_dir, ignore_errors=True)


def build_face(image: Image.Image, req: dict, *, workspace=None, expected=None) -> dict:
    """Import an RGBA/RGB portrait image into a compiled EMS1 project."""
    preset = req.get('recipe', {})
    cfg = recipe.settings(preset)
    if preset:
        if not preset.get('anchors'):
            raise ValueError('Expected anchors in calibration recipe')
        req = {**req, **preset, 'method': '手动校准配方'}
    stage = fit_stage(image)
    anchors = req.get('anchors')
    method = str(req.get('method') or '自动眼嘴定位')
    protect = _validate_protect(req.get('protect'))
    auto_detected = False
    if anchors is None:
        anchors = large_eye_pair(stage)
        method = '后端自动双眼定位'
        auto_detected = True
    if anchors is None:
        buf = io.BytesIO()
        stage.save(buf, format='PNG')
        return {
            'needsAnchors': True,
            'image': 'data:image/png;base64,' + base64.b64encode(buf.getvalue()).decode('ascii'),
        }
    anchors = validate_anchors(anchors)
    # Respect explicit user 3-point clicks without shifting mouth; only refine automatic detections.
    if auto_detected:
        anchors = refine_lip(stage, anchors, tight=False)
    elif '手动' not in method and '三点' not in method:
        anchors = refine_lip(stage, anchors, tight=True)
    original = io.BytesIO()
    image.save(original, format='PNG')
    return _write_project(
        stage,
        anchors,
        original=original.getvalue(), cfg=cfg, workspace=workspace, expected=expected,
        name=req.get('name') or 'avatar',
        method=method,
        boxes=req.get('boxes'),
        protect=protect,
        strokes=req.get('strokes'),
        retouch=req.get('retouch'),
    )


def list_projects() -> list[dict]:
    if not PROJECTS.is_dir():
        return []
    items: list[tuple[float, dict]] = []
    for entry in PROJECTS.iterdir():
        meta_path = entry / 'meta.json'
        if entry.is_dir() and VALID_ID.fullmatch(entry.name) and meta_path.is_file():
            try:
                meta = json.loads(meta_path.read_text(encoding='utf-8'))
                items.append((meta_path.stat().st_mtime, meta))
            except Exception:
                continue
    items.sort(key=lambda pair: pair[0], reverse=True)
    return [m for _, m in items]


def load_meta(project_id: str) -> dict:
    meta_path = path_for(project_id) / 'meta.json'
    if not meta_path.is_file():
        raise FileNotFoundError(f'project not found: {project_id}')
    return json.loads(meta_path.read_text(encoding='utf-8'))


def revise_eye(req: dict) -> dict:
    """Update eye boxes, hair-protection rectangles/strokes, mouth anchor, or PNG retouch."""
    pid = req.get('id', '')
    meta = load_meta(pid)
    src_path = path_for(pid) / 'source.png'
    with Image.open(src_path) as loaded:
        stage = loaded.convert('RGBA')

    anchors = [list(p) for p in meta['anchors']]
    boxes = [list(b) for b in meta['boxes']]
    protect = [list(p) if p else None for p in meta.get('protect', [None, None])]
    strokes = [list(s) for s in meta.get('strokes', [])]
    retouch = dict(meta.get('retouch', {}))

    if 'mouth' in req and req['mouth'] is not None:
        mx, my = float(req['mouth'][0]), float(req['mouth'][1])
        anchors[2] = [round(mx, 2), round(my, 2)]
        retouch.pop('mouth', None)

    if 'stroke' in req:
        if req['stroke'] is None:
            if strokes:
                strokes.pop()
        else:
            strokes.append(req['stroke'])

    if 'eye' in req and req['eye'] is not None:
        eye_idx = int(req['eye'])
        if eye_idx not in (0, 1):
            raise ValueError('eye index must be 0 or 1')
        if 'hide' in req:
            protect[eye_idx] = list(boxes[eye_idx]) if req['hide'] else None
        elif 'box' in req and req['box'] is not None:
            box = [int(v) for v in req['box']]
            if req.get('protect'):
                protect[eye_idx] = box
            else:
                boxes[eye_idx] = box
                retouch.pop(str(eye_idx), None)

    if 'slot' in req and 'png' in req:
        slot = str(req['slot'])
        if slot not in ('0', '1', 'mouth'):
            raise ValueError(f'invalid retouch slot: {slot!r}')
        if req['png'] is None:
            retouch.pop(slot, None)
        else:
            retouch[slot] = str(req['png'])

    return _write_project(
        stage,
        anchors,
        name=meta.get('name', 'avatar'),
        method=meta.get('method', '手动微调'),
        boxes=boxes,
        protect=protect,
        strokes=strokes,
        retouch=retouch,
        cfg=meta.get('settings'),
        original=(src_path.parent / 'original.png').read_bytes()
                 if (src_path.parent / 'original.png').exists() else None,
        saved=False,
    )


def publish(project_id: str) -> dict:
    """Save a recompiled project. Static previews carry no native verification."""
    d = path_for(project_id)
    with _WRITE_LOCK, tempfile.TemporaryDirectory(dir=PROJECTS) as tmp:
        meta = load_meta(project_id)
        ems1_bytes, _ = compile_scene_ems1(d / 'avatar.scene.json', all_views=True)
        staged = Path(tmp)
        ems1_path = staged / 'front.ems1'
        ems1_path.write_bytes(ems1_bytes)
        fallback = None
        if not FRAME_BIN.is_file():
            with Image.open(d / 'source.png') as loaded:
                stage = loaded.convert('RGBA')
            blink, _, _ = _patches_per_eye(
                stage, meta['anchors'], boxes=meta['boxes'], protect=meta.get('protect'),
                strokes=meta.get('strokes'), retouch=meta.get('retouch'),
                lid=meta.get('settings', {}).get('lid'),
            )
            fallback = (stage, blink)
        inspection = _render_inspection_frames(ems1_path, staged, fallback)
        if inspection == 'native':
            render_ems1_frame(ems1_path, clip='speak', ms=120, talk=0.8)
        meta.update(saved=True, ems1Bytes=len(ems1_bytes),
                    ems1Sha256=hashlib.sha256(ems1_bytes).hexdigest(), inspection=inspection)
        _replace_preview(d, staged, meta)
        return meta


def render_pose(req: dict) -> bytes:
    """Render a PNG frame for Web UI preview (reuses persistent live worker when ``dt`` is set)."""
    pid = req.get('id', '')
    ems1_path = path_for(pid) / 'front.ems1'
    if not ems1_path.is_file():
        raise FileNotFoundError(f'EMS1 not found for project {pid}')
    talk = req.get('talk')
    talk_val = 0.0 if talk is None else float(talk)
    clip = str(req.get('clip') or 'idle')
    ptr = req.get('pointer')
    pointer = None
    if isinstance(ptr, (list, tuple)) and len(ptr) == 3:
        pointer = (float(ptr[0]), float(ptr[1]), bool(ptr[2]))
    if 'dt' in req and req['dt'] is not None:
        return _LIVE_POOL.render(ems1_path, clip=clip, dt_ms=int(req['dt']), talk=talk_val, pointer=pointer)
    ms = int(req.get('ms', 0))
    return render_ems1_frame(ems1_path, clip=clip, ms=ms, talk=talk_val, pointer=pointer)


# ---------------------------------------------------------------------------
# Headless CLI: image -> standalone .ems1 (+ optional portrait signoff gate)
# ---------------------------------------------------------------------------

def project_archive(directory, *, include_original=False):
    """Archive only generated project files, never follow a user-supplied path."""
    meta = json.loads((directory / 'meta.json').read_bytes())
    digest = hashlib.sha256((directory / 'front.ems1').read_bytes()).hexdigest()
    if meta.get('ems1Sha256', digest) != digest:
        raise ValueError('Stale EMS1: save the project before exporting')
    preset = {**meta.get('settings', recipe.settings({})),
              **{k: meta[k] for k in recipe.FIELDS if k in meta}}
    files = ['front.svg', 'avatar.scene.json', 'meta.json', 'front.ems1', 'source.png']
    files += [f'{i}.png' for i in range(4)]
    if include_original and (directory / 'original.png').is_file():
        files.append('original.png')
    for node in ET.parse(directory / 'front.svg').iter():
        if node.tag.split('}')[-1] == 'image':
            tile = next((v for k, v in node.attrib.items() if k.split('}')[-1] == 'href'), '')
            if not tile.endswith('.png') or tile == 'original.png':
                raise ValueError(f'Invalid project texture: {tile}')
            files.append(tile)
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, 'w', zipfile.ZIP_DEFLATED) as archive:
        archive.writestr('recipe.json', json.dumps(preset, indent=2, ensure_ascii=False))
        for name in sorted(set(files)):
            path = directory / name
            if not re.fullmatch(r'[a-zA-Z0-9_.-]+', name) or path.is_symlink() or not path.is_file():
                raise ValueError(f'Invalid project dependency: {name}')
            archive.write(path, name)
    return buf.getvalue()


def export_project(pid, include_original=False):
    with _WRITE_LOCK:
        return project_archive(path_for(pid), include_original=include_original)


def read_project(source):
    """Consume only calibration and pixels. Never extract paths or run embedded scene code."""
    try:
        with zipfile.ZipFile(source) as archive:
            def read(name, limit):
                info = archive.getinfo(name)
                if info.file_size > limit or archive.namelist().count(name) != 1:
                    raise ValueError(f'Invalid size or duplicate {name}')
                return archive.read(info)
            preset = json.loads(read('recipe.json', 8 << 20))
            recipe.settings(preset)
            name = 'original.png' if 'original.png' in archive.namelist() else 'source.png'
            image = open_rgba_image(io.BytesIO(read(name, 64 << 20)))
            meta = json.loads(read('meta.json', 8 << 20))
            expected = meta.get('ems1Sha256')
            if not isinstance(expected, str) or not re.fullmatch('[a-f0-9]{64}', expected):
                raise ValueError('Missing reference EMS1 digest')
            return image, preset, expected
    except (KeyError, zipfile.BadZipFile) as exc:
        raise ValueError('Invalid Quick Face project ZIP') from exc


def compile_portrait_cli(image_path: Path, out_ems1: Path, *, anchors=None, name=None,
                         run_gate=False, preset=None, archive=None, include_original=False) -> dict:
    expected = None
    if image_path.resolve() in {out_ems1.resolve(), archive.resolve() if archive else None}:
        raise ValueError('Output would overwrite the source')
    if archive and archive.resolve() == out_ems1.resolve():
        raise ValueError('Choose separate ZIP and EMS1 paths')
    with tempfile.TemporaryDirectory(prefix='kinetic2d_qf_') as tmp:
        work = Path(tmp)
        if image_path.suffix.lower() == '.zip':
            if preset is not None or anchors is not None:
                raise ValueError('A ZIP already includes its recipe')
            image, preset, expected = read_project(image_path)
        else:
            image = open_rgba_image(image_path)
        meta = build_face(image, dict(
            name=name or image_path.stem, anchors=anchors, recipe=preset or {},
            method='手动三点定位' if anchors else '自动眼嘴定位'), workspace=work, expected=expected)
        if meta.get('needsAnchors'):
            raise RuntimeError('Automatic eye detection failed. Pass --anchors lx,ly,rx,ry,mx,my.')
        directory = work / meta['id']
        model = directory / 'front.ems1'
        result = dict(name=meta['name'], output=str(out_ems1), bytes=meta['ems1Bytes'],
                      anchors=meta['anchors'], clips=meta['clips'], sha256=meta['ems1Sha256'])
        if run_gate:
            from avatar_ems1_gate import run_ems1_gate
            gate = run_ems1_gate(model, mode='portrait')
            if not gate['ok']:
                raise RuntimeError(f'portrait gate failed: {gate}')
            gate['file'] = str(out_ems1)
            result['gate'] = gate
        from release_io import atomic_write
        if archive:
            atomic_write(archive, project_archive(directory, include_original=include_original))
        atomic_write(out_ems1, model.read_bytes())
        return result


def _parse_anchors_arg(raw: str) -> list[list[float]]:
    parts = [float(x.strip()) for x in raw.split(',')]
    if len(parts) != 6:
        raise argparse.ArgumentTypeError('expected 6 comma-separated numbers: lx,ly,rx,ry,mx,my')
    return [[parts[0], parts[1]], [parts[2], parts[3]], [parts[4], parts[5]]]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image', type=Path, help='Front portrait image (PNG/JPEG/WebP) or Quick Face ZIP')
    parser.add_argument('-o', '--output', type=Path, required=True, help='Output .ems1 path')
    parser.add_argument('--recipe', type=Path)
    parser.add_argument('--project-zip', type=Path)
    parser.add_argument('--include-original', action='store_true')
    parser.add_argument('--anchors', type=_parse_anchors_arg, default=None,
                        help='Optional 480x480 anchors: lx,ly,rx,ry,mx,my')
    parser.add_argument('--name', default=None, help='Display name metadata')
    parser.add_argument('--gate', action='store_true', help='Verify output with avatar_ems1_gate --mode portrait')
    args = parser.parse_args(argv)

    if args.recipe and args.anchors:
        parser.error('Choose either --recipe or --anchors')
    if args.include_original and not args.project_zip:
        parser.error('--include-original requires --project-zip')
    info = compile_portrait_cli(
        preset=json.loads(args.recipe.read_bytes()) if args.recipe else None,
        archive=args.project_zip, include_original=args.include_original,
        image_path=args.image, out_ems1=args.output, anchors=args.anchors, name=args.name, run_gate=args.gate
    )
    print(json.dumps(info, ensure_ascii=False, indent=2))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
