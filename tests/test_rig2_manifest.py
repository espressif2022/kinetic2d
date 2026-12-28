"""Registered-art source contract, including unversioned example projects."""
import json
import math
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import zlib

import numpy as np

from tools.rig2 import registered_art as art
from tools.rig2.registered_art import compile_sheet, validate_manifest

EXAMPLES = Path(__file__).resolve().parents[1] / 'examples' / 'rig2'
CONCERT = EXAMPLES / 'ningxiaoyou' / 'concert.json'


class ManifestTests(unittest.TestCase):
    def test_example_manifests(self):
        for path in (CONCERT, CONCERT.with_name('citrus.json'),
                     CONCERT.with_name('manifest.json'), EXAMPLES / 'xiaoyou' / 'manifest.json'):
            with self.subTest(path=path):
                data = json.loads(path.read_bytes())
                validate_manifest(data)
                validate_manifest(dict(data, schema='rig2.registered_art/1'))

    def test_wrong_manifest_fails_before_texture_io(self):
        data = json.loads(CONCERT.read_bytes())
        data['body_densitiy'] = data.pop('body_density')
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'manifest.json'
            path.write_text(json.dumps(data))
            with self.assertRaisesRegex(ValueError, r'\$\.body_densitiy.*body_density'):
                compile_sheet(path)
            for schema in ('motion.scene/1', 'rig2.registered_art/2', None):
                path.write_text(json.dumps(dict(data, schema=schema)))
                with self.subTest(schema=schema), self.assertRaisesRegex(ValueError, r'\$\.schema'):
                    compile_sheet(path, fmt='rig1', strict=False)

    def test_field_diagnostics(self):
        data = json.loads(CONCERT.read_bytes())
        for key, value in [('body_density', True), ('hair_locks', 'false'), ('parts', [])]:
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, rf'\$\.{key}'):
                validate_manifest({**data, key: value})
        data['directions'][4] = 'missing'
        with self.assertRaisesRegex(ValueError, r'\$\.directions\[4\].*missing'):
            validate_manifest(data)

    def test_rig1_warns_about_lost_features(self):
        with self.assertWarnsRegex(UserWarning, 'RIG1.*rest_sheet.*wing_pair'):
            self.assertEqual(compile_sheet(CONCERT, fmt='rig1')[:4], b'RIG1')


class TurnAlignmentTests(unittest.TestCase):
    def test_transparent_rgb_does_not_change_alignment_samples(self):
        image = np.zeros((32, 32, 4), dtype=np.uint8)
        image[8:24, 8:24] = (80, 120, 200, 180)
        mesh = np.stack(np.mgrid[0:32:4j, 0:32:4j][::-1], axis=2)

        def sample():
            (pixels, _), _, _ = art.sprite(image, dict(rect=[0, 0, 32, 32], anchor=[16, 16]))
            return art._mesh_sample(pixels, mesh)[0]

        clean = sample()
        self.assertTrue(clean.any())
        image[image[:, :, 3] == 0, :3] = 255
        np.testing.assert_array_equal(sample(), clean)

    def test_profile_cuts_in_example_models(self):
        for name in ('xiaoyou', 'ningxiaoyou'):
            with self.subTest(name=name), patch.object(
                    art, '_turn_offsets', wraps=art._turn_offsets) as capture:
                bundle = compile_sheet(EXAMPLES / name / 'manifest.json')
                heads, density, regions = capture.call_args.args
                table = np.frombuffer(zlib.decompress(bundle[8:])[-1024:], np.int8).reshape(16, 2, 4, 4, 2)
                nominal = art._compute_span_nominals([head[0] for head in heads])
                for edge in (2, 13):  # +56.25 and -56.25 degrees
                    yaw = (edge + .5) * np.pi / 8
                    before, after = [], []
                    for side, slot in enumerate((edge, edge + 1)):
                        _, image, pivot = heads[slot]
                        angle = math.remainder(yaw - nominal[slot], 2*np.pi)
                        mesh = art._turn_mesh(image, pivot, density, angle)
                        correction = table[edge, side].astype(float) / 16
                        self.assertFalse(correction[3].any())
                        # Sample the mouth independently on the player's two triangles.
                        u, v = regions[slot, 2, :2] * 3 / image.shape[1::-1]
                        i, j = int(u), int(v)
                        x, y = u - i, v - j
                        for points, g in ((before, mesh), (after, mesh + correction)):
                            points.append((1-max(x, y)) * g[j, i] + min(x, y) * g[j+1, i+1]
                                          + max(x-y, 0) * g[j, i+1] + max(y-x, 0) * g[j+1, i])
                    gap = np.linalg.norm(before[0] - before[1])
                    self.assertGreater(gap, 1)
                    self.assertLess(np.linalg.norm(after[0] - after[1]), .75 * gap)

    def test_mirrored_eyes_and_profile_visibility(self):
        boxes = np.array([[21, 10, 2, 2], [9, 10, 2, 2], [0, 0, 0, 0]])
        both = art._face_weights(boxes, (30, 30), .8)
        self.assertLess(both['left'].argmax(), both['right'].argmax())
        boxes[1] = 0
        self.assertEqual(set(art._face_weights(boxes, (30, 30), .8)), {'left'})
        self.assertEqual(set(art._face_weights(boxes, (30, 30), -.8)), {'right'})

    def test_no_shared_features_preserves_flow(self):
        image = np.zeros((32, 32, 4), np.uint8)
        image[6:25, 8:21] = 255
        heads = [(0, image, (16, 28))] * 8 + [(1, np.roll(image, 3, axis=1), (16, 28))] * 8
        regions = np.zeros((16, 3, 4))
        regions[:8, 2] = [14, 21, 2, 2]
        regions[8:, 0] = [12, 10, 2, 2]
        flow = art._turn_offsets(heads)
        self.assertTrue(any(flow))
        self.assertEqual(flow, art._turn_offsets(heads, regions=regions))
        self.assertFalse(any(flow[:7*64]))  # Repeated views have no correction.

    def test_narrow_mesh_stays_oriented(self):
        grid = np.stack(np.mgrid[0:4, 0:4][::-1], axis=-1).astype(float)
        delta = np.zeros((3, 4, 2))
        delta[:, 1, 0] = -7
        grid[:3] += art._bound_turn_grid(grid, delta)
        self.assertTrue(np.all(np.diff(grid[..., 0], axis=1) > 0))


class ProceduralStageMotionTests(unittest.TestCase):
    def test_checked_in_motion_banks_match_procedural_generator(self):
        from tools.rig2 import generate_stage_motion as gen
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            gen.generate(out, update_tables=False)
            for name in ('dance.bin', 'extra.bin', 'fingers.bin', 'idle_vrma.bin'):
                self.assertEqual(
                    (out / name).read_bytes(),
                    (gen.VMD_MAIN / name).read_bytes(),
                    f'{name} diverged from tools/rig2/generate_stage_motion.py',
                )
