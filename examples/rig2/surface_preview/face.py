"""Continuous face charts, with a separate ornament and a neutral rest pose."""
import math
import cv2
import numpy as np
from .bindings import CHARTS, head_uv
from .surface import grid, key, project, smooth


class Face:
    def __init__(self, folder):
        clean = cv2.imread(str(folder / 'reverse.png'))
        rest = cv2.imread(str(folder / 'rest.png'))
        flowers = cv2.imread(str(folder / 'vocal.png'))
        # A single native mouth stroke is placed on the cheek, independently
        # from material visibility and blink. Keep its two soft highlights.
        lip = rest[502:534, 351:433]
        alpha = np.clip((205-lip[..., 1].astype('f'))/132, 0, 1)
        alpha = cv2.dilate(alpha, np.ones((4, 2), 'u1'))
        center = cv2.morphologyEx(alpha, cv2.MORPH_CLOSE, np.ones((1, 21), 'u1'))
        alpha = np.maximum(alpha, center*.62)
        self.lip = (alpha[..., None]*[56, 63, 153, 255]).round().astype('u1')
        self.lip_uv = grid([0, 20, 41, 61, 81], [0, 16, 31])
        self.images, self.uv, self.xy = {}, {}, {}
        for name, (left, right, flip, anchor, scale) in CHARTS.items():
            # Only use the matching portion of the closed-eye sheet. This keeps
            # the flower from being painted on both sides of the head.
            a, b = clean[:680, left:right].copy(), rest[:680, left:right]
            if flip:
                a, b = a[:, ::-1].copy(), b[:, ::-1]
            x0, x1 = {'F': (284, 421), 'L': (278, 415),
                      'Q': (330, 456), 'S': (522, 640)}[name]
            a[470:580, x0:x1] = b[470:580, x0:x1]
            # Extend the surrounding skin colour through the original stroke.
            x0, x1 = {'F': (310, 396), 'L': (303, 389),
                      'Q': (350, 436), 'S': (535, 583)}[name]
            line = a[502:535, x0:x1]
            skin = np.median(a[496:502, x0:x1], axis=0)
            line[:] = skin
            opened = key(a)
            # A held blink has its own drawn lashes. Limit the pose to the eyes.
            closed = opened.copy()
            x0, x1 = {'F': (182, 510), 'L': (189, 517),
                      'Q': (240, 526), 'S': (440, 563)}[name]
            closed[315:439, x0:x1] = key(b[315:439, x0:x1])
            self.images[name] = opened, closed
            self.uv[name] = head_uv(name)
            self.xy[name] = (self.uv[name] - anchor)*scale

        # Positive turns can borrow the oblique ear, but a mirrored parting
        # reverses the bangs. Keep the frontal scalp in that material chart.
        self.images['R'] = tuple(self.with_fringe(i) for i in range(2))
        self.uv['R'] = self.uv['Q']

        # Extract the flower from the registered, decorated/undecorated pair.
        box = np.s_[110:381, 522:706]
        cut = flowers[box]
        mask = (cv2.absdiff(cut, clean[box]).max(2)>48).astype('u1')
        mask = cv2.morphologyEx(mask, cv2.MORPH_CLOSE, np.ones((7, 7), 'u1'))
        contours, _ = cv2.findContours(mask, cv2.RETR_EXTERNAL, cv2.CHAIN_APPROX_SIMPLE)
        mask.fill(0)
        cv2.drawContours(mask, [max(contours, key=cv2.contourArea)], -1, 1, -1)
        # The only pixels outside the leaves in the source difference are
        # strands of brown hair. Restrict the registration to foliage and gold.
        keep = ((cut[..., 1].astype(float)+12 > cut[..., 2]) |
                (cut[..., 1].astype(float) > cut[..., 0]+48))
        mask *= cv2.dilate(keep.astype('u1'), np.ones((5, 5), 'u1'))
        self.flower = key(cut)*mask[..., None]
        self.flower_uv = grid(np.linspace(0, 183, 7), np.linspace(0, 270, 8))

    def with_fringe(self, closed):
        original, quarter = self.images['F'][closed], self.images['Q'][closed]
        uv = self.uv['Q']
        # Sample the frontal UV chart once at the oblique key. Coordinates
        # near the hair line are shared by the bangs and eyebrow surface.
        h, w = quarter.shape[:2]
        x, y = np.meshgrid(np.arange(w, dtype='f'), np.arange(h, dtype='f'))
        source = self.uv['F']
        # Remap the forehead in horizontal rings. Vertical alignment stays
        # registered at the temples and follows the tilt of the brows.
        sample = np.empty((h, w, 2), 'f')
        for i in range(h):
            row = np.interp(i, uv[:, 0, 1], np.arange(len(uv)))
            k = min(len(uv)-2, int(row))
            a = uv[k]+(uv[k+1]-uv[k])*(row-k)
            b = source[k]+(source[k+1]-source[k])*(row-k)
            sample[i, :, 0] = np.interp(x[i], a[:, 0], b[:, 0])
            sample[i, :, 1] = i+np.interp(x[i], a[:, 0], b[:, 1]-a[:, 1])
        cap = cv2.remap(original, sample, None, cv2.INTER_LINEAR)
        blend = (smooth((x-210)/70)*smooth((560-x)/55)*smooth((350-y-25*smooth((425-x)/80))/12))[...,None]
        return (blend*cap+(1-blend)*quarter).round().astype('u1')

    @staticmethod
    def between(angle):
        side = 1 if angle >= 0 else -1
        yaw = min(90, abs(math.degrees(angle)))
        if yaw < 28:
            return side, ('F' if side > 0 else 'L'), 'Q', yaw/28
        return side, 'Q', 'S', (yaw-28)/62

    def draw(self, canvas, head, mimic):
        side, a, b, t = self.between(head['yaw'])
        xy = (1-t)*self.xy[a] + t*self.xy[b]
        uv = self.uv[a]
        x, y = uv.transpose(2, 0, 1)
        # Per-vertex material transition: the far eye moves to the skin
        # boundary and disappears before the bangs rotate into profile.
        # Stagger which material is visible as it goes around the skull.
        across = np.linspace(-1, 1, x.shape[1])[None, :]
        weight = smooth((t-.34+.17*across+.04*np.cos(y/110))/.30)
        if a == 'Q':
            # The far eye and the curls beyond the jaw leave through different edges.
            weight[5:10, 9:12] = smooth((t-.36)/.16)
            weight[5:11, 12:] = smooth((t-.20)/.22)
            weight[5:, 13:] = smooth((t-.22)/.24)
            weight[10:, 10:13] = smooth((t-.25)/.22)
            weight[10:, 6:10] = smooth((t-.32)/.23)
            weight[4:9, 4:8] = smooth((t-.55)/.28)
            # Preserve a broad cheek while progressively foreshortening the far eye.
            extra = 1.15*t*(1-t)
            xy[5:10, 8:12, 0] += extra*(xy[5:10, 12:13, 0]-xy[5:10, 8:12, 0])
        else:
            weight[4:9, 4:8] = smooth((t-.40)/.34)
            weight[5:9, 9:13] = smooth((t-.41)/.28)
        # Partial blinks move the lash line down without double-exposing it.
        lid = float(mimic['blink'])
        closed = int(lid > .72)
        if not closed:
            xy[4:8, 4:13, 1] += lid*np.array([3.7, 7.6, 4, 0])[:, None]
        xy[..., 0] *= side
        xy[..., 1] += np.sin(head['pitch'])*7 * smooth((-xy[..., 1])/30) * smooth((88+xy[..., 1])/30)
        pos = project(xy, head['pivot'], head['scale'], head['roll'])
        z = head['skull']['z'] - 2 - 5*smooth(1-abs(xy[..., 0])/39)
        if side > 0:
            a, b = ('R' if a == 'Q' else a), ('R' if b == 'Q' else b)
        canvas.mesh(pos, z, self.images[a][closed], uv, self.images[b][closed],
                    self.uv[b], weight)
        # Track the line endpoints from the landmarks rather than hand off
        # the face when the quieter profile sheet becomes visible.
        lip_center = xy[11, 8].copy()
        lip_center[1] -= .25
        turn = abs(head['yaw'])
        lip_xy = (self.lip_uv-[41, 16])*[.134*(1-.47*(1-math.cos(turn))), .135]
        lip_xy[..., 1] += lip_xy[..., 0]*math.sin(1.7*head['yaw'])*.14
        lip_pos = project(lip_xy+lip_center, head['pivot'], head['scale'], head['roll'])
        canvas.mesh(lip_pos, head['skull']['z']-9, self.lip, self.lip_uv)
        self.ornament(canvas, head)
        return pos

    def ornament(self, canvas, head):
        # Move the same pin across the temple and narrow it at tangency.
        yaw = math.degrees(head['yaw'])
        opacity = 1-smooth((yaw-13)/14)
        if opacity <= 0:
            return
        knots = [-90, -28, 0, 28, 43]
        cx = np.interp(yaw, knots, [8, 24.4, 29.2, 35, 36])
        width = np.interp(yaw, knots, [1.12, 1.04, 1, .55, .15])
        local = (self.flower_uv-[85, 153])*[.134*width, .132] + [cx, -48]
        pos = project(local, head['pivot'], head['scale'], head['roll'])
        canvas.mesh(pos, head['skull']['z']-10, self.flower, self.flower_uv, opacity=opacity)
