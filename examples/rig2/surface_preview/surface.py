"""Two-chart textured surfaces in the host player's pixel / depth space."""
import ctypes as ct
from pathlib import Path
import cv2
import numpy as np


def smooth(t):
    t = np.clip(t, 0, 1)
    return t*t*(3-2*t)


def grid(xs, ys):
    return np.stack(np.meshgrid(xs, ys), -1).astype('f')


def project(points, origin, scale, angle):
    x, y = points.transpose(2, 0, 1)
    c, s = scale*np.cos(angle), scale*np.sin(angle)
    return np.stack([x*c-y*s, x*s+y*c], -1) + origin


def key(image):
    """Same blue matte as registered_art.sprite, before any resampling."""
    b, g, r = cv2.split(image.astype('f'))
    other = np.maximum(g, r)
    alpha = np.clip(255 - (b-other)*1.1, 0, 255)
    alpha[alpha < 28] = 0
    return np.minimum(np.dstack([np.minimum(b, other), g, r, alpha]),
                      alpha[:, :, None]).round().astype('u1')


class Map(ct.Structure):
    _fields_ = [('w', ct.c_int), ('h', ct.c_int), ('p', ct.c_void_p), ('d', ct.c_void_p)]

    @classmethod
    def wrap(cls, image, distances):
        if (image.dtype != np.uint8 or image.ndim != 3 or image.shape[2] != 4
                or min(image.shape[:2]) < 2 or not image.flags.c_contiguous):
            raise ValueError('Expected a contiguous premultiplied BGRA texture')
        if distances is None:
            return cls(image.shape[1], image.shape[0], image.ctypes.data, None)
        if id(image) not in distances:
            mask = (image[..., 3] >= 128).astype('u1')
            def distance(m):
                return cv2.distanceTransform(m, cv2.DIST_L2, 5)
            distances[id(image)] = image, distance(mask) - distance(1-mask)
        return cls(image.shape[1], image.shape[0], image.ctypes.data,
                   distances[id(image)][1].ctypes.data)


def check_winding(pos):
    """Both triangles must retain the same winding throughout the surface."""
    a, b = pos[:-1, :-1], pos[:-1, 1:]
    c, d = pos[1:, 1:], pos[1:, :-1]
    def area(p, q):
        return p[..., 0]*q[..., 1]-p[..., 1]*q[..., 0]
    triangles = np.stack((area(b-a, c-a), area(c-a, d-a)))
    if not (np.all(triangles > 0) or np.all(triangles < 0)):
        raise ValueError(f'Folded or degenerate {pos.shape[:2]} surface')


class Canvas:
    def __init__(self, library, ss=3):
        draw = ct.CDLL(str(Path(library).resolve())).draw
        draw.argtypes = [ct.c_int, ct.c_int, ct.c_void_p, ct.c_void_p, Map, Map,
                         ct.c_void_p, ct.c_int, ct.c_int, ct.c_float]
        draw.restype = None
        self._draw = draw
        self.ss = ss
        self.distances = {}

    def start(self, bgr, z):
        h, w, c = bgr.shape
        if z.shape != (h, w) or c != 3 or bgr.dtype != np.uint8:
            raise ValueError('Bad stage color / depth planes')
        self.size = (w, h)
        self.rgb = cv2.resize(bgr, (w*self.ss, h*self.ss), interpolation=cv2.INTER_NEAREST)
        self.z = cv2.resize(z.astype('f'), (w*self.ss, h*self.ss), interpolation=cv2.INTER_NEAREST)

    def mesh(self, pos, depth, image, uv, peer=None, uv_peer=None, mix=0, opacity=1):
        if opacity <= 0:
            return
        check_winding(pos)
        cache = None if peer is None else self.distances
        if peer is None:
            peer, uv_peer, mix = image, uv, 0
        verts = np.empty((*pos.shape[:2], 8), 'f')
        verts[..., :2] = pos*self.ss
        verts[..., 2] = depth
        verts[..., 3:5] = uv
        verts[..., 5:7] = uv_peer
        verts[..., 7] = mix
        if not np.isfinite(verts).all():
            raise ValueError('Non-finite vertex')
        self._draw(*self.rgb.shape[1::-1], self.rgb.ctypes.data, self.z.ctypes.data,
                   Map.wrap(image, cache), Map.wrap(peer, cache), verts.ctypes.data, *verts.shape[:2], opacity)

    def finish(self):
        return cv2.resize(self.rgb, self.size, interpolation=cv2.INTER_AREA)
