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
        for path in (CONCERT, EXAMPLES / 'xiaoyou' / 'manifest.json'):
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
        for name, manifest in (('xiaoyou', 'manifest.json'), ('ningxiaoyou', 'concert.json')):
            with self.subTest(name=name), patch.object(
                    art, '_turn_offsets', wraps=art._turn_offsets) as capture:
                bundle = compile_sheet(EXAMPLES / name / manifest)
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


class StageMotionAssetTests(unittest.TestCase):
    def test_checked_in_idle_clips_match_procedural_generator(self):
        from tools.rig2 import generate_stage_motion as gen
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            gen.generate(out, update_tables=False)
            self.assertEqual(
                (out / 'idle_vrma.bin').read_bytes(),
                (gen.VMD_MAIN / 'idle_vrma.bin').read_bytes(),
                'idle_vrma.bin diverged from tools/rig2/generate_stage_motion.py',
            )

    def test_checked_in_dance_banks_and_derived_tables_are_consistent(self):
        from tools.rig2 import generate_stage_motion as gen
        from tools.rig2 import retarget_stage_motion as retarget

        header = gen.pack_bind_header()
        dance = (gen.VMD_MAIN / 'dance.bin').read_bytes()
        extra = (gen.VMD_MAIN / 'extra.bin').read_bytes()
        fingers = (gen.VMD_MAIN / 'fingers.bin').read_bytes()
        self.assertEqual(dance[: len(header)], header)
        stride = gen.FRAMES * gen.BONES * 14
        self.assertEqual(len(dance), len(header) + stride)
        self.assertEqual(len(extra), 5 * stride)
        self.assertEqual(len(fingers), 6 * gen.FRAMES * 10)

        all_keys = np.zeros((6, gen.FRAMES, gen.BONES, 7), dtype='<i2')
        all_keys[0] = np.frombuffer(dance[len(header):], dtype='<i2').reshape(gen.FRAMES, gen.BONES, 7)
        all_keys[1:] = np.frombuffer(extra, dtype='<i2').reshape(5, gen.FRAMES, gen.BONES, 7)
        all_fingers = np.frombuffer(fingers, dtype='u1').reshape(6, gen.FRAMES, 10)

        # Every stored quaternion must be unit-length within int16 quantization tolerance
        q = all_keys[..., 3:].astype(np.float64) / 32767.0
        qnorm = np.linalg.norm(q, axis=-1)
        self.assertTrue(np.all((qnorm >= 0.99) & (qnorm <= 1.01)))

        # Derived phrase_table.inc and pose_bridge in stage_corrections.inc must match the checked-in banks
        expected_pt = gen.build_phrase_table(all_keys, generator='tools/rig2/retarget_stage_motion.py')
        self.assertEqual((gen.VMD_MAIN / 'phrase_table.inc').read_text(encoding='utf-8'), expected_pt)

        with tempfile.TemporaryDirectory() as tmp:
            copy_inc = Path(tmp) / 'stage_corrections.inc'
            orig_inc = (gen.VMD_MAIN / 'stage_corrections.inc').read_text(encoding='utf-8')
            copy_inc.write_text(orig_inc, encoding='utf-8')
            bridges = [
                gen.build_pose_bridge(all_keys, all_fingers, 2, 576, 3, 240),
                gen.build_pose_bridge(all_keys, all_fingers, 3, 480, 0, 120),
            ]
            gen.update_stage_corrections(copy_inc, bridges, generator='tools/rig2/retarget_stage_motion.py')
            self.assertEqual(copy_inc.read_text(encoding='utf-8'), orig_inc)

        # Verify pure-NumPy BVH retargeting and SHA-256 verification on a synthetic humanoid BVH
        self.assertEqual(len(retarget.BANK_SPECS), 6)
        synthetic_bvh = """HIERARCHY
ROOT Hips
{
  OFFSET 0 0 0
  CHANNELS 6 Xposition Yposition Zposition Yrotation Xrotation Zrotation
  JOINT Spine1
  {
    OFFSET 0 0.35 0
    CHANNELS 3 Yrotation Xrotation Zrotation
    JOINT Neck
    {
      OFFSET 0 0.25 0
      CHANNELS 3 Yrotation Xrotation Zrotation
      JOINT Head
      {
        OFFSET 0 0.15 0
        CHANNELS 3 Yrotation Xrotation Zrotation
        End Site { OFFSET 0 0.15 0 }
      }
    }
    JOINT LeftArm
    {
      OFFSET 0.18 0.20 0
      CHANNELS 3 Yrotation Xrotation Zrotation
      JOINT LeftForeArm
      {
        OFFSET 0.28 0 0
        CHANNELS 3 Yrotation Xrotation Zrotation
        JOINT LeftHand
        {
          OFFSET 0.25 0 0
          CHANNELS 3 Yrotation Xrotation Zrotation
          End Site { OFFSET 0.08 0 0 }
        }
      }
    }
    JOINT RightArm
    {
      OFFSET -0.18 0.20 0
      CHANNELS 3 Yrotation Xrotation Zrotation
      JOINT RightForeArm
      {
        OFFSET -0.28 0 0
        CHANNELS 3 Yrotation Xrotation Zrotation
        JOINT RightHand
        {
          OFFSET -0.25 0 0
          CHANNELS 3 Yrotation Xrotation Zrotation
          End Site { OFFSET -0.08 0 0 }
        }
      }
    }
  }
  JOINT LeftFoot
  {
    OFFSET 0.10 -0.90 0
    CHANNELS 3 Yrotation Xrotation Zrotation
    End Site { OFFSET 0 -0.05 0.15 }
  }
  JOINT RightFoot
  {
    OFFSET -0.10 -0.90 0
    CHANNELS 3 Yrotation Xrotation Zrotation
    End Site { OFFSET 0 -0.05 0.15 }
  }
}
MOTION
Frames: 12
Frame Time: 0.0333333
""" + "\n".join(
            f"{0.05*i:.4f} 0.95 0 {2*i:.2f} 0 0 " + "0 " * 33
            for i in range(12)
        ) + "\n"
        with tempfile.TemporaryDirectory() as tmp:
            bvh_path = Path(tmp) / 'tiny.bvh'
            bvh_path.write_text(synthetic_bvh, encoding='utf-8')
            keys_i16, fing_u8 = retarget.retarget_bvh(bvh_path, smooth_win=5)
            self.assertEqual(keys_i16.shape, (gen.FRAMES, gen.BONES, 7))
            self.assertEqual(fing_u8.shape, (gen.FRAMES, 10))
            with self.assertRaisesRegex(ValueError, 'SHA-256 mismatch'):
                retarget.verify_sha256(bvh_path, '0' * 64)
