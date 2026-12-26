"""Opt-in smoke test with a local copy of pixiv's VRM 1.0 sample."""
import hashlib
import json
import os
from pathlib import Path
import tempfile
import unittest


class PixivBake(unittest.TestCase):
    @unittest.skipUnless(os.getenv('K2D_PIXIV_VRM'), 'Set K2D_PIXIV_VRM')
    def test_real_model(self):
        self.check_bake('K2D_PIXIV_VRM', '12c2b97e95e700783a6a550dc0eee2d7880aeedccef9ae67bc4c5a2f0f2631a2')

    @unittest.skipUnless(os.getenv('K2D_DARK_VRM'), 'Set K2D_DARK_VRM')
    def test_dark(self):
        self.check_bake('K2D_DARK_VRM', '037951ea624ff5ab8ef302e00abe74edfe823f381f009a8455f962e62357d42a')

    @unittest.skipUnless(os.getenv('K2D_VIVI_VRM'), 'Set K2D_VIVI_VRM')
    def test_vivi(self):
        self.check_bake('K2D_VIVI_VRM', 'aea824cc43a95dd022a57d460ed901534a45fc2ac195f26ffc4d0d5beb0d7911')

    def check_bake(self, key, expected):
        from tools.rig2.vrm_bake import convert
        from tools.rig2.registered_art import compile_sheet
        source = Path(os.environ[key])
        digest = hashlib.sha256(source.read_bytes()).hexdigest()
        self.assertEqual(digest, expected)
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / 'converted'
            convert(source, out)
            manifest = out / 'manifest.json'
            data = json.loads(manifest.read_bytes())
            self.assertEqual(len(set(data['directions'])), 16)
            if key == 'K2D_PIXIV_VRM':
                self.assertIn('hair', data['views']['0']['slots'])
                self.assertTrue(data['views']['8']['covers_arms'])
            else:
                self.assertTrue(data['waist_split'])
            self.assertEqual((out / 'avatar.rig2').read_bytes(), compile_sheet(manifest))
            self.assertEqual(json.loads((out / 'vrm-source.json').read_bytes())['sha256'], digest)
            with self.assertRaises(FileExistsError):
                convert(source, out)
