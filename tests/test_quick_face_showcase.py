"""Exercise the public Quick Face registration command in a disposable catalog."""
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools/quick_face'))
import register_avatar
import quick_face


class ShowcaseTest(unittest.TestCase):
    def test_register_and_update(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(register_avatar, 'ROOT', Path(tmp)):
            assets = Path(tmp) / 'projects/quick_face_showcase/assets'
            assets.mkdir(parents=True)
            (assets.parent / 'partitions.csv').write_text('assets,data,spiffs,0,0xaf0000,')
            font = Path(tmp) / 'font.bin'
            font.write_bytes(b'fixture')
            catalog = assets / 'catalog.json'
            catalog.write_text('{"avatars":[]}')
            source = ROOT / 'projects/quick_face_showcase/assets/bust02.ems1'
            args = [str(source), '--target', 'quick_face_showcase', '--id', 'lihe', '--name', '栗禾', '--font-file', str(font)]
            register_avatar.main(args)
            entry, = json.loads(catalog.read_text())['avatars']
            self.assertEqual(entry['scene_skin'], '')
            self.assertEqual(entry['default_scale'], 0.83)
            self.assertEqual([a['id'] for a in entry['opening_actions']], ['idle', 'speak'])
            self.assertTrue(entry['parallax'])
            self.assertFalse(entry['bilinear'])
            dest = assets / entry['scene_file']
            self.assertEqual(dest.read_bytes(), source.read_bytes())
            entry['opening_actions'].append({'id': 'happy', 'label': '开心'})
            catalog.write_text(json.dumps({'avatars': [entry]}))
            with self.assertRaises(FileExistsError):
                register_avatar.main(args)
            register_avatar.main(args + ['--force', '--scale', '0.9'])
            entry['default_scale'] = 0.9
            self.assertEqual(json.loads(catalog.read_text())['avatars'], [entry])
            dest.unlink()
            with self.assertRaises(FileExistsError):
                register_avatar.main(args)
            self.assertFalse(dest.exists())

    def test_shipped_assets(self):
        assets = ROOT / 'projects/quick_face_showcase/assets'
        entries = json.loads((assets / 'catalog.json').read_text(encoding='utf-8'))['avatars']
        self.assertEqual(len(entries), len({e['avatar_id'] for e in entries}))
        self.assertTrue({f'bust{i:02}' for i in range(1, 11)} <= {e['avatar_id'] for e in entries})
        for entry in entries:
            self.assertTrue((assets / entry['scene_file']).is_file())
            self.assertLessEqual(len(entry['scene_file'].encode()), 32)

    @unittest.skipUnless(quick_face.FRAME_BIN.is_file(), 'build rig_frame first')
    def test_native_face_regions(self):
        # Manual 480 x 480 calibration of the ten shipped portraits. We only
        # check movement in the expected regions. Visual review still matters.
        landmarks = {
            'bust01': ((197, 227), (281, 227), (240, 271)),
            'bust02': ((198, 213), (284, 213), (241, 268)),
            'bust03': ((194, 224), (287, 224), (240, 271)),
            'bust04': ((209, 179), (278, 179), (245, 224)),
            'bust05': ((201, 230), (286, 230), (243, 271)),
            'bust06': ((199, 205), (283, 205), (241, 259)),
            'bust07': ((201, 211), (282, 211), (242, 258)),
            'bust08': ((200, 221), (283, 221), (242, 270)),
            'bust09': ((198, 241), (283, 241), (240, 285)),
            'bust10': ((206, 193), (275, 193), (240, 235)),
        }

        def change(before, after, center, radius):
            x, y = center
            diff = after - before
            return np.abs(diff[y-radius:y+radius, x-radius:x+radius]).mean()

        for key, (left, right, mouth) in landmarks.items():
            with self.subTest(portrait=key):
                bundle = ROOT / 'projects/quick_face_showcase/assets' / (key + '.ems1')

                def frame(clip, ms, talk=0):
                    png = quick_face.render_ems1_frame(bundle, clip=clip, ms=ms, talk=talk)
                    return np.asarray(Image.open(io.BytesIO(png)).convert('L'), dtype=float)

                rest = frame('idle', 0)
                blink = frame('idle', 2770)
                talk = frame('speak', 120, 1)
                # Reference mean changes were 67–108 (eyes) and 31–38 (mouth)
                # on the 0–255 luminance scale. Leave room for raster differences.
                for eye in (left, right):
                    self.assertGreater(change(rest, blink, eye, 18), 40)
                self.assertGreater(change(rest, talk, mouth, 13), 18)
                self.assertLess(np.abs(frame('idle', 3600) - rest).mean(), 1)
