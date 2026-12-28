"""Two aligned garment charts, one deforming surface with separate chest/hip motion."""
import math

import cv2
import numpy as np

from .surface import grid, key, project, smooth


# Left silhouette, strap, neckline, centre seam, darts and folds. Coordinates
# are in costume.png. Anchor and sleeve centres are independent of the skirt box.
DRESS = [
    (110, [180,224,260,282,320,356,391,421,469], [786,804,815,825,863,896,912,929,960]),
    (150, [185,224,250,276,320,362,392,417,458], [785,798,807,817,860,895,915,930,964]),
    (176, [171,198,239,279,321,361,398,439,464], [784,805,833,861,896,914,925,939,972]),
    (211, [167,188,241,282,321,363,397,449,469], [778,799,817,860,927,941,949,961,993]),
    (242, [184,207,249,281,321,364,396,431,449], [787,803,818,873,949,960,969,981,1000]),
    (280, [187,214,254,283,321,362,389,424,447], [790,814,837,889,960,971,979,986,1004]),
    (343, [210,233,265,288,322,359,378,404,432], [814,835,850,914,951,960,966,976,998]),
    (412, [198,227,255,280,322,366,385,412,440], [795,827,852,899,943,950,959,973,1000]),
    (436, [145,189,223,273,324,371,420,457,490], [743,790,826,899,962,974,982,993,1026]),
    (470, [102,141,195,262,323,384,449,494,532], [701,755,823,885,963,988,998,1010,1046]),
    (522, [45,97,172,250,320,370,438,536,593],   [679,731,789,874,954,987,1006,1026,1050]),
    (579, [12,48,160,224,320,400,482,593,619],   [650,689,762,839,925,978,1020,1043,1092]),
    (653, [8,29,111,181,311,426,526,603,627],    [642,670,734,815,918,987,1039,1074,1108]),
    (707, [7,29,90,185,307,409,510,588,632],     [640,672,742,806,920,978,1030,1081,1102]),
    (750, [15,63,122,178,316,418,509,574,627],   [645,688,756,832,901,955,999,1053,1100]),
    (789, [16,66,112,180,314,438,507,569,631],   [651,676,744,832,911,950,991,1045,1098]),
]


class Outfit:
    def __init__(self, folder):
        self.art = key(cv2.imread(str(folder / 'costume.png')))
        self.neck = key(cv2.imread(str(folder / 'atlas.png'))[191:200, 680:729])
        self.front, self.side = [np.array([[[x, row[0]] for x in row[i]] for row in DRESS], 'f')
                                 for i in [1, 2]]
        self.back_uv = grid([0, 12, 24, 36, 48], [0, 3, 7])

    def draw(self, canvas, frame, head):
        body = frame['torso']
        sign = 1 if body['yaw'] >= 0 else -1
        front = self.front.copy()
        if sign < 0:
            front = self.front[:, ::-1].copy()
        a = (front-[320, 422])*[sign*.3, .278]
        b = (self.side-[893, 422])*[.3, .278]
        y = a[..., 1]
        b[..., 0] += 7.0 * smooth(-y/54)
        # Allow the upper dress to turn with the shoulders, blending through
        # a common waist ring. The hem carries the player's skirt inertia.
        yaw = abs(body['yaw']) + sign*(
            (body['chestYaw']-body['yaw'])*smooth(-y/50)
            + (body['pelvisYaw']-body['yaw'])*smooth(y/68))
        fraction = np.clip(yaw/(math.pi/2), 0, 1)
        u = np.linspace(-1, 1, a.shape[1])[None, :]
        t = smooth(fraction)
        xy = (1-t[..., None])*a + t[..., None]*b
        xy[..., 0] *= sign
        xy[..., 0] += frame['stage']['skirt']*np.maximum(0, y*.015)**2*1.25
        xy[..., 0] += sign*2.0*np.sin(fraction*math.pi)*(1-u*u)
        # Shoulder/back and neckline enter profile at different angles.
        mix = smooth((fraction-.37-.15*u-.035*np.sin(y/24))/.34)
        pos = project(xy, body['waist'], body['scale'], body['tilt'])
        depth = body['shirt']['z']-np.clip((y-4)*.65, 0, 26)
        canvas.mesh(pos, depth, self.art, front, self.art, self.side, mix)

        # Join the painted neck at the top hem directly to the jaw. The
        # avatar's original collar sprite provides the skin under the chin.
        rim = pos[1, 4]
        axis = np.array([math.cos(body['tilt']), math.sin(body['tilt'])])
        jaw = project(np.array([[[5*math.sin(head['yaw']), -13]]]),
                      head['pivot'], head['scale'], head['roll'])[0, 0]
        p = np.linspace(0, 1, 3)[:, None, None]
        centers = jaw + p*(rim-jaw)
        strip = centers + np.linspace(-1, 1, 5)[None, :, None]*axis*body['scale']*(7.3+p*1.2)
        canvas.mesh(strip, body['shirt']['z']+1, self.neck, self.back_uv)
