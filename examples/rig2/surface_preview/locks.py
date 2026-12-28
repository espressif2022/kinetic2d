"""Skin the uncut rear curls and two independently rooted front tendrils."""
import math
import cv2
import numpy as np

from .hair import HairChainSpec, HairSimulation
from .surface import grid, key, project, smooth


class Locks:
    def __init__(self, folder):
        self.texture = key(cv2.imread(str(folder / 'curls.png')))
        self.rear = grid(np.linspace(10, 1082, 27), np.linspace(16, 844, 23))
        self.fore = [grid(np.linspace(l, r, 7), np.linspace(177, 728, 15))
                     for l, r in [(1144, 1315), (1494, 1654)]]
        specs = [HairChainSpec(length, phase, stiffness)
                      for length, phase, stiffness in [
                          (73, .3, .26), (95, 1.6, .42), (102, 2.4, .7),
                          (94, 3.2, .44), (77, 4.4, .23), (51, .8, .51), (51, 4, .57)]]
        self.sim = HairSimulation(specs)

    @staticmethod
    def roots(head):
        yaw = head['yaw']
        # Keep front and rear roots fixed to the skull in character space.
        xs = np.linspace(-25, 25, 5)*(.38+.62*math.cos(yaw)) - 10*math.sin(yaw)
        ears = np.array([-22, 22])*math.cos(yaw) + 2*math.sin(yaw)
        local = np.column_stack((np.r_[xs, ears], [-38]*5+[-23]*2))
        return project(local[None], head['pivot'], head['scale'], head['roll'])[0]

    def step(self, head):
        return self.sim.step(self.roots(head), math.degrees(head['yaw']),
                             math.degrees(head['roll']), dt=1/30)

    @staticmethod
    def offset(deltas, guide, drop):
        # Smoothly skin adjacent guide chains. Both coordinates are normalized.
        column = np.clip(guide, 0, 1)*(deltas.shape[0]-1)
        row = np.clip(drop, 0, 1)*(deltas.shape[1]-1)
        i = np.minimum(column.astype(int), deltas.shape[0]-2)
        j = np.minimum(row.astype(int), deltas.shape[1]-2)
        x = smooth(column-i)[..., None]
        y = (row-j)[..., None]
        left = (1-y)*deltas[i, j]+y*deltas[i, j+1]
        right = (1-y)*deltas[i+1, j]+y*deltas[i+1, j+1]
        return left + x*(right-left)

    def draw(self, canvas, head, body, deltas):
        yaw = head['yaw']
        s, c = math.sin(yaw), math.cos(yaw)
        x, y = self.rear.transpose(2, 0, 1)
        across = (x-527)/512
        drop = (y-185)/615
        # The same illustrated mass rotates behind the ear. Depth offsets
        # are small near the roots and approach the full fall at the tips.
        fan = smooth((y-245)/320)
        half_width = (99+6*fan)*(.40+.60*c)
        back = 9+21*smooth((y-188)/358)
        lx = across*half_width - s*back
        far = smooth((s*across-.04)/.52)
        lx -= s*np.clip((s*across+.6)/1.7, 0, 1)*(16+9*fan)
        ly = (y-375)*.201 + 13*(1-c)*np.abs(across)*fan + 21*far*smooth((y-175)/312)
        local = np.stack([lx, ly], -1)
        tilt = head['roll']*(1-.85*smooth(drop))
        pos = project(local, head['pivot'], head['scale'], tilt)
        pos += self.offset(deltas[:5], .5+.51*across,
                           drop + .19*np.abs(across)*smooth(drop))
        depth = body['shirt']['z'] + 14 + 53*smooth((ly+32)/45) + 21*across*s
        canvas.mesh(pos, depth, self.texture, self.rear)

        roots = self.roots(head)
        for i, uv in enumerate(self.fore):
            sign = 2*i-1
            along = (uv[..., 1]-190)/524
            far = smooth((sign*s-.38)/.55)
            dx = (uv[..., 0]-[1275, 1541][i])*.097
            dy = (uv[..., 1]-190)*.128
            lx = dx*(1-.5*far)+sign*4.5*smooth(along) + 7*s*smooth(along)
            near = np.stack([lx, dy], -1)
            tilt = head['roll']*(1-.82*smooth(along))
            pos = project(near, roots[5+i], head['scale'], tilt)
            pos += .71*self.offset(deltas[5:], np.full_like(along, float(i)), along)
            depth = head['skull']['z']+7+far*68+3*smooth(along)
            canvas.mesh(pos, depth, self.texture, uv, opacity=1-far)
