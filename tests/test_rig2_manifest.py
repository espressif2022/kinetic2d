"""Registered-art source contract, including unversioned example projects."""
import json
from pathlib import Path
import tempfile
import unittest

from tools.rig2.registered_art import compile_sheet, validate_manifest

EXAMPLES = Path(__file__).resolve().parents[1] / 'examples' / 'rig2'
CONCERT = EXAMPLES / 'ningxiaoyou' / 'concert.json'


class ManifestTests(unittest.TestCase):
    def test_example_manifests(self):
        for path in (CONCERT, CONCERT.with_name('citrus.json'),
                     CONCERT.with_name('manifest.json'), EXAMPLES / 'xingge' / 'manifest.json'):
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
