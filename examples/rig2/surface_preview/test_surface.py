"""Check the authored correspondence without requiring a host build or video."""
import math
from pathlib import Path
import unittest

import numpy as np

from .face import Face
from .locks import Locks
from .outfit import Outfit
from .surface import check_winding, grid


class Recorder:
    def __init__(self):
        self.calls = []

    def mesh(self, pos, depth, image, uv, peer=None, uv_peer=None, mix=0, opacity=1):
        check_winding(pos)
        check_winding(uv)
        if peer is not None:
            check_winding(uv_peer)
        self.calls.append((pos, image, mix))


class SurfaceTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        art = Path('examples/rig2/ningxiaoyou')
        cls.face = Face(art)
        cls.locks = Locks(art)
        cls.outfit = Outfit(art)

    def sample(self, degrees, blink=0):
        angle = math.radians(degrees)
        head = dict(yaw=angle, pivot=[240, 126], pitch=-.07, roll=-.05,
                    scale=.76, skull={'z': -27})
        body = dict(yaw=angle, waist=[240, 188], chestYaw=angle, pelvisYaw=angle,
                    scale=.76, tilt=.02, shirt={'z': 0})
        out = Recorder()
        self.outfit.draw(out, {'torso': body, 'stage': {'skirt': 0}}, head)
        self.locks.draw(out, head, body, self.locks.step(head))
        self.face.draw(out, head, {'blink': blink})
        return out.calls

    def test_turn_without_foldover(self):
        self.locks.sim.reset()
        for degree in range(-90, 91):
            self.sample(degree, [0, .72, 1][degree % 3])

    def test_lip_is_independent_of_blink_and_chart(self):
        def mouth(degree, blink):
            call, = (p for p, tex, _ in self.sample(degree, blink) if tex is self.face.lip)
            return call
        for key in [-56.25, -28, 0, 28, 56.25]:
            with self.subTest(key=key):
                np.testing.assert_allclose(mouth(key-.001, 1), mouth(key+.001, 0), atol=.01)

    def test_chart_handoff_matches(self):
        for sign in [-1, 1]:
            incoming = self.sample(sign*(28-.0001))
            outgoing = self.sample(sign*(28+.0001))
            a, b = [next((p, w) for p, _, w in calls if p.shape[:2] == self.face.uv['Q'].shape[:2])
                    for calls in (incoming, outgoing)]
            np.testing.assert_allclose(a[0], b[0], atol=.001)
            np.testing.assert_equal(a[1], 1)
            np.testing.assert_equal(b[1], 0)

    def test_mirrored_grid_allowed_but_fold_rejected(self):
        points = grid([0, 1, 2], [0, 1, 2])
        check_winding(points[:, ::-1])
        points[1, 1] = [2.1, 1]
        with self.assertRaises(ValueError):
            check_winding(points)
