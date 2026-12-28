"""Numerical checks for the screen-space hair simulation."""

import math
import unittest

import numpy as np

from .hair import HairChainSpec, HairSimulation


ROOTS = np.array([[220, 140], [210, 130], [240, 122], [255, 130], [265, 145]])
SPECS = (
    HairChainSpec(40, stiffness=0.72),
    HairChainSpec(55, stiffness=0.64),
    HairChainSpec(72, stiffness=0.50),
    HairChainSpec(90, stiffness=0.37),
    HairChainSpec(105, stiffness=0.26),
)


class HairSimulationTests(unittest.TestCase):
    def test_curled_link_lengths_and_roots_are_preserved(self):
        for samples in (5, 6):
            with self.subTest(samples=samples):
                t = np.linspace(0, 1, samples)
                straight = np.column_stack((np.zeros_like(t), 100 * t))
                curve = np.column_stack((12 * np.sin(math.tau * t), 64 * t))
                rest = np.stack((curve, straight))
                expected = np.linalg.norm(np.diff(rest, axis=1), axis=2)
                specs = (HairChainSpec(80, 1.3, 0.2, curve), HairChainSpec(100))
                sim = HairSimulation(specs, samples)
                for frame in range(90):
                    roots = ROOTS[:2] + [43 * math.sin(frame / 8), 15 * math.cos(frame / 7)]
                    offsets = sim.step(roots, 170 + 6 * frame, 21 * math.sin(frame / 7))
                    actual = np.linalg.norm(np.diff(rest + offsets, axis=1), axis=2)
                    self.assertEqual(offsets.shape, (2, samples, 2))
                    np.testing.assert_array_equal(offsets[:, 0, :], np.zeros((2, 2)))
                    np.testing.assert_allclose(actual, expected, atol=5e-13, rtol=0)

    def test_idle_air_motion_has_soft_staggered_tips(self):
        sim = HairSimulation(SPECS, seed=0)
        replay = HairSimulation(SPECS, seed=0)
        other_seed = HairSimulation(SPECS, seed=13)
        tips = []
        different_tips = []
        for _ in range(360):
            offsets = sim.step(ROOTS, 10, 0)
            np.testing.assert_array_equal(offsets, replay.step(ROOTS, 10, 0))
            tips.append(offsets[:, -1, :])
            different_tips.append(other_seed.step(ROOTS, 10, 0)[:, -1, :])
        tips = np.array(tips)
        peaks = np.linalg.norm(tips[30:], axis=2).max(axis=0)
        self.assertTrue(np.all((3 <= peaks) & (peaks <= 6)), peaks)
        self.assertLess(np.linalg.norm(np.diff(tips, axis=0), axis=2).max(), 1)
        self.assertGreater(np.abs(tips[:, 0, 0] - tips[:, 1, 0]).max(), 1)
        self.assertGreater(np.abs(tips - different_tips).max(), 1)

    def test_dance_response_keeps_tips_in_frame_to_frame_range(self):
        sim = HairSimulation(SPECS)
        tips = []
        for t in np.arange(240) / 30:
            roots = ROOTS + [16 * np.sin(5.1 * t + 0.8), 4 * np.cos(5.1 * t)]
            yaw = 34 * np.sin(math.tau * 0.8 * t)
            roll = 7 * np.sin(math.tau * 0.8 * t + 0.9)
            tips.append(sim.step(roots, yaw, roll)[:, -1, :])
        tips = np.array(tips)
        peaks = np.linalg.norm(tips, axis=2).max(axis=0)
        self.assertTrue(np.all((8 <= peaks) & (peaks <= 17)), peaks)
        self.assertLess(np.linalg.norm(np.diff(tips, axis=0), axis=2).max(), 3)

    def test_drag_trails_the_root_and_returns_after_motion_stops(self):
        sim = HairSimulation((HairChainSpec(85),), air_strength=0)
        root = ROOTS[:1].astype(float)
        for _ in range(30):
            sim.step(root, 0, 0)
        for _ in range(12):
            root[0, 0] += 3
            driven = sim.step(root, 0, 0)
        self.assertLess(driven[0, -1, 0], -2)
        for _ in range(65):
            rest = sim.step(root, 0, 0)
        self.assertLess(np.linalg.norm(rest), 0.02)

    def test_yaw_wrap_is_continuous(self):
        wrapped = HairSimulation(SPECS, air_strength=0)
        unwrapped = HairSimulation(SPECS, air_strength=0)
        for yaw in np.linspace(130, 800, 180):
            actual = wrapped.step(ROOTS, (yaw + 180) % 360 - 180, 0)
            expected = unwrapped.step(ROOTS, yaw, 0)
            np.testing.assert_allclose(actual, expected, atol=2e-13, rtol=0)

    def test_cut_and_timing_gap_clear_velocity_and_rebase_pose(self):
        for trigger in ("cut", "gap", "reset"):
            with self.subTest(trigger=trigger):
                sim = HairSimulation(SPECS)
                for frame in range(30):
                    offsets = sim.step(ROOTS + [2 * frame, 0], 6 * frame, 6)
                self.assertGreater(np.linalg.norm(offsets), 10)
                if trigger == "reset":
                    sim.reset()
                roots = ROOTS - [140, 84]
                offsets = sim.step(
                    roots, -135, -10,
                    dt=0.2 if trigger == "gap" else 1 / 30,
                    cut=trigger == "cut",
                )
                fresh = HairSimulation(SPECS)
                np.testing.assert_array_equal(offsets, fresh.step(roots, -135, -10))
                np.testing.assert_array_equal(offsets, np.zeros_like(offsets))
                np.testing.assert_array_equal(sim.step(roots, -135, -10), fresh.step(roots, -135, -10))


if __name__ == "__main__":
    unittest.main()
