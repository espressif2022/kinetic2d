"""Unit, device-contract, portrait-gate, and HTTP security tests for tools/quick_face."""
from __future__ import annotations

import base64
import hashlib
import http.client
import io
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
import unittest
import zipfile
from unittest.mock import patch

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / 'tools'
QF_DIR = TOOLS / 'quick_face'
for p in (str(QF_DIR), str(TOOLS)):
    if p not in sys.path:
        sys.path.insert(0, p)

import avatar_ems1_gate
import fetch_mediapipe
import quick_face
import register_avatar
import serve


def make_synthetic_portrait() -> tuple[Image.Image, list[list[float]]]:
    """Create a clean 480x480 RGBA synthetic front portrait with crisp eyes & mouth."""
    img = Image.new('RGBA', (480, 480), (0, 0, 0, 0))
    draw = ImageDraw.Draw(img)
    # Torso & shoulders
    draw.rounded_rectangle((145, 290, 335, 455), radius=36, fill=(104, 134, 188, 255))
    # Neck
    draw.rectangle((222, 268, 258, 305), fill=(246, 214, 192, 255))
    # Head
    draw.ellipse((150, 96, 330, 282), fill=(252, 224, 204, 255))
    # Hair cap (top bangs)
    draw.chord((144, 82, 336, 200), start=180, end=360, fill=(58, 48, 72, 255))
    # Eyes (clearly dark against skin)
    for cx in (202, 278):
        draw.ellipse((cx - 14, 178, cx + 14, 198), fill=(42, 34, 46, 255))
        draw.ellipse((cx - 5, 182, cx + 1, 188), fill=(255, 255, 255, 255))
    # Mouth line
    draw.line((224, 238, 256, 238), fill=(132, 62, 66, 255), width=3)
    return img, [[202.0, 188.0], [278.0, 188.0], [240.0, 244.0]]


class QuickFaceAlgorithmTest(unittest.TestCase):
    def setUp(self):
        self.image, self.anchors = make_synthetic_portrait()

    def test_large_eye_pair_and_blank_rejection(self):
        self.assertIsNone(quick_face.large_eye_pair(Image.new('RGBA', (480, 480), 'white')))
        detected = quick_face.large_eye_pair(self.image)
        self.assertIsNotNone(detected)
        self.assertEqual(len(detected), 3)
        self.assertAlmostEqual(detected[0][0], 202, delta=12)
        self.assertAlmostEqual(detected[1][0], 278, delta=12)
        self.assertAlmostEqual(detected[0][1], 188, delta=12)
        self.assertAlmostEqual(detected[2][1], 238, delta=8)

    def test_refine_lip_and_eye_protection_bounds(self):
        points = quick_face.refine_lip(self.image, self.anchors)
        self.assertAlmostEqual(points[2][1], 238, delta=2)

        line = [[196, 188], [208, 188]]
        blink, boxes = quick_face.patches(self.image, points, strokes=[line])
        self.assertEqual(blink.getpixel((202, 188))[3], 0)
        self.assertGreater(blink.getpixel((278, 188))[3], 0)

        happy, _ = quick_face.patches(self.image, points, boxes=boxes, smile=True)
        self.assertGreater(happy.getpixel((202, 188))[3], 0)

        with self.assertRaises(ValueError):
            quick_face.patches(self.image, points, protect=boxes)
        with self.assertRaises(ValueError):
            quick_face.patches(self.image, points, strokes=[[[480, 10]]])

    def test_retouch_patch_validation(self):
        original = Image.new('RGBA', (15, 15), (255, 255, 255, 110))
        buf = io.BytesIO()
        Image.new('RGBA', (15, 15), 'red').save(buf, 'PNG')
        data = {'0': base64.b64encode(buf.getvalue()).decode()}
        changed = quick_face.refined_patch(original, data, '0')
        self.assertEqual(changed.getpixel((7, 7)), (255, 0, 0, 110))
        self.assertEqual(quick_face.refined_patch(original, data, '1'), original)
        with self.assertRaises(ValueError):
            quick_face.refined_patch(original.crop((0, 0, 5, 5)), data, '0')

    def test_demo_wav_and_levels(self):
        wav = quick_face.demo_line_wav()
        self.assertTrue(wav.startswith(b'RIFF'))
        levels = quick_face.demo_line_levels()
        self.assertGreater(len(levels), 40)
        self.assertGreater(max(levels), 0.7)
        self.assertEqual(min(levels), 0.0)


class QuickFacePipelineAndGateTest(unittest.TestCase):
    def setUp(self):
        self.image, self.anchors = make_synthetic_portrait()

    def test_device_scene_contract_and_portrait_gate(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            with patch.object(quick_face, 'PROJECTS', tmp_dir / 'projects'):
                proj = quick_face.build_face(self.image, {'anchors': self.anchors, 'name': 'demo'})
                d = quick_face.path_for(proj['id'])
                scene = json.loads((d / 'avatar.scene.json').read_text(encoding='utf-8'))

                # 1. Layer 0 defaults to idle with mouth_open == 0 (no silent lip movement).
                self.assertEqual(scene['layers'][0]['action'], 'idle')
                clips_by_id = {c['id']: c for c in scene['actions']}
                self.assertEqual(scene['actions'][0]['id'], 'idle')
                for clip_id in quick_face.PUBLIC_CLIPS:
                    self.assertIn(clip_id, clips_by_id)
                idle_mouth = next(t for t in clips_by_id['idle']['tracks'] if t['channel'] == 'mouth_open')
                self.assertTrue(all(k[1] == 0.0 for k in idle_mouth['keys']))

                # 2. press_react defaults to 0 and pointer_radius == 180.
                ch_by_id = {c['id']: c for c in scene['channels']}
                self.assertEqual(ch_by_id['press_react']['default'], 0.0)
                for req_ch in ('eye_open', 'eye_smile', 'wink_r', 'mouth_open', 'mouth_smile',
                               'mouth_round', 'mouth_cat', 'mouth_wave', 'blush',
                               'fx_sparkle', 'fx_tears', 'fx_anger', 'head_y', 'roll', 'yaw', 'squash'):
                    self.assertIn(req_ch, ch_by_id)
                for expr_clip in ('wink', 'sparkle', 'angry', 'cry'):
                    self.assertIn(expr_clip, clips_by_id)
                self.assertEqual(scene['portrait_mouth']['pointer_radius'], 180)
                self.assertEqual(scene['portrait_mouth']['tilt_look_gain'], 0.85)
                self.assertEqual(scene['portrait_mouth']['torso'], 'portrait_torso')
                self.assertIn('cheeks', scene['portrait_mouth'])
                # Separate left/right eye blink + happy_blink drawables (no nose-bridge waste).
                self.assertEqual(len(scene['exclusive_groups']), 4)
                node_ids = {n['id'] for n in scene['nodes']}
                for nid in ('portrait_torso', 'portrait_head', 'blink_l', 'blink_r', 'happy_blink_l', 'happy_blink_r'):
                    self.assertIn(nid, node_ids)
                with Image.open(d / 'blink_l.png') as im:
                    blink_l_w = im.size[0]
                with Image.open(d / 'blink_r.png') as im:
                    blink_r_w = im.size[0]
                # Combined nose-bridge width would exceed eye_span (~76px); split eye patches stay compact.
                self.assertLess(blink_l_w, 60)
                self.assertLess(blink_r_w, 60)

                # 3. Full ASan/UBSan C runtime portrait gate passes.
                ems1 = d / 'front.ems1'
                gate = avatar_ems1_gate.run_ems1_gate(ems1, mode='portrait')
                self.assertTrue(gate['ok'], f'portrait gate failed: {gate}')
                self.assertGreater(gate['skins'][0]['pointer_diff_px'], 0)
                self.assertEqual(gate['dirty_alpha0_textures'], 0)

                # 4. Negative check: removing exclusive_groups breaks portrait gate.
                bad_scene = dict(scene, exclusive_groups=[])
                bad_json = d / 'no_blink.scene.json'
                bad_json.write_text(json.dumps(bad_scene), encoding='utf-8')
                bad_ems1 = d / 'no_blink.ems1'
                bad_ems1.write_bytes(quick_face.compile_scene_ems1(bad_json, all_views=True)[0])
                self.assertTrue(avatar_ems1_gate.run_ems1_gate(bad_ems1, mode='scene')['ok'])
                self.assertFalse(avatar_ems1_gate.run_ems1_gate(bad_ems1, mode='portrait')['ok'])

                # 5. Editing mouth / hiding eye / publishing round-trips cleanly.
                revised = quick_face.revise_eye({'id': proj['id'], 'mouth': [240, 236]})
                hidden = quick_face.revise_eye({'id': revised['id'], 'eye': 0, 'hide': True})
                self.assertNotEqual(hidden['id'], revised['id'])
                saved = quick_face.publish(hidden['id'])
                self.assertTrue(saved['saved'])

    def test_static_save_marks_preview_unverified_and_rechecks_on_import(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(quick_face, 'PROJECTS', Path(tmp)):
            req = {'anchors': self.anchors}
            with patch.object(quick_face, 'FRAME_BIN', Path(tmp) / 'missing'):
                draft = quick_face.build_face(self.image, req)
                self.assertFalse(draft['saved'])
                saved = quick_face.publish(draft['id'])
                self.assertTrue(saved['saved'])
                self.assertEqual(saved['inspection'], 'static')
                d = quick_face.path_for(draft['id'])
                self.assertEqual(saved['ems1Sha256'], hashlib.sha256((d / 'front.ems1').read_bytes()).hexdigest())
                self.assertEqual((d / '0.png').read_bytes(), (d / '1.png').read_bytes())

            if quick_face.FRAME_BIN.is_file():
                fresh = quick_face.build_face(self.image, req)
                self.assertEqual(fresh['id'], draft['id'])
                self.assertEqual(fresh['inspection'], 'native')
                self.assertTrue(fresh['saved'])
                self.assertNotEqual((d / '0.png').read_bytes(), (d / '1.png').read_bytes())
                self.assertEqual(quick_face.load_meta(fresh['id']), fresh)
                (d / '1.png').write_bytes(b'stale')
                self.assertEqual(quick_face.publish(fresh['id'])['inspection'], 'native')
                self.assertEqual((d / '1.png').read_bytes(),
                                 quick_face.render_ems1_frame(d / 'front.ems1', talk=1.0))

    def test_failed_native_preview_does_not_publish_partial_result(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(quick_face, 'PROJECTS', Path(tmp)):
            draft = quick_face.build_face(self.image, {'anchors': self.anchors})
            d = quick_face.path_for(draft['id'])
            files = ['front.ems1', 'meta.json', '0.png', '1.png', '2.png', '3.png']
            before = [(d / name).read_bytes() for name in files]
            with patch.object(quick_face, 'FRAME_BIN', Path(__file__)), \
                    patch.object(quick_face, 'compile_scene_ems1', return_value=(b'changed', None)), \
                    patch.object(quick_face, 'render_ems1_frame', side_effect=[b'one', RuntimeError('failed')]):
                with self.assertRaisesRegex(RuntimeError, 'failed'):
                    quick_face.publish(draft['id'])
            self.assertEqual(before, [(d / name).read_bytes() for name in files])

            with patch.object(quick_face, '_atomic_write_bytes', side_effect=OSError('disk full')), \
                    patch.object(quick_face, 'FRAME_BIN', Path(tmp) / 'missing'), \
                    patch.object(quick_face, 'compile_scene_ems1', return_value=(b'changed', None)):
                with self.assertRaisesRegex(OSError, 'disk full'):
                    quick_face.publish(draft['id'])
            self.assertEqual(before, [(d / name).read_bytes() for name in files])

    def test_small_face_clamps_mouth_open(self):
        with tempfile.TemporaryDirectory() as tmp:
            with patch.object(quick_face, 'PROJECTS', Path(tmp) / 'projects'):
                scale = 0.175
                small = Image.new('RGBA', (480, 480), (0, 0, 0, 0))
                small.paste(self.image.resize((84, 84), Image.Resampling.LANCZOS), (198, 198))
                anchors = [[198 + x * scale, 198 + y * scale] for x, y in self.anchors]
                proj = quick_face.build_face(small, {'anchors': anchors})
                scene = json.loads((quick_face.path_for(proj['id']) / 'avatar.scene.json').read_text())
                mouth = next(c for c in scene['channels'] if c['id'] == 'mouth_open')
                talk = next(b for b in scene['bindings'] if b['channel'] == 'mouth_open')
                eye_span = anchors[1][0] - anchors[0][0]
                expected = max(0.32, eye_span / 30.0)
                self.assertAlmostEqual(mouth['range'][1], expected, places=4)
                self.assertAlmostEqual(talk['scale'], expected, places=4)

    def test_manual_three_click_preserves_mouth_anchor_and_exif_transpose(self):
        # 1. Manual 3-point clicks must not be shifted by refine_lip()
        with tempfile.TemporaryDirectory() as tmp:
            with patch.object(quick_face, 'PROJECTS', Path(tmp) / 'projects'):
                explicit = [[202.0, 188.0], [278.0, 188.0], [240.0, 224.0]]
                proj = quick_face.build_face(
                    self.image, {'anchors': explicit, 'method': '手动三点定位'}
                )
                self.assertEqual(proj['anchors'][2], [240.0, 224.0])

        # 2. EXIF Orientation=6 (90 deg CW needed) JPEG must transpose upright
        upright = Image.new('RGB', (120, 200), (20, 40, 60))
        ImageDraw.Draw(upright).rectangle((0, 0, 119, 30), fill=(250, 10, 10))  # red top bar
        raw_rotated = upright.rotate(90, expand=True)  # stored 200x120 with red on left
        exif = raw_rotated.getexif()
        exif[0x0112] = 6  # Orientation: Rotate 90 CW
        buf = io.BytesIO()
        raw_rotated.save(buf, format='JPEG', exif=exif.tobytes())
        buf.seek(0)
        opened = quick_face.open_rgba_image(buf)
        self.assertEqual(opened.size, (120, 200))
        r, g, b, _ = opened.getpixel((60, 10))
        self.assertGreater(r, 200)
        self.assertLess(g, 50)

    def test_bust_bottom_alignment_and_neck_smear_no_ghost_chin(self):
        # 1. Bottom-cropped half-body bust (480x360) must bottom-align to y=479, not float.
        bust = Image.new('RGBA', (480, 360), (0, 0, 0, 0))
        bd = ImageDraw.Draw(bust)
        bd.rectangle((110, 140, 370, 359), fill=(90, 120, 175, 255))
        bd.ellipse((165, 20, 315, 165), fill=(250, 222, 202, 255))
        self.assertTrue(quick_face.is_bust_portrait(bust))
        staged_bust = quick_face.fit_stage(bust)
        self.assertEqual(staged_bust.getbbox()[3], 480)

        # Full-body floating sprite (transparent bottom margin) stays vertically centered.
        floating = Image.new('RGBA', (300, 360), (0, 0, 0, 0))
        ImageDraw.Draw(floating).ellipse((60, 40, 240, 300), fill=(120, 180, 140, 255))
        self.assertFalse(quick_face.is_bust_portrait(floating))
        staged_float = quick_face.fit_stage(floating)
        self.assertLess(staged_float.getbbox()[3], 440)

        # 2. Neck row-smear must extrude neck color upward WITHOUT copying a dark chin/hair line.
        portrait = Image.new('RGBA', (480, 480), (0, 0, 0, 0))
        pd = ImageDraw.Draw(portrait)
        # Shoulders/body + solid warm neck at seam_y (~283 for mouth y=240, eye_span=76)
        pd.rectangle((120, 275, 360, 479), fill=(240, 210, 185, 255))
        # Dark chin/jaw outline just above seam_y (y=273..279) + dark side hair at x=140
        pd.rectangle((130, 120, 350, 279), fill=(240, 210, 185, 255))
        pd.rectangle((210, 273, 270, 279), fill=(15, 15, 15, 255))   # dark chin band above seam
        pd.rectangle((130, 250, 165, 282), fill=(20, 20, 40, 255))   # dark side hair outside neck band

        body_img, _, _, _ = quick_face.portrait_layers(portrait, [240.0, 240.0], 76.0)
        # Inside central neck band just above seam (x=240, y=276): should be extruded skin, NOT dark chin!
        r, g, b, a = body_img.getpixel((240, 276))
        self.assertEqual(a, 255)
        self.assertGreater(r, 200)
        # Outside neck band above seam (side hair x=145, y=268): must NOT have ghost hair backing!
        self.assertEqual(body_img.getpixel((145, 268))[3], 0)

    def test_recipe_roundtrip(self):
        sample = ROOT / 'examples/quick-face-bust'
        cfg = json.loads((sample / 'calibration.json').read_bytes())
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            archive = d / 'lihe.zip'
            source = sample / 'lihe.png'
            original = quick_face.compile_portrait_cli(
                source, d / 'first.ems1', preset=cfg, archive=archive, include_original=True)
            with zipfile.ZipFile(archive) as z:
                self.assertIn('front.svg', z.namelist())
                with Image.open(io.BytesIO(z.read('original.png'))) as full, Image.open(source) as img:
                    self.assertEqual(full.size, img.size)
                z.extractall(d / 'editable')
            blob, _ = quick_face.compile_scene_ems1(d / 'editable/avatar.scene.json', all_views=True)
            self.assertEqual(blob, (d / 'first.ems1').read_bytes())
            restored = quick_face.compile_portrait_cli(archive, d / 'again.ems1')
            self.assertEqual(original['sha256'], restored['sha256'])
            for bad in [dict(schema='wrong'), dict(breeath=.1), dict(lid={'blend': 0})]:
                with self.assertRaises(ValueError):
                    quick_face.compile_portrait_cli(source, d / 'bad.ems1', preset={**cfg, **bad})
            self.assertFalse((d / 'bad.ems1').exists())

    def test_cli_compile_and_gate(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            src = tmp_dir / 'portrait.png'
            out = tmp_dir / 'out_portrait.ems1'
            self.image.save(src, 'PNG')
            info = quick_face.compile_portrait_cli(src, out, run_gate=True)
            self.assertTrue(out.is_file())
            self.assertGreater(info['bytes'], 1024)
            self.assertTrue(info['gate']['ok'])

    @unittest.skipUnless(quick_face.FRAME_BIN.is_file(), 'build rig_frame for native rendering test')
    def test_rig_frame_single_and_live_modes(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            src = tmp_dir / 'portrait.png'
            out = tmp_dir / 'out_portrait.ems1'
            self.image.save(src, 'PNG')
            quick_face.compile_portrait_cli(src, out, anchors=self.anchors)

            # Single-frame PNG render — verify talk + rich expressions render distinct frames
            png_idle = quick_face.render_ems1_frame(out, clip='idle', ms=0, talk=0.0)
            png_talk = quick_face.render_ems1_frame(out, clip='speak', ms=120, talk=0.95)
            self.assertTrue(png_idle.startswith(b'\x89PNG'))
            self.assertNotEqual(png_idle, png_talk)
            expr_pngs = {
                name: quick_face.render_ems1_frame(out, clip=name, ms=700, talk=0.0)
                for name in ('wink', 'sparkle', 'angry', 'cry')
            }
            for name, png in expr_pngs.items():
                self.assertTrue(png.startswith(b'\x89PNG'), name)
                self.assertNotEqual(png, png_idle, f'{name} rendered identical to idle')
            self.assertEqual(len(set(expr_pngs.values())), 4)

            # Live stdin/stdout streaming mode
            with subprocess.Popen(
                [str(quick_face.FRAME_BIN), str(out), '0', '0', '0', 'live'],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
            ) as proc:
                assert proc.stdin and proc.stdout
                proc.stdin.write(b'240 240 0 0.0 40 0\n380 240 1 0.8 100 1\n')
                proc.stdin.flush()
                f1 = proc.stdout.read(480 * 480 * 2)
                f2 = proc.stdout.read(480 * 480 * 2)
                proc.stdin.close()
                proc.wait(timeout=10)
            self.assertEqual(proc.returncode, 0)
            self.assertEqual(len(f1), 480 * 480 * 2)
            self.assertEqual(len(f2), 480 * 480 * 2)
            self.assertNotEqual(f1, f2)


class RegisterAvatarTest(unittest.TestCase):
    def test_register_roster(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            portrait = ROOT / 'projects/quick_face_showcase/assets/bust02.ems1'
            roster_root = tmp_dir / 'roster_showcase'
            (roster_root / 'assets').mkdir(parents=True)
            (roster_root / 'assets/catalog.json').write_text('{"avatars":[]}')
            (roster_root / 'partitions.csv').write_text('assets,data,spiffs,0,0xaf0000,')
            font = tmp_dir / 'font.bin'
            font.write_bytes(b'fixture')
            cat = register_avatar.register_roster_showcase(
                portrait, 'test_hero', '测试角色', project_root=roster_root, font_file=font
            )
            doc = json.loads(cat.read_text(encoding='utf-8'))
            entry = next(a for a in doc['avatars'] if a['avatar_id'] == 'test_hero')
            self.assertEqual(entry['scene_file'], 'test_hero_portrait.ems1')
            self.assertEqual(entry['default_scale'], 1.0)
            self.assertFalse(entry['floor_shadow'])
            self.assertTrue(entry['parallax'])
            self.assertNotIn('scene_skin', entry)
            self.assertTrue((roster_root / 'assets/test_hero_portrait.ems1').is_file())

            # 32-byte asset_name limit: 19-char ID + "_portrait.ems1" (14B) = 33B -> MUST reject
            with self.assertRaises(ValueError):
                register_avatar.register_roster_showcase(
                    portrait, 'a' * 19, '超长名称', project_root=roster_root
                )

            self.assertNotIn('wink', [a['id'] for a in entry['opening_actions']])


class QuickFaceServerSecurityTest(unittest.TestCase):
    def test_http_endpoints_and_security(self):
        img, anchors = make_synthetic_portrait()
        buf = io.BytesIO()
        img.save(buf, 'PNG')
        b64_img = base64.b64encode(buf.getvalue()).decode('ascii')

        with tempfile.TemporaryDirectory() as tmp:
            with patch.object(quick_face, 'PROJECTS', Path(tmp) / 'projects'):
                httpd = serve.create_server('127.0.0.1', 0)
                port = httpd.server_address[1]
                t = threading.Thread(target=httpd.serve_forever, daemon=True)
                t.start()
                try:
                    # 1. GET /api/config works and reports mediapipe_ready boolean
                    conn = http.client.HTTPConnection('127.0.0.1', port, timeout=10)
                    conn.request('GET', '/api/config')
                    r = conn.getresponse()
                    self.assertEqual(r.status, 200)
                    cfg = json.loads(r.read())
                    self.assertIn('mediapipe_ready', cfg)
                    self.assertIn('idle', cfg['clips'])

                    # 2. Content-Type with charset parameter MUST be accepted
                    conn.request(
                        'POST',
                        '/quick/list',
                        body=b'{}',
                        headers={'Content-Type': 'application/json; charset=utf-8'},
                    )
                    r = conn.getresponse()
                    self.assertEqual(r.status, 200)
                    self.assertEqual(json.loads(r.read()), [])

                    # 3. Cross-origin request MUST be rejected with 403
                    conn.request(
                        'POST',
                        '/quick/list',
                        body=b'{}',
                        headers={
                            'Content-Type': 'application/json',
                            'Origin': 'https://evil.example',
                        },
                    )
                    r = conn.getresponse()
                    self.assertEqual(r.status, 403)
                    r.read()

                    # 4. Path traversal MUST be rejected with 404
                    for bad_path in ('/quick-files/../../etc/passwd', '/mediapipe/../README.md'):
                        conn.request('GET', bad_path)
                        r = conn.getresponse()
                        self.assertEqual(r.status, 404)
                        r.read()

                    # 5. Full import -> download EMS1 -> pose render round-trip
                    payload = json.dumps({'image': b64_img, 'anchors': anchors, 'name': 'http_demo'}).encode()
                    conn.request('POST', '/quick/import', body=payload, headers={'Content-Type': 'application/json'})
                    r = conn.getresponse()
                    self.assertEqual(r.status, 200)
                    proj = json.loads(r.read())

                    conn.request('GET', f"/quick-files/{proj['id']}/front.ems1")
                    r = conn.getresponse()
                    self.assertEqual(r.status, 200)
                    ems1_bytes = r.read()
                    self.assertTrue(ems1_bytes.startswith(b'EMS1'))
                    conn.request('GET', f"/quick-files/{proj['id']}/project.zip")
                    exported = conn.getresponse().read()
                    with zipfile.ZipFile(io.BytesIO(exported)) as archive:
                        self.assertNotIn('original.png', archive.namelist())
                        self.assertEqual(archive.read('front.ems1'), ems1_bytes)
                    req = {'image': base64.b64encode(exported).decode(), 'projectZip': True}
                    conn.request('POST', '/quick/import', body=json.dumps(req).encode(),
                                 headers={'Content-Type': 'application/json'})
                    restored = conn.getresponse()
                    self.assertEqual(restored.status, 200)
                    self.assertEqual(json.loads(restored.read())['ems1Sha256'], proj['ems1Sha256'])

                    if quick_face.FRAME_BIN.is_file():
                        # Test persistent live worker path (`dt` set) + single-frame path
                        for body_obj in (
                            {'id': proj['id'], 'clip': 'happy', 'dt': 40, 'talk': 0.5},
                            {'id': proj['id'], 'clip': 'speak', 'dt': 40, 'talk': 0.8, 'pointer': [360, 240, True]},
                            {'id': proj['id'], 'clip': 'idle', 'ms': 0, 'talk': 0.0},
                        ):
                            conn.request(
                                'POST', '/quick/pose',
                                body=json.dumps(body_obj).encode(),
                                headers={'Content-Type': 'application/json'},
                            )
                            r = conn.getresponse()
                            self.assertEqual(r.status, 200)
                            self.assertTrue(r.read().startswith(b'\x89PNG'))

                    # 6. Malformed anchors / protect MUST return 400 (not 500)
                    for bad_req in (
                        {'image': b64_img, 'anchors': [[1, 2]]},
                        {'image': b64_img, 'anchors': anchors, 'protect': [None]},
                    ):
                        conn.request(
                            'POST', '/quick/import',
                            body=json.dumps(bad_req).encode(),
                            headers={'Content-Type': 'application/json'},
                        )
                        r = conn.getresponse()
                        self.assertEqual(r.status, 400)
                        r.read()
                        conn.close()
                        conn = http.client.HTTPConnection('127.0.0.1', port, timeout=10)
                    conn.close()
                finally:
                    quick_face._LIVE_POOL.close_all()
                    httpd.shutdown()
                    httpd.server_close()

        # 7. Wildcard bind (0.0.0.0) MUST still reject cross-origin Origin != Host with 403
        httpd_wild = serve.create_server('0.0.0.0', 0)
        wild_port = httpd_wild.server_address[1]
        tw = threading.Thread(target=httpd_wild.serve_forever, daemon=True)
        tw.start()
        try:
            c2 = http.client.HTTPConnection('127.0.0.1', wild_port, timeout=10)
            c2.request(
                'POST', '/quick/list', body=b'{}',
                headers={
                    'Host': f'127.0.0.1:{wild_port}',
                    'Origin': 'https://evil.example',
                    'Content-Type': 'application/json',
                },
            )
            r = c2.getresponse()
            self.assertEqual(r.status, 403)
            r.read()
            c2.close()
        finally:
            httpd_wild.shutdown()
            httpd_wild.server_close()

    def test_fetch_mediapipe_manifest_and_corrupt_rejection(self):
        self.assertEqual(len(fetch_mediapipe.ALL_EXPECTED), 6)
        self.assertEqual(fetch_mediapipe.PKG_VERSION, '0.10.21')
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            self.assertFalse(fetch_mediapipe.is_mediapipe_ready(d))
            self.assertEqual(len(fetch_mediapipe.verify_all(d)), 6)
            (d / 'face_landmarker.task').write_bytes(b'corrupted-payload')
            problems = fetch_mediapipe.verify_all(d)
            self.assertTrue(any('sha256 mismatch' in p for p in problems))


class MotionRecipeTest(unittest.TestCase):
    def test_local_lean_preserves_global_gains(self):
        import recipe
        actions = quick_face._standard_actions()
        scene = dict(actions=actions, node_bindings=[], portrait_mouth={})
        changes = {'happy': .03, 'idle': .02}
        cfg = recipe.settings(dict(lean=changes, roll_gain=2, head_y_gain=.5))
        expected = [(key, key[1] * cfg[track['channel'] + '_gain'])
                    for action in actions if action['id'] not in changes
                    for track in action['tracks'] if track['channel'] in ('roll', 'head_y')
                    for key in track['keys'] if key[1]]
        self.assertTrue(expected)
        recipe.apply_motion(scene, cfg)
        for key, value in expected:
            self.assertEqual(key[1], value)
        for action in actions:
            if action['id'] in changes:
                tracks = [t for t in action['tracks'] if t['channel'] == 'body_lean']
                self.assertEqual(len(tracks), 1)
                self.assertEqual(tracks[0]['keys'][1][1], changes[action['id']])


if __name__ == '__main__':
    unittest.main()
