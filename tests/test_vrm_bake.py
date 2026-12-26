"""Opt-in smoke test with a local copy of pixiv's VRM 1.0 sample."""
import hashlib
import json
import os
from pathlib import Path
import tempfile
import unittest


@unittest.skipUnless(os.getenv('K2D_PIXIV_VRM'), 'Set K2D_PIXIV_VRM to the official sample')
class PixivBake(unittest.TestCase):
    def test_real_model(self):
        from tools.rig2.vrm_bake import convert
        from tools.rig2.registered_art import compile_sheet
        source = Path(os.environ['K2D_PIXIV_VRM'])
        digest = hashlib.sha256(source.read_bytes()).hexdigest()
        self.assertEqual(digest, '12c2b97e95e700783a6a550dc0eee2d7880aeedccef9ae67bc4c5a2f0f2631a2')
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / 'converted'
            convert(source, out)
            manifest = out / 'manifest.json'
            data = json.loads(manifest.read_bytes())
            self.assertEqual(len(set(data['directions'])), 16)
            self.assertIn('hair', data['views']['0']['slots'])
            self.assertTrue(data['views']['8']['covers_arms'])
            self.assertEqual((out / 'avatar.rig2').read_bytes(), compile_sheet(manifest))
            self.assertEqual(json.loads((out / 'vrm-source.json').read_bytes())['sha256'], digest)
            with self.assertRaises(FileExistsError):
                convert(source, out)
