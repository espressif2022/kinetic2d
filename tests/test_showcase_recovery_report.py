"""The on-board recovery gate must reject either framebuffer lock timeout."""
import unittest

from projects.common.tests.check_showcase_recovery import verify


class RecoveryGate(unittest.TestCase):
    def test_lock_timeouts_fail_independently(self):
        for tag in ('QuickFaceShowcase', 'RosterApp'):
            events = ['Catalog loaded:', 'parallax rendered after failed start',
                      'Load 3 failed; keeping model 0', 'Skipping failing action 1 on model 0',
                      'Load 1 failed; keeping model 0', 'Skipping failing action 1 on model 0',
                      'Loaded [3/15]', 'same bundle restarted action after failed start (2 -> 3)']
            for iris, render in [(0, 0), (1, 0), (0, 1)]:
                with self.subTest(tag=tag, iris=iris, render=render):
                    stats = ('LCD DMA done=10 iris_frames=2 model_err=2 action_skip=2 '
                             f'iris_timeout={iris} lock_timeout={render} dma_timeout=0 '
                             'submit_err=0 sync_err=0')
                    lines = [f'{tag}: {line}' for line in [*events, stats]]
                    if iris or render:
                        with self.assertRaises(AssertionError):
                            verify(lines, tag)
                    else:
                        self.assertEqual(verify(lines, tag)['done'], 10)
