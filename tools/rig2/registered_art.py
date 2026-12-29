"""Host & S31 RIG2/RIG1 compiler for canonical 2.5D character models and sprite sheets."""
import argparse
from difflib import get_close_matches
from functools import lru_cache
import io
import json
import math
from pathlib import Path
import struct
import warnings
import zlib

import cv2
import numpy as np

FIELDS = """axis waist neck_pivot shoulder_y shoulder elbow_x elbow_y wrist_x wrist_y
front_limit profile_limit leg_spacing leg_start thigh_length shin_length ankle_height
head_seat collar_depth minimum_projection""".split()
SLOTS = ['head', 'hair', 'body', 'collar'] + [
    f'{side}_{part}' for side in 'lr'
    for part in ('upper', 'forearm', 'hand', 'thigh', 'shin', 'shoe')]
OPTIONAL_LOCK_SLOTS = ['hair_l', 'hair_c', 'hair_r']
RIG2_INPUT_SLOTS = ['head', 'hair', 'body', 'skirt', 'collar', *OPTIONAL_LOCK_SLOTS] + [
    f'{side}_{part}' for side in 'lr'
    for part in ('upper', 'forearm', 'hand', 'thigh', 'shin', 'shoe')]
RIG2_VIEW_SLOTS = (
    'head', 'hair', 'body', 'skirt', 'collar',
    'hair_l', 'hair_c', 'hair_r',
    'l_hand', 'l_shoe', 'r_hand', 'r_shoe',
)
EMPTY_SLOT = 0xFFFF
RIG2_CANONICAL_FLAG = 0x80
RIG2_POSES_FLAG = 0x100
RIG2_HEAD_2X_FLAG = 0x200
RIG2_BODY_2X_FLAG = 0x400
RIG2_FRONT_HAIR_FLAG = 0x800
RIG2_WING_PAIR_FLAG = 0x1000


def write_profile(stream, profile):
    values = [profile[name] for name in FIELDS]
    if (set(profile) != set(FIELDS) or not all(0 <= x <= 480 for x in values)
            or not profile['shoulder_y'] < profile['elbow_y'] < profile['wrist_y']
            or min(profile['thigh_length'], profile['shin_length']) < 1
            or profile['minimum_projection'] > 1):
        raise ValueError('Invalid RIG1 proportions')
    stream.write(b'RIG1' + struct.pack('<19f', *values))


def write_part(stream, layer, origin, vector=(0, 0)):
    if layer is None:
        stream.write(bytes(32))
        return
    image, offset = layer
    height, width = image.shape[:2]
    # Preserve subpixel registration by moving fractional offsets into the pivot.
    integer = np.rint(offset).astype(int)
    pivot_xy = origin - offset + integer
    stream.write(struct.pack('<4i4f', *integer, width, height, *pivot_xy, *vector))
    stream.write(image.tobytes())


def write_view(stream, covers_arms, parts):
    if parts.keys() - set(SLOTS) or type(covers_arms) is not bool:
        raise ValueError('Invalid view slots or hair flag')
    stream.write(bytes([covers_arms]))
    for name in SLOTS:
        entry = parts.get(name, (None, None))
        layer = entry[0]
        if layer is None:
            if name not in ('hair', 'collar'):
                raise ValueError(f'Missing {name}')
        else:
            image, offset = layer
            if (image.dtype != np.uint8 or image.ndim != 3 or image.shape[2] != 4
                    or not all(1 <= n <= 480 for n in image.shape[:2])
                    or not np.all(np.abs(np.rint(offset)) <= 480)):
                raise ValueError(f'Invalid texture for {name}')
            vector = entry[2] if len(entry) == 3 else (0, 0)
            if not np.all(np.abs([entry[1], vector]) <= 960):
                raise ValueError(f'Invalid pivot or vector for {name}')
            if name.endswith(('_upper', '_forearm', '_thigh', '_shin')) and np.linalg.norm(vector) < 1:
                raise ValueError(f'Missing bone endpoint for {name}')
        write_part(stream, *entry)


def sprite(image, spec):
    x, y, r, b = spec['rect']
    if not (0 <= x < r <= image.shape[1] and 0 <= y < b <= image.shape[0]):
        raise ValueError(f"Invalid crop {spec['rect']}")
    tex = image[y:b, x:r].astype('f')
    if tex.shape[2] == 4:
        alpha = tex[:, :, 3].copy()
        tex = tex[:, :, :3] * (alpha[:, :, None] / 255)
    else:
        blue, green, red = cv2.split(tex)
        other = np.maximum(green, red)
        alpha = np.clip(255 - (blue - other) * 1.1, 0, 255)
        alpha[alpha < 28] = 0
        tex[:, :, 0] = np.minimum(blue, other)
    if 'seed' in spec:
        _, labels = cv2.connectedComponents((alpha > 0).astype('u1'))
        i, j = spec['seed']
        if not (x <= i < r and y <= j < b and labels[j-y, i-x]):
            raise ValueError('Seed outside foreground')
        alpha[labels != labels[j-y, i-x]] = 0
    if 'keep' in spec:
        mask = np.zeros_like(alpha, dtype='u1')
        cv2.fillPoly(mask, [np.array(spec['keep'], 'i4') - np.array([x, y], 'i4')], 1)
        alpha *= mask
    sx, sy = spec.get('scale', [1, 1])
    if not (0.5 <= (r-x)*sx <= 480 and 0.5 <= (b-y)*sy <= 480):
        raise ValueError('Bad sprite scale')
    pixels = cv2.resize(np.dstack((np.minimum(tex, alpha[:, :, None]), alpha)), None,
                        fx=sx, fy=sy, interpolation=cv2.INTER_AREA).round().astype('u1')
    if not pixels[:, :, 3].any():
        raise ValueError('Empty sprite')
    anchor = np.array(spec['anchor'], float)
    pivot = (anchor - [x, y]) * [sx, sy]
    vector = (np.array(spec.get('end', anchor)) - anchor) * [sx, sy]
    if spec.get('mirror'):
        pixels = pixels[:, ::-1]
        pivot[0] = pixels.shape[1] - 1 - pivot[0]
        vector[0] = -vector[0] if vector[0] else 0
    return (pixels, np.zeros(2)), pivot, vector


def _validate_profile(profile):
    values = [profile[name] for name in FIELDS]
    if (set(profile) != set(FIELDS) or not all(0 <= x <= 480 for x in values)
            or not profile['shoulder_y'] < profile['elbow_y'] < profile['wrist_y']
            or min(profile['thigh_length'], profile['shin_length']) < 1
            or profile['minimum_projection'] > 1):
        raise ValueError('Invalid RIG proportions')
    return values


def _trim_layer(image, offset):
    """Trim redundant transparent borders while retaining a 1px bilinear guard ring."""
    ys, xs = np.nonzero(image[:, :, 3] > 0)
    if not len(ys):
        raise ValueError('Empty sprite')
    h, w = image.shape[:2]
    x0 = max(0, int(xs.min()) - 1)
    y0 = max(0, int(ys.min()) - 1)
    x1 = min(w, int(xs.max()) + 2)
    y1 = min(h, int(ys.max()) + 2)
    sub = np.ascontiguousarray(image[y0:y1, x0:x1])
    # Clear RGB of fully transparent texels to maximize zlib compression & prevent dark fringes.
    sub[sub[:, :, 3] == 0] = 0
    integer = np.rint(offset).astype(int)
    return sub, int(integer[0]) + x0, int(integer[1]) + y0, integer


def _smooth01(x):
    t = np.clip(x, 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def _sample_bilinear_bgra(im, u, v):
    h, w = im.shape[:2]
    valid = (u >= 0.0) & (u <= w - 1.0) & (v >= 0.0) & (v <= h - 1.0)
    ix = np.clip(np.floor(u).astype(np.int32), 0, max(0, w - 2))
    iy = np.clip(np.floor(v).astype(np.int32), 0, max(0, h - 2))
    ix1 = np.minimum(ix + 1, w - 1)
    iy1 = np.minimum(iy + 1, h - 1)
    tx = ((u - ix) * 256.0).astype(np.uint32)[..., None]
    ty = ((v - iy) * 256.0).astype(np.uint32)[..., None]
    p00 = im[iy, ix].astype(np.uint32)
    p01 = im[iy, ix1].astype(np.uint32)
    p10 = im[iy1, ix].astype(np.uint32)
    p11 = im[iy1, ix1].astype(np.uint32)
    top = (p00 * (256 - tx) + p01 * tx) >> 8
    bot = (p10 * (256 - tx) + p11 * tx) >> 8
    out = ((top * (256 - ty) + bot * ty) >> 8).astype(np.uint8)
    out[~valid] = 0
    return out


def _premul_over_bgra(top, bot):
    a = top[..., 3:4].astype(np.uint32)
    rem = 255 - a
    out = np.minimum(255, top.astype(np.uint32) + (bot.astype(np.uint32) * rem + 127) // 255)
    out = out.astype(np.uint8)
    opaque = top[..., 3] == 255
    empty = top[..., 3] == 0
    out[opaque] = top[opaque]
    out[empty] = bot[empty]
    return out


def _build_limb_strip(upper_entry, lower_entry, is_arm):
    """Offline pre-bake a straightened continuous 2-bone skinned limb strip."""
    (a_img, a_off), u_orig, u_vec = upper_entry
    (b_img, b_off), l_orig, l_vec = lower_entry
    a_off = np.asarray(a_off, dtype=float)
    b_off = np.asarray(b_off, dtype=float)
    a_int = np.rint(a_off).astype(int)
    b_int = np.rint(b_off).astype(int)
    up_piv = np.asarray(u_orig, dtype=float) - a_off + a_int
    lo_piv = np.asarray(l_orig, dtype=float) - b_off + b_int
    u_vec = np.asarray(u_vec, dtype=float)
    l_vec = np.asarray(l_vec, dtype=float)

    L1 = float(np.hypot(u_vec[0], u_vec[1]))
    L2 = float(np.hypot(l_vec[0], l_vec[1]))
    if L1 < 1.0 or L2 < 1.0:
        raise ValueError('Limb bone vector shorter than 1px')
    u1x, u1y = u_vec[0] / L1, u_vec[1] / L1
    n1x, n1y = -u1y, u1x
    u2x, u2y = l_vec[0] / L2, l_vec[1] / L2
    n2x, n2y = -u2y, u2x

    s_min, s_max = 0.0, L1 + L2
    d_min, d_max = -6.0, 6.0
    for im, im_int, piv, ux, uy, nx, ny, s_off in (
        (a_img, a_int, up_piv, u1x, u1y, n1x, n1y, 0.0),
        (b_img, b_int, lo_piv, u2x, u2y, n2x, n2y, L1),
    ):
        ys, xs = np.nonzero(im[:, :, 3] >= 8)
        if len(ys):
            ax = (im_int[0] + xs) - piv[0]
            ay = (im_int[1] + ys) - piv[1]
            s = s_off + ax * ux + ay * uy
            d = ax * nx + ay * ny
            s_min = min(s_min, float(s.min()))
            s_max = max(s_max, float(s.max()))
            d_min = min(d_min, float(d.min()))
            d_max = max(d_max, float(d.max()))

    x0, y0 = 240.0, 120.0
    ix0 = int(math.floor(x0 - d_max)) - 2
    ix1 = int(math.ceil(x0 - d_min)) + 2
    iy0 = int(math.floor(y0 + s_min)) - 2
    iy1 = int(math.ceil(y0 + s_max)) + 2
    W, H = ix1 - ix0, iy1 - iy0
    if not (4 <= W <= 320 and 4 <= H <= 400):
        raise ValueError(f'Invalid synthesized limb strip size {W}x{H}')

    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    s = (iy0 + yy) - y0
    s2 = s - L1
    d = x0 - (ix0 + xx)

    u_a = (up_piv[0] - a_int[0]) + s * u1x + d * n1x
    v_a = (up_piv[1] - a_int[1]) + s * u1y + d * n1y
    u_b = (lo_piv[0] - b_int[0]) + s2 * u2x + d * n2x
    v_b = (lo_piv[1] - b_int[1]) + s2 * u2y + d * n2y

    pa = _sample_bilinear_bgra(a_img, u_a, v_a)
    pb = _sample_bilinear_bgra(b_img, u_b, v_b)
    out = _premul_over_bgra(pa, pb)
    if not is_arm:
        both = (pa.view(np.uint32)[..., 0] != 0) & (pb.view(np.uint32)[..., 0] != 0)
        if np.any(both):
            w_low = _smooth01((s[both] - (L1 - 4.0)) / 8.0).astype(np.float32)
            w0 = 1.0 - w_low
            w1 = w_low
            ca = pa[both].astype(np.float32)
            cb = pb[both].astype(np.float32)
            a0 = ca[:, 3]
            a1 = cb[:, 3]
            a_dom = np.where(w0 >= w1, a0, a1)
            avg_a = w0 * a0 + w1 * a1
            avg_a = np.where(a_dom >= 200.0, 255.0,
                             np.where((a_dom >= 32.0) & (avg_a < a_dom), 0.5 * (avg_a + a_dom), avg_a))
            oa = np.clip(np.floor(avg_a + 0.5), 0.0, 255.0)
            sw_op = w0 * (a0 / 255.0) + w1 * (a1 / 255.0)
            valid_blend = (oa >= 6.0) & (sw_op > 1e-4)
            blended = np.zeros_like(pa[both])
            if np.any(valid_blend):
                scale_rgb = ((oa[valid_blend] / 255.0) / sw_op[valid_blend])[:, None]
                s_bgr = (w0[valid_blend, None] * ca[valid_blend, :3] +
                         w1[valid_blend, None] * cb[valid_blend, :3]) * scale_rgb
                oa_v = oa[valid_blend, None]
                blended[valid_blend, :3] = np.clip(np.floor(s_bgr + 0.5), 0.0, oa_v).astype(np.uint8)
                blended[valid_blend, 3] = oa[valid_blend].astype(np.uint8)
            out[both] = blended

    meta = (
        float(x0), float(y0), float(L1), float(L2),
        float(d_min - 2.0), float(d_max + 2.0),
        float(min(-0.24, (s_min - 1.5) / L1)),
        float(max(2.22, 1.0 + (s_max - L1 + 1.5) / L2)),
    )
    return (out, np.array([ix0, iy0], dtype=float)), meta


def _split_body_at_waist(body_entry):
    """Split a full-dress body sprite at its waist anchor into seamless torso + skirt layers."""
    (im, off), origin, vec = body_entry
    off = np.asarray(off, dtype=float)
    origin = np.asarray(origin, dtype=float)
    b_int = np.rint(off).astype(int)
    pivot_xy = origin - off + b_int
    wy = float(pivot_xy[1] - b_int[1])
    ys = np.nonzero(im[:, :, 3] > 0)[0]
    if not len(ys) or (wy - float(ys.min())) < 10.0 or (float(ys.max()) - wy) < 14.0:
        return body_entry, None
    h = im.shape[0]
    w_cut = int(round(wy))
    t_end = min(h, w_cut + 2)
    s_beg = max(0, w_cut - 3)
    if t_end <= 2 or h - s_beg <= 2:
        return body_entry, None
    # Keep a 1px zero-alpha bottom guard row on torso so its cut edge feathers
    # bilinearly directly over skirt's solid waist rows (t*C + (1-t)*C == C).
    torso_im = np.zeros((t_end + 1, im.shape[1], 4), dtype=np.uint8)
    torso_im[:t_end] = im[:t_end]
    skirt_im = im[s_beg:].copy()
    overlap = w_cut - s_beg
    if overlap >= 2:
        skirt_im[0] = ((skirt_im[0].astype(np.uint32) * 90 + 127) // 255).astype(np.uint8)
    if overlap >= 3:
        skirt_im[1] = ((skirt_im[1].astype(np.uint32) * 192 + 127) // 255).astype(np.uint8)
    torso_off = off.copy()
    skirt_off = off + np.array([0.0, float(s_beg)], dtype=float)
    return ((torso_im, torso_off), origin, vec), ((skirt_im, skirt_off), origin, (0.0, 0.0))


def _compute_span_nominals(slot_ids):
    step = 2.0 * math.pi / 16.0
    noms = []
    for k in range(16):
        pk = slot_ids[k]
        lo = 0
        while lo < 7 and slot_ids[(k - lo - 1) % 16] == pk:
            lo += 1
        hi = 0
        while hi < 7 and slot_ids[(k + hi + 1) % 16] == pk:
            hi += 1
        noms.append(float(math.remainder((k + 0.5 * (hi - lo)) * step, 2.0 * math.pi)))
    return noms


def _lock_coverage_bytes(pool_entry):
    if pool_entry is None:
        return bytes(6)
    _, _, w, h, raw_bytes = pool_entry
    pix = np.frombuffer(raw_bytes, dtype=np.uint32).reshape(h, w)
    rows = bytearray(6)
    for y in range(6):
        top = max(0, y * h // 6 - 1)
        bot = min(h, (y + 1) * h // 6 + 2)
        mask = 0
        for x in range(6):
            left = max(0, x * w // 6 - 1)
            right = min(w, (x + 1) * w // 6 + 2)
            if pix[top:bot, left:right].any():
                mask |= 1 << x
        rows[y] = mask
    return bytes(rows)


def _turn_mesh(image, pivot, density, angle):
    """Match emit_reg_head_hair_mesh at neutral pitch, in model pixels."""
    h, w = image.shape[:2]
    y, x = np.mgrid[0:h:4j, 0:w:4j]
    x, y = (x - pivot[0]) / density, (y - pivot[1]) / density
    sy = np.sin(angle)
    nx = np.clip(x / max(24, w * .45 / density), -1, 1)
    ht = max(24, pivot[1] / density)
    ny = np.clip((y + .42 * ht) / (.75 * ht), -1, 1)
    t = np.clip((4 - y) / 32, 0, 1)
    dome = np.maximum(0, 1 - .65 * nx**2 - .30 * ny**2)
    x = x * np.cos(angle * .58) + sy * 15.5 * (dome * (.2 + .8*t*t*(3-2*t)) - .2 * (1 - .30*.56**2))
    return np.stack((x, y), axis=2) * (1 + .05 * sy * nx[..., None])


def _mesh_sample(image, mesh):
    """Rasterize both views on the same canvas, retaining source UVs for refinement."""
    h, w = image.shape[:2]
    side = 192
    uv = np.stack(np.mgrid[0:h:4j,0:w:4j][::-1],axis=2)
    mapping = np.full((side,side,2),-2,np.float32)
    for j in range(3):
        for i in range(3):
            for tri in ((0,1,3),(0,3,2)):
                pts = mesh[j:j+2,i:i+2].reshape(4,2)[list(tri)].astype('f')
                tex = uv[j:j+2,i:i+2].reshape(4,2)[list(tri)].astype('f')
                m = cv2.getAffineTransform(pts,tex)
                lo = np.maximum(0,np.floor(pts.min(0)).astype(int))
                hi = np.minimum(side,np.ceil(pts.max(0)).astype(int)+1)
                if np.any(hi <= lo):
                    continue
                yy, xx = np.mgrid[lo[1]:hi[1], lo[0]:hi[0]]
                q = np.stack((xx,yy,np.ones_like(xx)),axis=2) @ m.T
                ok = ((q>=tex.min(0)) & (q<=tex.max(0))).all(axis=2)
                a = q[:,:,0]*3/w-i
                b = q[:,:,1]*3/h-j
                ok &= (a>=b) if tri[1]==1 else (a<b)
                mapping[yy[ok],xx[ok]] = q[ok]
    sample = cv2.remap(image,mapping,None,cv2.INTER_LINEAR)
    gray = cv2.cvtColor(sample,cv2.COLOR_BGRA2GRAY)
    return gray, mapping


def _grid_weights(uv, shape):
    """Barycentric weights for the player's 4x4 mesh and top-left to bottom-right diagonal."""
    h, w = shape[:2]
    x, y = np.clip(uv * (3 / w, 3 / h), 0, 3).T
    i, j = np.minimum(x.astype(int), 2), np.minimum(y.astype(int), 2)
    x, y = x - i, y - j
    rows = np.arange(len(uv))
    v = 4*j + i
    weights = np.zeros((len(uv), 16), np.float32)
    weights[rows, v] = 1 - np.maximum(x, y)
    weights[rows, v + np.where(x >= y, 1, 4)] = np.abs(x-y)
    weights[rows, v + 5] = np.minimum(x, y)
    return weights


def _face_weights(regions, shape, yaw):
    # Sort after mirroring. At a two-eye/profile cut only the near eye survives.
    eyes = sorted((p for p in regions[:2] if p[2] > 0), key=lambda p: p[0])
    labels = ('right',) if len(eyes) == 1 and yaw < 0 else ('left', 'right')
    marks = dict(zip(labels, eyes))
    if regions[2, 2] > 0:
        marks['mouth'] = regions[2]
    return {name: _grid_weights(p[None, :2], shape)[0] for name, p in marks.items()
            if 0 <= p[0] < shape[1] and 0 <= p[1] < shape[0]}


def _bound_turn_grid(mesh, delta):
    """Keep a small or narrow head from folding as the correction fades in."""
    def triangles(g):
        dx = np.diff(g, axis=1)
        dy = np.diff(g, axis=0)
        return np.stack((np.vstack((dx[:-1], dx[1:])),
                         np.vstack((dy[:, 1:], dy[:, :-1]))), axis=-2).reshape(-1, 2, 2)

    # Bound the change of each triangle's local transform, including the fixed neck row.
    base = triangles(mesh)
    if np.any(np.linalg.det(base) <= 0):
        return np.zeros_like(delta)
    change = triangles(np.pad(delta, ((0, 1), (0, 0), (0, 0))))
    strain = np.linalg.norm(np.linalg.solve(base, change), axis=(-2, -1)).max()
    return delta * (.55 / max(.55, strain))


def _fit_turn_faces(offsets, meshes, marks, factor, pair):
    """Jointly align visible landmarks and artwork at the single-face switch."""
    shared = [name for name in marks[0] if name in marks[1]]
    if not shared:
        return
    weights = [np.stack([side[name] for name in shared]).astype(float) for side in marks]
    centers = [w @ mesh.reshape(16, 2) / factor for w, mesh in zip(weights, meshes)]
    target = (centers[0] + centers[1]) * .5

    # Two sets of 12 movable vertices, XY interleaved. Keep flow as a soft
    # prior, penalize local stretch, and pull matching features to their midpoint.
    basis = np.eye(16).reshape(4, 4, 16)
    edges = np.concatenate([np.diff(basis, axis=k).reshape(-1, 16) for k in (0, 1)])[:, :12]
    prior = np.eye(12) + edges.T @ edges
    reg = np.zeros((48, 48))
    rhs = np.zeros(48)
    # Weights assume 110 px artwork on a 192 px canvas and grayscale in [0, 1].
    feature_weight = 80.
    for k in range(2):
        a = weights[k][:, :12]
        flow = offsets[k, :3].reshape(12, 2) / 16.
        idx = slice(k*24, (k+1)*24)
        reg[idx, idx] = np.kron(prior + feature_weight * a.T @ a, np.eye(2))
        rhs[idx] = (flow + feature_weight * a.T @ (target - centers[k])).ravel()

    # Landmark-only fitting can make the outer contour jump. Refine from coarse
    # to fine with the grayscale residual and its derivatives on both meshes.
    delta = np.clip(np.linalg.solve(reg, rhs), -7, 7)
    image_weight = 10.
    for blur in (1.6, 1.2, .8, .6):
        frames, maps = [], []
        for k, (_, image, _) in enumerate(pair):
            mesh = meshes[k].copy()
            mesh[:3] += factor * delta.reshape(2, 3, 4, 2)[k]
            gray, uv = _mesh_sample(image, mesh)
            frames.append(cv2.GaussianBlur(gray.astype('f') / 255, (0, 0), blur))
            maps.append(uv)
        residual = frames[0] - frames[1]
        mask = np.abs(residual) > .01
        jac = np.zeros((mask.sum(), 2, 12, 2), np.float32)
        for k, (_, image, _) in enumerate(pair):
            uv = maps[k][mask]
            w = _grid_weights(uv, image.shape)[:, :12]
            w[uv[:, 0] < 0] = 0
            dy, dx = np.gradient(frames[k])
            grad = np.stack((dx[mask], dy[mask]), axis=1)
            jac[:, k] = w[:, :, None] * grad[:, None, :] * factor * (1-2*k)
        jac = jac.reshape(-1, 48)
        step = np.linalg.solve(reg + image_weight * (jac.T @ jac),
                               rhs - reg @ delta + image_weight * (jac.T @ residual[mask]))
        delta = np.clip(delta + np.clip(step, -2, 2), -7, 7)

    offsets[:, 3] = 0  # The player never displaces the neck row.
    for k, grid in enumerate(delta.reshape(2, 3, 4, 2)):
        offsets[k, :3] = np.rint(_bound_turn_grid(meshes[k] / factor, grid) * 16)


def _turn_offsets(heads, density=1, regions=None):
    """Estimate local correspondence on the source sheets, once at pack time.
    Fit both directions to the renderer's existing 4x4 grid, in pivot space.
    """
    result = np.zeros((16, 2, 4, 4, 2), np.int8)
    for edge in range(16):
        pair = [heads[edge], heads[(edge+1)%16]]
        if pair[0][0] == pair[1][0]:
            continue
        centers = []
        for slot, direction in [(edge,-1), ((edge+1)%16,1)]:
            span = 1
            while span < 8 and heads[(slot+span*direction)%16][0] == heads[slot][0]:
                span += 1
            centers.append(-direction*min(.58,span*np.pi/16))
        # Approximate emit_reg_head_hair_mesh at the slot boundary with
        # neutral pitch. Use the same diagonal for each triangle as the C
        # renderer. Neither these samples nor optical flow run on the MCU.
        frames, meshes = [], []
        factor = 110 * density / max(max(p[1].shape[:2]) for p in pair)
        for (_, image, pivot), angle in zip(pair, centers):
            mesh = _turn_mesh(image, pivot, density, angle) * factor + [96, 143]
            meshes.append(mesh)
            gray, _ = _mesh_sample(image, mesh)
            frames.append(gray)
        # Robust local flow drives each mesh toward the common midpoint.
        # Store bounded signed Q4 displacements, never blended face pixels.
        for k in range(2):
            a,b = frames[k],frames[1-k]
            flow = cv2.calcOpticalFlowFarneback(a,b,None,.5,4,19,5,7,1.5,0)
            for j in range(4):
                for i in range(4):
                    u,v = np.rint(meshes[k][j,i]).astype(int)
                    if not (0 <= u < a.shape[1] and 0 <= v < a.shape[0]):
                        continue
                    patch = np.s_[max(v-16,0):v+17,max(u-16,0):u+17]
                    vectors = flow[patch][a[patch]>35]
                    if len(vectors)>24:
                        delta = np.median(vectors,axis=0)/factor
                        result[edge,k,j,i] = np.rint(np.clip(delta*.5,-7,7)*16)
        if regions is not None:
            yaw = math.remainder((edge + .5) * math.pi / 8, 2 * math.pi)
            marks = [_face_weights(regions[i], heads[i][1].shape, yaw)
                     for i in (edge, (edge + 1) % 16)]
            _fit_turn_faces(result[edge], meshes, marks, factor, pair)
    return result.tobytes()


def _face_regions(head):
    """Register the visible eyes and mouth in the head's untrimmed UV space."""
    marks = head.get('face_regions', {})
    eyes = marks.get('eyes', [])
    if len(eyes) > 2:
        raise ValueError('At most two eye regions per view')
    x, y, r, b = head['rect']
    sx, sy = head.get('scale', (1, 1))
    regions = []
    for box in [*eyes, *([None]*(2-len(eyes))), marks.get('mouth')]:
        if box is None:
            regions.extend((0, 0, 0, 0))
            continue
        l, t, right, bottom = box
        if not (x <= l < right <= r and y <= t < bottom <= b):
            raise ValueError('Face box outside head crop')
        cx = ((l+right)*.5-x)*sx - .5
        cy = ((t+bottom)*.5-y)*sy - .5
        if head.get('mirror'):
            cx = round((r-x)*sx)-1-cx
        regions.extend((cx, cy, (right-l)*sx*.5, (bottom-t)*sy*.5))
    return struct.pack('<12f', *regions)


FACE_LAYERS = ('sclera', 'iris', 'lash', 'brow', 'blink', 'happy', 'smile', 'open', 'round')


def _scaled_texture(image, spec, density):
    layer, pivot, vector = sprite(image, spec)
    if density == 2:
        # Limit shimmer from fine strokes when the player minifies a 2x sprite.
        texels, offset = layer
        layer = (cv2.GaussianBlur(texels, (5, 5), .53), offset)
    return layer, pivot, vector


def _pose_patch(image, head, density):
    """Keep just the aligned expression window, in untrimmed head UVs."""
    (pixels, _), _, _ = _scaled_texture(image, head, density)
    boxes = np.frombuffer(_face_regions(head), '<f4').reshape(3, 4)
    boxes = boxes[boxes[:, 2] > 0]
    if not len(boxes):
        raise ValueError('rest_sheet requires face regions')
    lo = np.maximum(0, np.floor((boxes[:, :2] - boxes[:, 2:]).min(axis=0)).astype(int) - 1)
    hi = np.ceil((boxes[:, :2] + boxes[:, 2:]).max(axis=0)).astype(int) + 2
    return pixels[lo[1]:hi[1], lo[0]:hi[0]], lo


def pack_rig2(profile, views, *, hair_locks=True, expressions=None, neck_mesh=False,
              fold_elbows=False, align_turns=False, perspective_guard=False,
              face_data=None, face_layers=None, layered_views=0,
              waist_split=True, strict=True, face_poses=None, head_density=1,
              body_density=1, front_hair_views=0, wing_pair=None):
    """Pack canonical, pre-baked, zlib-compressed RIG2 bundle ready for Host and ESP32-S31."""
    for flag_val, flag_name in ((neck_mesh, 'neck_mesh'), (fold_elbows, 'fold_elbows'),
                                (align_turns, 'align_turns'), (perspective_guard, 'perspective_guard'),
                                (waist_split, 'waist_split'), (strict, 'strict')):
        if type(flag_val) is not bool:
            raise ValueError(f'{flag_name} must be boolean')
    if len(views) != 16:
        raise ValueError('RIG2 requires 16 views')
    if type(head_density) is not int or head_density not in (1, 2):
        raise ValueError('head_density must be 1 or 2')
    values = _validate_profile(profile)
    pool = []
    pool_index = {}

    def intern_layer(layer):
        image, offset = layer
        if (image.dtype != np.uint8 or image.ndim != 3 or image.shape[2] != 4
                or not all(1 <= n <= 480 for n in image.shape[:2])
                or not np.all(np.abs(np.rint(offset)) <= 480)):
            raise ValueError('Invalid texture dimensions or offset')
        sub, ox, oy, base_int = _trim_layer(image, offset)
        raw_bytes = sub.tobytes()
        key = (ox, oy, sub.shape[1], sub.shape[0], raw_bytes)
        idx = pool_index.get(key)
        if idx is None:
            idx = len(pool)
            if idx >= 1024:
                raise ValueError('Sprite pool exceeds 1024 unique textures')
            pool_index[key] = idx
            pool.append((ox, oy, sub.shape[1], sub.shape[0], raw_bytes))
        return idx, base_int

    expr_indices = []
    for expr_key in ('blink', 'smile', 'talk'):
        layer = (expressions or {}).get(expr_key)
        if layer is None:
            expr_indices.append(EMPTY_SLOT)
        else:
            idx, _ = intern_layer(layer)
            expr_indices.append(idx)

    optional_view_slots = {'hair', 'skirt', 'collar', *OPTIONAL_LOCK_SLOTS}
    heads = []
    head_ids = []
    body_ids = []
    view_lock_ids = []
    front_head_geom = None
    strip_cache = {}
    encoded_views = []

    def intern_limb_strip(u_entry, l_entry, is_arm):
        for seg_name, seg_entry in (('upper', u_entry), ('lower', l_entry)):
            if not seg_entry or seg_entry[0] is None:
                raise ValueError(f'Missing {seg_name} segment for limb strip')
            orig = np.asarray(seg_entry[1], dtype=float)
            vec = np.asarray(seg_entry[2] if len(seg_entry) == 3 else (0.0, 0.0), dtype=float)
            if not np.all(np.abs([orig, vec]) <= 960) or np.linalg.norm(vec) < 1.0:
                raise ValueError(f'Invalid limb bone pivot or endpoint for {seg_name}')
        u_im, u_off = u_entry[0]
        l_im, l_off = l_entry[0]
        cache_key = (
            is_arm,
            u_im.shape, u_im.tobytes(), tuple(np.rint(u_off).astype(int)),
            tuple(np.round(u_entry[1], 3)), tuple(np.round(u_entry[2], 3)),
            l_im.shape, l_im.tobytes(), tuple(np.rint(l_off).astype(int)),
            tuple(np.round(l_entry[1], 3)), tuple(np.round(l_entry[2], 3)),
        )
        cached = strip_cache.get(cache_key)
        if cached is not None:
            return cached
        strip_layer, meta = _build_limb_strip(u_entry, l_entry, is_arm)
        strip_idx, _ = intern_layer(strip_layer)
        res = struct.pack('<H8f', strip_idx, *meta)
        strip_cache[cache_key] = res
        return res

    for view_idx, (covers_arms, raw_parts) in enumerate(views):
        if raw_parts.keys() - set(RIG2_INPUT_SLOTS) or type(covers_arms) is not bool:
            raise ValueError('Invalid view slots or hair flag')
        parts = dict(raw_parts)
        if waist_split and 'skirt' not in parts and parts.get('body') and parts['body'][0] is not None:
            torso_entry, skirt_entry = _split_body_at_waist(parts['body'])
            parts['body'] = torso_entry
            if skirt_entry is not None:
                parts['skirt'] = skirt_entry

        if neck_mesh and not covers_arms and not parts.get('collar'):
            raise ValueError(f'View {view_idx}: neck_mesh requires a collar crop in each visible view')

        if strict and covers_arms:
            has_rear_hair = any(parts.get(k) and parts[k][0] is not None
                                for k in ('hair', 'hair_l', 'hair_c', 'hair_r'))
            if not has_rear_hair:
                raise ValueError(
                    f"View {view_idx}: covers_arms=True requires independent 'hair' or 'hair_l/c/r' "
                    "instead of baking rear hair onto 'head' (pass --allow-legacy only for raw prototypes)"
                )

        slot_blobs = [struct.pack('<B', 1 if covers_arms else 0)]
        cur_lock_ids = [None, None, None, None]  # hair_l, hair_c, hair_r, hair

        for name in RIG2_VIEW_SLOTS:
            entry = parts.get(name)
            if not entry or entry[0] is None:
                if name not in optional_view_slots:
                    raise ValueError(f'View {view_idx}: missing required slot {name}')
                slot_blobs.append(struct.pack('<H', EMPTY_SLOT))
                continue
            layer = entry[0]
            origin = np.asarray(entry[1], dtype=float)
            vector = np.asarray(entry[2] if len(entry) == 3 else (0.0, 0.0), dtype=float)
            if not np.all(np.abs([origin, vector]) <= 960):
                raise ValueError(f'Invalid pivot or vector for {name}')
            idx, base_int = intern_layer(layer)
            pivot_xy = origin - np.asarray(layer[1], dtype=float) + base_int
            ox, oy, w, h, buf = pool[idx]

            if name == 'head':
                head_ids.append(idx)
                below_neck = float((oy + h) - pivot_xy[1]) / head_density
                if strict and covers_arms and below_neck > 26.0:
                    raise ValueError(
                        f"View {view_idx}: 'head' extends {below_neck:.1f}px below neck pivot on "
                        "covers_arms view; separate rear hair from 'head' in the manifest"
                    )
                if view_idx == 0:
                    front_head_geom = (ox, oy, w, h, float(pivot_xy[1]))
                vector = vector / head_density
                if align_turns:
                    heads.append((idx, np.frombuffer(buf, np.uint8).reshape(h, w, 4), pivot_xy - [ox, oy]))
            elif name == 'body':
                body_ids.append(idx)
            elif name == 'hair':
                cur_lock_ids[3] = idx
            elif name in OPTIONAL_LOCK_SLOTS:
                cur_lock_ids[OPTIONAL_LOCK_SLOTS.index(name)] = idx
            elif neck_mesh and name == 'collar':
                u, rim = pivot_xy + vector - (ox, oy)
                if not (1 <= u < w - 1 and 2 <= rim < h - 1):
                    raise ValueError('collar.end must separate skin and rim within the crop')

            slot_blobs.append(struct.pack('<H4f', idx, float(pivot_xy[0]), float(pivot_xy[1]),
                                          float(vector[0]), float(vector[1])))

        for side in ('l', 'r'):
            slot_blobs.append(intern_limb_strip(parts.get(f'{side}_upper'), parts.get(f'{side}_forearm'), True))
        for side in ('l', 'r'):
            slot_blobs.append(intern_limb_strip(parts.get(f'{side}_thigh'), parts.get(f'{side}_shin'), False))

        view_lock_ids.append(cur_lock_ids)
        encoded_views.append(b''.join(slot_blobs))

    head_nom = _compute_span_nominals(head_ids)
    body_nom = _compute_span_nominals(body_ids)
    if front_head_geom is not None:
        _, hy0, hw0, _, hpiv_y = front_head_geom
        above = max(24.0, (hpiv_y - hy0) / head_density)
        head_env = (
            float(min(54.0, max(28.0, hw0 * 0.50 / head_density))),
            float(min(46.0, max(24.0, above * 0.52))),
            float(above * 0.48),
        )
    else:
        head_env = (42.0, 36.0, 36.0)

    coverage_blob = b''.join(
        _lock_coverage_bytes(pool[lid] if lid is not None else None)
        for lids in view_lock_ids
        for lid in lids
    )

    flags = RIG2_CANONICAL_FLAG
    flags |= (1 if hair_locks else 0) | (2 if neck_mesh else 0) | (4 if fold_elbows else 0)
    flags |= (8 if align_turns else 0) | (16 if perspective_guard else 0)
    if face_data is not None:
        if len(face_data) != 12 + 16 * 48:
            raise ValueError('Invalid face table size')
        flags |= 32
    if face_layers is not None:
        if not face_data or not 0 < layered_views <= 0xffff or set(face_layers) != set(FACE_LAYERS):
            raise ValueError('Layered views require a palette and complete face_layers')
        ids = []
        for name in FACE_LAYERS:
            idx, _ = intern_layer(face_layers[name])
            if min(pool[idx][2:4]) < 2:
                raise ValueError(f'Face texture too small: {name}')
            ids.append(idx)
        flags |= 64

    if type(body_density) is not int or body_density not in (1, 2):
        raise ValueError('body_density must be 1 or 2')
    if body_density == 2:
        flags |= RIG2_BODY_2X_FLAG
    if front_hair_views:
        if not 0 < front_hair_views <= 0xffff:
            raise ValueError('Invalid front hair mask')
        flags |= RIG2_FRONT_HAIR_FLAG
    if head_density == 2:
        flags |= RIG2_HEAD_2X_FLAG
    if face_poses is not None:
        if not face_data or len(face_poses) != 16:
            raise ValueError('face_poses requires a face table and 16 view slots')
        pose_ids = []
        for i, pair in enumerate(face_poses):
            if len(pair) != 2 or (any(f is not None for f in pair) and layered_views & (1 << i)):
                raise ValueError('Expected two pose slots per non-layered view')
            pose_ids.extend(intern_layer(f)[0] if f is not None else EMPTY_SLOT for f in pair)
        flags |= RIG2_POSES_FLAG

    if wing_pair is not None:
        layer, pivot, mount = wing_pair
        if not np.all(np.abs([pivot, mount]) <= 480):
            raise ValueError('Invalid wing pivot or mount')
        wing_id, _ = intern_layer(layer)
        flags |= RIG2_WING_PAIR_FLAG

    payload = io.BytesIO()
    payload.write(struct.pack('<19fI', *values, flags))
    payload.write(struct.pack('<3H', *expr_indices))
    payload.write(struct.pack('<H', len(pool)))
    for ox, oy, w, h, raw_bytes in pool:
        payload.write(struct.pack('<2h2H', ox, oy, w, h))
        payload.write(raw_bytes)
    for v_blob in encoded_views:
        payload.write(v_blob)
    payload.write(struct.pack('<16f16f3f', *head_nom, *body_nom, *head_env))
    payload.write(coverage_blob)
    if face_data is not None:
        payload.write(face_data)
    if face_layers is not None:
        payload.write(struct.pack('<10H', layered_views, *ids))
    if face_poses is not None:
        payload.write(struct.pack('<32H', *pose_ids))
    if front_hair_views:
        payload.write(struct.pack('<H', front_hair_views))
    if wing_pair is not None:
        payload.write(struct.pack('<H4f', wing_id, *pivot, *mount))
    if align_turns:
        regions = None
        if face_data is not None:
            # Face boxes use untrimmed texels, the turn mesh uses trimmed sprite UVs.
            regions = np.frombuffer(face_data, '<f4', offset=12).reshape(16, 3, 4).copy()
            regions[:, :, :2] -= np.array([pool[i][:2] for i in head_ids])[:, None, :]
        payload.write(_turn_offsets(heads, head_density, regions))
    raw = payload.getvalue()
    compressed = zlib.compress(raw, level=9)
    return b'RIG2' + struct.pack('<I', len(raw)) + compressed


def _align_expression_to_head(expr_part, expr_spec, head_part, head_spec):
    """Register a front expression overlay in View 0 head's untrimmed local pixel space."""
    (e_im, _), e_piv, _ = expr_part
    (_, _), h_piv, _ = head_part
    if (expr_spec.get('sheet') == head_spec.get('sheet')
            and list(expr_spec.get('anchor', [])) == list(expr_spec['rect'][:2])):
        hx, hy, hr, _ = head_spec['rect']
        hsx, hsy = head_spec.get('scale', (1.0, 1.0))
        ex, ey, er, _ = expr_spec['rect']
        ox = (round((hr - hx) * hsx) - (er - hx) * hsx) if head_spec.get('mirror') else (ex - hx) * hsx
        oy = (ey - hy) * hsy
        return e_im, np.array([ox, oy], dtype=float)
    return e_im, np.asarray(h_piv, dtype=float) - np.asarray(e_piv, dtype=float)


# Existing manifests omit schema. Explicit versions must match even in legacy mode.
MANIFEST_SCHEMA = 'rig2.registered_art/1'
_MANIFEST_FLAGS = {'hair_locks', 'neck_mesh', 'fold_elbows', 'align_turns',
                   'perspective_guard', 'waist_split'}
_RIG2_OPTIONS = _MANIFEST_FLAGS | {'face_palette', 'face_layers', 'expressions',
                                   'head_density', 'body_density', 'wing_pair'}
_MANIFEST_FIELDS = _RIG2_OPTIONS | {'schema', 'id', 'name', 'profile', 'directions',
                                     'views', 'parts', 'defaults'}


def validate_manifest(data):
    """Check the sheet manifest's top-level contract before reading textures."""
    if not isinstance(data, dict):
        raise ValueError('$: expected a registered art manifest object')
    if data.get('schema', MANIFEST_SCHEMA) != MANIFEST_SCHEMA:
        raise ValueError(f"$.schema: expected {MANIFEST_SCHEMA}, got {data['schema']!r}")
    for key in sorted(data.keys() - _MANIFEST_FIELDS):
        match = get_close_matches(key, _MANIFEST_FIELDS, n=1)
        hint = f', did you mean {match[0]!r}?' if match else ''
        raise ValueError(f'$.{key}: unknown field{hint}')
    for key in ('profile', 'views', 'parts', 'defaults', 'face_palette', 'face_layers',
                'expressions', 'wing_pair'):
        if key in ('profile', 'views', 'parts') or key in data:
            if not isinstance(data.get(key), dict):
                raise ValueError(f'$.{key}: expected an object')
    directions = data.get('directions')
    if not isinstance(directions, list) or len(directions) != 16:
        raise ValueError('$.directions: expected 16 direction references')
    for index, key in enumerate(directions):
        if not isinstance(key, str) or key not in data['views']:
            raise ValueError(f'$.directions[{index}]: unknown view {key!r}')
    for key in sorted(_MANIFEST_FLAGS & data.keys()):
        if not isinstance(data[key], bool):
            raise ValueError(f'$.{key}: expected a boolean')
    for key in ('head_density', 'body_density'):
        density = data.get(key, 1)
        if type(density) is not int or density not in (1, 2):
            raise ValueError(f'$.{key}: expected 1 or 2')


def compile_sheet(path, fmt='rig2', *, strict=True, body_density_override=None, dependencies=None):
    """Absolute sheet coordinates. RGB uses blue key, RGBA uses straight alpha."""
    data = json.loads(path.read_text())
    validate_manifest(data)
    if body_density_override is not None:
        if type(body_density_override) is not int or body_density_override not in (1, 2) or fmt != 'rig2':
            raise ValueError('A body density override requires RIG2 and density 1 or 2')
        data['body_density'] = body_density_override

    @lru_cache(None)
    def load(name):
        file = (path.parent / name).resolve()
        if not file.is_relative_to(path.parent.resolve()):
            raise ValueError('Sheet must live alongside the manifest')
        if dependencies is not None:
            dependencies.add(file)
        image = cv2.imread(str(file), cv2.IMREAD_UNCHANGED)
        if image is None or image.dtype != np.uint8 or image.ndim != 3 or image.shape[2] not in (3, 4):
            raise ValueError(f'Expected RGB or RGBA sheet: {file}')
        return image

    @lru_cache(None)
    def part(key):
        spec = data['parts'][key]
        return sprite(load(spec['sheet']), spec)

    if fmt == 'rig1':
        omitted = _RIG2_OPTIONS & data.keys()
        for spec in data['parts'].values():
            omitted.update({'rest_sheet', 'smile_sheet', 'face_regions'} & spec.keys())
        if omitted:
            warnings.warn('RIG1 ignores RIG2 settings: ' + ', '.join(sorted(omitted)),
                          stacklevel=2)
        stream = io.BytesIO()
        write_profile(stream, data['profile'])
        for key in data['directions']:
            view = data['views'][key]
            slots = {**data.get('defaults', {}), **view['slots']}
            write_view(stream, view.get('covers_arms', False),
                       {slot: part(ref) for slot, ref in slots.items() if ref is not None and slot in SLOTS})
        return stream.getvalue()

    if fmt != 'rig2':
        raise ValueError(f'Unsupported format: {fmt}')

    face_data = None
    if 'face_palette' in data:
        if not any(p.get('face_regions') for p in data['parts'].values()):
            raise ValueError('face_palette requires face_regions on a head')
        palette = data['face_palette']
        colors = []
        for name in ('skin', 'lash', 'lip'):
            rgb = palette[name]
            if len(rgb) != 7 or not rgb.startswith('#'):
                raise ValueError('Face colors must use #RRGGBB')
            colors.append(0xff000000 | int(rgb[1:], 16))
        face_data = struct.pack('<3I', *colors)
    face_layers = None
    layered_views = 0
    if 'face_layers' in data:
        face_layers = {key: part(ref)[0] for key, ref in data['face_layers'].items()}
    density = data.get('head_density', 1)

    @lru_cache(None)
    def head_art(ref):
        spec = data['parts'][ref]
        head = {**spec, 'scale': [d * density for d in spec.get('scale', (1, 1))]}
        pair = tuple(_pose_patch(load(head[key]), head, density) if key in head else None
                     for key in ('rest_sheet', 'smile_sheet'))
        return head, _scaled_texture(load(head['sheet']), head, density), pair

    body_density = data.get('body_density', 1)

    @lru_cache(None)
    def body_part(ref):
        spec = data['parts'][ref]
        scaled = {**spec, 'scale': [d * body_density for d in spec.get('scale', (1, 1))]}
        return _scaled_texture(load(spec['sheet']), scaled, body_density)

    views = []
    front_hair_views = 0
    face_poses = []
    for index, key in enumerate(data['directions']):
        view = data['views'][key]
        slots = {**data.get('defaults', {}), **view['slots']}
        if view.get('layered_face', False):
            if not face_layers or not data['parts'][slots['head']].get('face_regions'):
                raise ValueError('layered_face requires face_regions and face_layers')
            layered_views |= 1 << index
        head, primary, pair = head_art(slots['head'])
        face_poses.append(pair)
        if face_data is not None:
            face_data += _face_regions(head)
        if type(view.get('front_hair', False)) is not bool:
            raise ValueError('front_hair must be boolean')
        if view.get('front_hair'):
            if view.get('covers_arms') or not slots.get('hair') or not slots.get('hair_c'):
                raise ValueError('front_hair requires a front view with hair and a separate rear lock')
            front_hair_views |= 1 << index
        pieces = {'head': primary}
        for slot, ref in slots.items():
            if ref is None or slot == 'head':
                continue
            if body_density == 2 and (slot in ('body', 'skirt') or slot.startswith(('l_', 'r_'))
                                     or (slot == 'hair' and view.get('front_hair'))):
                pieces[slot] = body_part(ref)
            else:
                pieces[slot] = part(ref)
        views.append((view.get('covers_arms', False), pieces))

    front_slots = {**data.get('defaults', {}), **data['views'][data['directions'][0]]['slots']}
    head0_ref = front_slots['head']
    expressions = {}
    for expr_key, ref in data.get('expressions', {}).items():
        if ref is not None:
            if density != 1:
                raise ValueError('Front overlays require head_density 1')
            expressions[expr_key] = _align_expression_to_head(
                part(ref), data['parts'][ref], part(head0_ref), data['parts'][head0_ref]
            )

    wing_pair = None
    if 'wing_pair' in data:
        wing = data['wing_pair']
        (pixels, offset), pivot, _ = body_part(wing['part'])
        opacity = wing.get('opacity', 1)
        if not 0 < opacity <= 1:
            raise ValueError('Invalid wing opacity')
        # The sprite pool stores premultiplied BGRA, including translucent accessories.
        light = np.rint(pixels.astype('f') * opacity).astype('u1')
        wing_pair = ((light, offset), pivot, wing['mount'])

    return pack_rig2(
        data['profile'], views,
        hair_locks=data.get('hair_locks', True),
        expressions=expressions,
        neck_mesh=data.get('neck_mesh', False),
        fold_elbows=data.get('fold_elbows', False),
        align_turns=data.get('align_turns', False),
        perspective_guard=data.get('perspective_guard', False),
        face_data=face_data,
        face_layers=face_layers,
        layered_views=layered_views,
        face_poses=face_poses if any(f is not None for pair in face_poses for f in pair) else None,
        head_density=density,
        body_density=body_density,
        front_hair_views=front_hair_views,
        wing_pair=wing_pair,
        waist_split=data.get('waist_split', True),
        strict=strict,
    )


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('manifest', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--format', choices=('rig2', 'rig1'), default='rig2',
                        help='Output container format (default: canonical pre-baked rig2)')
    parser.add_argument('--allow-legacy', action='store_true',
                        help='Allow legacy prototype manifests with unsplit rear head+hair')
    args = parser.parse_args()
    args.output.write_bytes(compile_sheet(args.manifest, fmt=args.format, strict=not args.allow_legacy))
