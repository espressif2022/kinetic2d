"""Pure-NumPy/Pillow helpers for single-portrait EMS1 facial art synthesis."""
from __future__ import annotations

from collections import deque
from pathlib import Path
from xml.etree import ElementTree as ET

import numpy as np
from PIL import Image, ImageDraw


def portrait_mouth_gain(eye_span: float) -> float:
    """Scale mouth_open travel down smoothly for small faces (eye span < 30 px)."""
    return min(1.0, max(0.32, eye_span / 30.0))


def limit_portrait_mouth(scene: dict, gain: float) -> None:
    """Clamp mouth_open channel max and talk_level binding scale by ``gain``."""
    for channel in scene['channels']:
        if channel['id'] == 'mouth_open':
            channel['range'][1] = gain
    for binding in scene['bindings']:
        if binding['channel'] == 'mouth_open':
            binding['scale'] = gain


def add_drawables(art: ET.Element, stage: Path, nodes: list[dict], part: str, rgba: Image.Image) -> None:
    """Trim ``rgba`` into <=256x256 PNG tiles, append SVG ``<image>`` tags, and expand ``nodes``."""
    bbox = rgba.getbbox()
    if bbox is None:
        return
    left, top, right, bottom = bbox
    if right - left <= 256 and bottom - top <= 256:
        tiles = [(part, (left, top, right, bottom))]
    else:
        node = next(n for n in nodes if n['id'] == part)
        del node['part']
        tiles = []
        for y in range(top, bottom, 256):
            for x in range(left, right, 256):
                box = (x, y, min(right, x + 256), min(bottom, y + 256))
                if not rgba.crop(box).getbbox():
                    continue
                tile = f'{part}_tile_{len(tiles)}'
                nodes.append({'id': tile, 'parent': part, 'part': tile})
                tiles.append((tile, box))
    for draw_id, box in tiles:
        x, y, r, b = box
        filename = f'{draw_id}.png'
        rgba.crop(box).save(stage / filename)
        ET.SubElement(
            art, 'image', id=draw_id, x=str(x), y=str(y),
            width=str(r - x), height=str(b - y), href=filename,
        )


def _top_connected_mask(binary: np.ndarray) -> np.ndarray:
    """Return boolean mask of pixels 4-connected to the top row (y == 0)."""
    h, w = binary.shape
    visited = np.zeros((h, w), dtype=bool)
    q: deque[tuple[int, int]] = deque()
    for x in range(w):
        if binary[0, x]:
            visited[0, x] = True
            q.append((0, x))
    while q:
        y, x = q.popleft()
        if y > 0 and binary[y - 1, x] and not visited[y - 1, x]:
            visited[y - 1, x] = True
            q.append((y - 1, x))
        if y + 1 < h and binary[y + 1, x] and not visited[y + 1, x]:
            visited[y + 1, x] = True
            q.append((y + 1, x))
        if x > 0 and binary[y, x - 1] and not visited[y, x - 1]:
            visited[y, x - 1] = True
            q.append((y, x - 1))
        if x + 1 < w and binary[y, x + 1] and not visited[y, x + 1]:
            visited[y, x + 1] = True
            q.append((y, x + 1))
    return visited


def skin_patch(
    image: Image.Image,
    box: tuple[int, int, int, int],
    *,
    eye: bool = False,
    smile: bool = False,
    protect_hair: bool = True,
    lid: dict | None = None,
) -> Image.Image:
    """Sample surrounding skin tones around ``box`` to synthesize a blink or mouth-cavity patch.

    Args:
        image: 480x480 RGBA portrait image.
        box: Inclusive ``(left, top, right, bottom)`` pixel bounds.
        eye: When True, draw a curved lash line across the patched region.
        smile: When True (with ``eye=True``), arch the lash upward into a happy ``^`` curve.
        protect_hair: When True (with ``eye=True``), preserve dark hair strands connected
            to the top edge of the eye box instead of painting over them.
    """
    if lid is None:
        from recipe import settings
        lid = settings({})['lid']
    arr = np.asarray(image)
    x0, y0, x1, y1 = box
    w, h = x1 - x0 + 1, y1 - y0 + 1

    # Gather skin border samples around the box (excluding transparent pixels).
    pad = max(3, min(10, max(w, h) // 3))
    sx0, sy0 = max(0, x0 - pad), max(0, y0 - pad)
    sx1, sy1 = min(arr.shape[1] - 1, x1 + pad), min(arr.shape[0] - 1, y1 + pad)
    ring = arr[sy0:sy1 + 1, sx0:sx1 + 1]
    rh, rw = ring.shape[:2]
    inner_mask = np.zeros((rh, rw), dtype=bool)
    inner_mask[y0 - sy0:y1 - sy0 + 1, x0 - sx0:x1 - sx0 + 1] = True
    border_mask = (~inner_mask) & (ring[:, :, 3] >= 128)
    samples = ring[border_mask][:, :3].astype(np.float32)

    if len(samples) < 8:
        crop_opaque = arr[y0:y1 + 1, x0:x1 + 1]
        valid = crop_opaque[crop_opaque[:, :, 3] >= 128][:, :3].astype(np.float32)
        samples = valid if len(valid) else np.array([[244.0, 218.0, 198.0]], dtype=np.float32)

    # Prefer brighter skin pixels (top 60% luminance) to avoid lineart/shadows polluting skin color.
    luma = samples @ np.array([0.299, 0.587, 0.114], dtype=np.float32)
    cutoff = np.percentile(luma, 40)
    bright = samples[luma >= cutoff]
    skin_rgb = np.median(bright if len(bright) >= 4 else samples, axis=0)
    skin_luma = float(skin_rgb @ np.array([0.299, 0.587, 0.114]))

    # Soft elliptical alpha feather so patch edges blend naturally into the original portrait.
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    nx = (xx - (w - 1) * 0.5) / max(1.0, w * 0.5)
    ny = (yy - (h - 1) * 0.5) / max(1.0, h * 0.5)
    rad = np.sqrt(nx * nx + ny * ny)
    alpha = np.clip((1.08 - rad) / lid['blend'], 0.0, 1.0)

    # Mild vertical shading gradient (slightly warmer/darker toward the lower lid).
    grad = 1.0 - lid['shade'] * np.clip(ny, -1.0, 1.0)
    rgb = np.clip(skin_rgb[None, None, :] * grad[:, :, None], 0, 255).astype(np.uint8)

    patch = np.zeros((h, w, 4), dtype=np.uint8)
    patch[:, :, :3] = rgb
    src_alpha = arr[y0:y1 + 1, x0:x1 + 1, 3].astype(np.float32) / 255.0
    patch[:, :, 3] = np.clip(alpha * src_alpha * 255.0, 0, 255).astype(np.uint8)

    # Preserve dark bangs entering from the top edge of an eye box.
    if eye and protect_hair and h >= 4 and w >= 4:
        crop = arr[y0:y1 + 1, x0:x1 + 1]
        crop_luma = crop[:, :, :3].astype(np.float32) @ np.array([0.299, 0.587, 0.114])
        dark = (crop[:, :, 3] >= 128) & (crop_luma < skin_luma - 22.0)
        hair = _top_connected_mask(dark) & (ny <= lid['hair_top'] + lid['hair_curve'] * nx**2)
        # Do not let hair mask swallow the entire eye; only protect when <= 55% of box.
        if 0 < int(hair.sum()) <= int(0.55 * h * w):
            patch[hair, 3] = 0

    img = Image.fromarray(patch, 'RGBA')
    if eye:
        draw = ImageDraw.Draw(img)
        # Dark lash stroke derived from skin luminance so it matches anime & painterly art.
        lash_val = max(24, min(72, int(skin_luma * 0.26)))
        lash_col = (lash_val, int(lash_val * 0.84), int(lash_val * 0.80), 235)
        stroke = max(2, min(4, round(h * lid['lash_width'])))
        mx0, mx1 = max(1, int(w * lid['lash_start'])), min(w - 2, int(w * lid['lash_end']))
        if smile:
            # Upward cheerful arc (^ ^)
            cy = h * 0.62
            arch = max(2.0, h * 0.26)
            pts = [
                (
                    mx0 + (mx1 - mx0) * t,
                    cy - arch * np.sin(np.pi * t),
                )
                for t in np.linspace(0.0, 1.0, 13)
            ]
        else:
            # Gentle downward closed-lid curve
            cy = h * lid['center']
            dip = max(1.5, h * lid['dip'])
            pts = [
                (
                    mx0 + (mx1 - mx0) * t,
                    cy + dip * np.sin(np.pi * t),
                )
                for t in np.linspace(0.0, 1.0, 13)
            ]
        draw.line(pts, fill=lash_col, width=stroke, joint='curve')

        # Re-apply hair protection on top of lash if bangs hang down over the lid.
        if protect_hair and h >= 4 and w >= 4:
            arr_out = np.asarray(img).copy()
            crop = arr[y0:y1 + 1, x0:x1 + 1]
            crop_luma = crop[:, :, :3].astype(np.float32) @ np.array([0.299, 0.587, 0.114])
            dark = (crop[:, :, 3] >= 128) & (crop_luma < skin_luma - 22.0)
            hair = _top_connected_mask(dark) & (ny <= lid['hair_top'] + lid['hair_curve'] * nx**2)
            if 0 < int(hair.sum()) <= int(0.55 * h * w):
                arr_out[hair, 3] = 0
            img = Image.fromarray(arr_out, 'RGBA')

    return img
