"""Black box contract checks for the k2d command line."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
import zipfile


ROOT = Path(__file__).resolve().parents[1]
CLI = ROOT / "tools" / "k2d.py"
PORTRAIT = ROOT / "projects" / "quick_face_showcase" / "assets" / "bust02.ems1"
CONCERT = ROOT / "examples" / "rig2" / "ningxiaoyou" / "concert.json"
TIDEWATCH = ROOT / "examples" / "host-avatar-scene" / "tidewatch.scene.json"
CATALOG = ROOT / "projects" / "quick_face_showcase" / "assets" / "catalog.json"


class K2dCli(unittest.TestCase):
    def invoke(self, command, source, *options):
        return subprocess.run(
            [sys.executable, str(CLI), command, str(source), *options, "--json"],
            cwd=ROOT, capture_output=True, text=True, check=False,
        )

    def payload(self, result, success):
        if success:
            self.assertEqual(result.returncode, 0, result.stderr)
        else:
            self.assertNotEqual(result.returncode, 0, result.stderr)
        data = json.loads(result.stdout)
        self.assertEqual(data.get("ok"), success)
        for key in ("input_type", "route", "outputs", "diagnostics", "checks", "skipped", "budget"):
            self.assertIn(key, data)
        return data

    def test_inspect_ems1_is_read_only_and_does_not_infer_source(self):
        with tempfile.TemporaryDirectory() as tmp:
            renamed = Path(tmp) / "renamed.bin"
            shutil.copyfile(PORTRAIT, renamed)
            before = renamed.read_bytes()
            data = self.payload(self.invoke("inspect", renamed), True)
            self.assertEqual(data["input_type"], "ems1")
            self.assertEqual(data["route"], "ems1")
            self.assertFalse(data["source_available"])
            self.assertEqual(renamed.read_bytes(), before)

    def test_validate_rejects_ems1_for_live_stage(self):
        data = self.payload(self.invoke("validate", PORTRAIT, "--target", "live_stage"), False)
        self.assertTrue(any("rig2" in str(item).lower()
                            for item in data["diagnostics"]))

    def test_inspect_concert_reports_missing_rest_png(self):
        with tempfile.TemporaryDirectory() as tmp:
            scene = Path(tmp) / "concert.json"
            shutil.copyfile(CONCERT, scene)
            result = self.invoke("inspect", scene)
            data = self.payload(result, False)
            self.assertIn("rest.png", json.dumps(data, ensure_ascii=False))
            self.assertIn(str(Path(tmp)), json.dumps(data, ensure_ascii=False))

    def test_build_tidewatch_writes_requested_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp) / "tidewatch.bundle"
            data = self.payload(self.invoke("build", TIDEWATCH, "--out", str(output)), True)
            self.assertTrue(output.is_file())
            self.assertTrue(output.stat().st_size)
            self.assertTrue(data["outputs"])

    def test_preview_portrait_does_not_change_catalog(self):
        before = CATALOG.read_bytes()
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp) / "preview.png"
            data = self.payload(self.invoke("preview", PORTRAIT, "--angle", "90", "--out", str(output)), True)
            self.assertIn("nearest", str(data["diagnostics"]))
            self.assertTrue(output.is_file())
            self.assertEqual(output.read_bytes()[:8], b"\x89PNG\r\n\x1a\n")
            self.assertTrue(data["outputs"])
        self.assertEqual(CATALOG.read_bytes(), before)


    def test_stage_accepts_xiaoyou_rig2_and_hands(self):
        xiaoyou = ROOT / 'examples/rig2/xiaoyou/manifest.json'
        data = self.payload(self.invoke('validate', xiaoyou, '--target', 'live_stage'), True)
        self.assertIn('native_stage_load', data['checks'])
        legacy = self.payload(self.invoke('validate', xiaoyou, '--target', 'tianyi_stage'), True)
        self.assertEqual(legacy['target'], 'live_stage')
        self.assertEqual(legacy['runtime_sha256'], data['runtime_sha256'])
        palms = ROOT / 'examples/rig2/ningxiaoyou/palms.json'
        hand_data = self.payload(self.invoke('validate', palms, '--target', 'live_stage'), True)
        self.assertIn('native_stage_load', hand_data['checks'])

    def test_bad_option_is_json_and_register_needs_explicit_intent(self):
        self.payload(self.invoke('validate', PORTRAIT, '--target', 'wrong'), False)
        result = self.invoke('register', PORTRAIT, '--target', 'quick_face_showcase',
                             '--id', 'test_new', '--name', 'sample')
        self.assertIn('dry-run', str(self.payload(result, False)['diagnostics']))

    def test_protected_outputs_and_explicit_options(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / 'catalog.json'
            out.write_bytes(b'prior')
            result = self.invoke('preview', PORTRAIT, '--out', out)
            self.assertIn('managed assets', str(self.payload(result, False)['diagnostics']))
            self.assertEqual(out.read_bytes(), b'prior')
        result = self.invoke('register', PORTRAIT, '--wr')
        self.assertIn('unrecognized', str(self.payload(result, False)['diagnostics']))
        self.payload(self.invoke('inspect', PORTRAIT, '--parent-role', 'unused'), False)

    def test_import_rejects_bad_hash_and_traversal(self):
        with tempfile.TemporaryDirectory() as tmp:
            archive, project = Path(tmp) / 'broken.k2d', Path(tmp) / 'result'
            for name in ('source/scene.json', 'source/../../outside'):
                with zipfile.ZipFile(archive, 'w') as z:
                    z.writestr('project.json', json.dumps(dict(schema='kinetic2d.motion/1',
                               entry=name, sha256={name: '0' * 64})))
                    z.writestr(name, b'{}')
                data = self.payload(self.invoke('import', archive, '--out', project), False)
                self.assertRegex(str(data['diagnostics']), 'digest mismatch|relative project file|Hidden project entry')
                self.assertFalse(project.exists())

    def test_image_auto_detection_and_manual_fallback(self):
        from PIL import Image
        with tempfile.TemporaryDirectory() as tmp:
            image = ROOT / 'examples/quick-face-bust/lihe.png'
            target = Path(tmp) / 'model.ems1'
            auto = self.payload(self.invoke('build', image, '--out', target), True)
            self.assertEqual(len(auto['anchors']), 3)
            before = target.read_bytes()
            blank = Path(tmp) / 'blank.png'
            Image.new('RGB', (480, 480), 'white').save(blank)
            failure = self.payload(self.invoke('build', blank, '--out', target), False)
            self.assertIn('--anchors', str(failure['diagnostics']))
            self.assertEqual(target.read_bytes(), before)
            manual = self.payload(self.invoke('build', image, '--out', target, '--anchors',
                                              '198,213,284,213,241,268'), True)
            self.assertEqual(manual['anchors'][2], [241, 268])

    def test_quick_face_and_motion_projects_rebuild(self):
        image = ROOT / 'examples/quick-face-bust/lihe.png'
        for source, options, runtime in (
                (image, ['--recipe', image.with_name('calibration.json')], 'front.ems1'),
                (TIDEWATCH, [], 'runtime/avatar.ems1')):
            with self.subTest(source=source), tempfile.TemporaryDirectory() as tmp:
                archive, project = Path(tmp) / 'project.zip', Path(tmp) / 'fresh'
                original = self.payload(self.invoke('export', source, *options, '--out', archive), True)
                self.payload(self.invoke('import', archive, '--out', project), True)
                output = Path(tmp) / 'model.ems1'
                rebuilt = self.payload(self.invoke('build', project, '--out', output), True)
                self.assertEqual(original['runtime_sha256'], rebuilt['runtime_sha256'])
                self.assertEqual(output.read_bytes(), (project / runtime).read_bytes())

    def test_stage_handoff_and_same_pose_density(self):
        with tempfile.TemporaryDirectory() as tmp:
            archive, project = Path(tmp) / 'model.k2d', Path(tmp) / 'fresh'
            original = self.payload(self.invoke(
                'export', CONCERT, '--hands', CONCERT.with_name('palms.json'),
                '--companion', CONCERT.parents[1] / 'xiaoyou/manifest.json', '--out', archive), True)
            self.assertEqual(original['scope'], 'model')
            self.assertEqual(original['inventory']['slots'], 16)
            self.assertEqual(original['inventory']['referenced_views'], 8)
            self.assertIn('native_role_switch', original['checks'])
            with zipfile.ZipFile(archive) as z:
                self.assertFalse(any(name.startswith('stage/') for name in z.namelist()))
            replay = self.payload(self.invoke('import', archive, '--out', project), True)
            self.assertEqual(replay['scope'], 'model')
            self.assertIn('rebuild_identical', replay['checks'])
            self.assertEqual(original['runtime_sha256'], replay['runtime_sha256'])
            self.assertFalse((project / 'stage').exists())
            for n in (1, 2):
                png = Path(tmp) / f'body{n}.png'
                result = self.payload(self.invoke('preview', project, '--profile', f'body{n}',
                                                  '--ms', '0', '--out', png), True)
                role = result['budget']['roles']['stage_primary.rig2']
                self.assertEqual((role['head_density'], role['body_density']), (2, n))
                self.assertGreater(role['face_cache_bytes'], 0)
            self.assertEqual(png.read_bytes(), (project / 'review/full.png').read_bytes())
            self.assertNotEqual(png.read_bytes(), (Path(tmp) / 'body1.png').read_bytes())
            # Explicit --scope stage bundles motion banks and backdrop as a closed collection.
            stage_arc, stage_proj = Path(tmp) / 'stage.k2d', Path(tmp) / 'closed'
            self.payload(self.invoke('export', CONCERT, '--background',
                                     ROOT / 'projects/live_stage/wardrobe/live_stage.bg',
                                     '--out', stage_arc), False)
            staged = self.payload(self.invoke(
                'export', CONCERT, '--scope', 'stage', '--out', stage_arc), True)
            self.assertEqual(staged['scope'], 'stage')
            with zipfile.ZipFile(stage_arc) as z:
                self.assertIn('stage/dance.bin', z.namelist())
                self.assertIn('stage/live_stage.bg', z.namelist())
            staged_replay = self.payload(self.invoke('import', stage_arc, '--out', stage_proj), True)
            self.assertEqual(staged_replay['scope'], 'stage')
            self.assertIn('rebuild_identical', staged_replay['checks'])
            self.assertTrue((stage_proj / 'stage/dance.bin').is_file())
            (project / 'source/rest.png').unlink()
            failed = self.payload(self.invoke('build', project, '--out', png), False)
            self.assertIn('rest.png', str(failed['diagnostics']))
            self.assertEqual(png.read_bytes(), (project / 'review/full.png').read_bytes())

    def test_stage_out_cannot_overwrite_stage_dir_or_dependencies(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            rig2 = t / 'concert.rig2'
            self.payload(self.invoke('build', CONCERT, '--out', rig2), True)
            userstage = t / 'userstage'
            userstage.mkdir()
            vmd_dir = ROOT / 'projects/tianyi_vmd/main'
            for name in ('dance.bin', 'extra.bin', 'fingers.bin', 'idle_vrma.bin'):
                shutil.copyfile(vmd_dir / name, userstage / name)
            dance = userstage / 'dance.bin'
            before_dance = dance.read_bytes()
            # Exact P1-1 repro: --out targets a motion bank inside custom --stage-dir
            res = self.payload(self.invoke(
                'build', rig2, '--stage-dir', userstage, '--out', dance), False)
            self.assertIn('overwrite', str(res['diagnostics']).lower())
            self.assertEqual(dance.read_bytes(), before_dance)
            # Also reject overwriting custom --background or hand sheet PNG
            bg = t / 'custom.bg'
            shutil.copyfile(ROOT / 'projects/live_stage/wardrobe/live_stage.bg', bg)
            before_bg = bg.read_bytes()
            res_bg = self.payload(self.invoke(
                'build', rig2, '--background', bg, '--out', bg), False)
            self.assertIn('overwrite', str(res_bg['diagnostics']).lower())
            self.assertEqual(bg.read_bytes(), before_bg)

    def test_closed_stage_project_honors_or_rejects_stage_dir(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            arc, proj = t / 'stage.k2d', t / 'closed'
            self.payload(self.invoke('export', CONCERT, '--scope', 'stage', '--out', arc), True)
            self.payload(self.invoke('import', arc, '--out', proj), True)
            # Nonexistent --stage-dir must be rejected, never silently ignored
            missing_out = t / 'should_fail.k2d'
            missing = self.payload(self.invoke(
                'export', proj, '--scope', 'stage', '--stage-dir', t / 'does_not_exist',
                '--out', missing_out), False)
            self.assertTrue(missing['diagnostics'])
            self.assertFalse(missing_out.exists())
            # Valid custom --stage-dir must actually replace the archived stage banks
            alt_stage = t / 'alt_stage'
            alt_stage.mkdir()
            vmd_dir = ROOT / 'projects/tianyi_vmd/main'
            for name in ('dance.bin', 'extra.bin', 'fingers.bin', 'idle_vrma.bin'):
                shutil.copyfile(vmd_dir / name, alt_stage / name)
            # Perturb a single keyframe int16 LSB in dance.bin so it remains a valid bank with distinct bytes
            orig_dance = (proj / 'stage/dance.bin').read_bytes()
            patched = bytearray(orig_dance)
            patched[-2] ^= 1
            swapped = bytes(patched)
            self.assertNotEqual(orig_dance, swapped)
            (alt_stage / 'dance.bin').write_bytes(swapped)
            re_arc = t / 're_stage.k2d'
            self.payload(self.invoke(
                'export', proj, '--scope', 'stage', '--stage-dir', alt_stage,
                '--out', re_arc), True)
            with zipfile.ZipFile(re_arc) as z:
                self.assertEqual(z.read('stage/dance.bin'), swapped)

    def test_pack_assets_depfile_tracks_manifest_png_sheets(self):
        pack_script = ROOT / 'projects/live_stage/scripts/pack_assets.py'
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            art = t / 'art'
            shutil.copytree(CONCERT.parent, art)
            font_comp = t / 'font_comp'
            (font_comp / 'cbin').mkdir(parents=True)
            (font_comp / 'scripts').mkdir(parents=True)
            font_file = font_comp / 'cbin/font.bin'
            font_file.write_bytes(b'CBIN')
            (font_comp / 'scripts/glyph_provider.py').write_text(
                'class CbinFont:\n'
                '    def __init__(self, data): self.data = data; self.cmaps = [{"count": 1, "length": 1}]\n'
                '    @classmethod\n'
                '    def from_file(cls, p): return cls(p.read_bytes())\n'
                '    def assert_wire_compatible(self): pass\n'
                '    def glyph(self, ch): return 1\n'
            )
            if shutil.which('cmake') and shutil.which('ninja'):
                src, bld = t / 'src', t / 'bld'
                src.mkdir()
                (src / 'CMakeLists.txt').write_text(
                    'cmake_minimum_required(VERSION 3.20)\n'
                    'project(depfile_check NONE)\n'
                    'set(ASSETS_BIN "${CMAKE_BINARY_DIR}/assets.bin")\n'
                    'add_custom_command(\n'
                    '    OUTPUT "${ASSETS_BIN}"\n'
                    f'    COMMAND "{sys.executable}" "{pack_script}"\n'
                    '            --output "${ASSETS_BIN}"\n'
                    '            --depfile "${ASSETS_BIN}.d"\n'
                    '            --partition-size 0xaf0000\n'
                    f'            --font-file "{font_file}"\n'
                    f'            --primary-rig "{art / "concert.json"}"\n'
                    f'            --hand-atlas "{art / "palms.json"}"\n'
                    '    DEPFILE "${ASSETS_BIN}.d"\n'
                    f'    DEPENDS "{art / "concert.json"}" "{art / "palms.json"}"\n'
                    '    VERBATIM)\n'
                    'add_custom_target(stage_assets ALL DEPENDS "${ASSETS_BIN}")\n'
                )
                subprocess.run(['cmake', '-G', 'Ninja', '-S', str(src), '-B', str(bld)],
                               check=True, capture_output=True, text=True)
                subprocess.run(['ninja', '-C', str(bld)], check=True, capture_output=True, text=True)
                dep_text = (bld / 'assets.bin.d').read_text(encoding='utf-8')
                self.assertIn(str((art / 'rest.png').resolve()), dep_text)
                self.assertIn(str((art / 'palms.png').resolve()), dep_text)
                clean = subprocess.run(['ninja', '-C', str(bld)], check=True, capture_output=True, text=True)
                self.assertIn('no work to do', clean.stdout)
                future = time.time() + 2
                os.utime(art / 'rest.png', (future, future))
                rebuilt_art = subprocess.run(['ninja', '-C', str(bld)], check=True, capture_output=True, text=True)
                self.assertNotIn('no work to do', rebuilt_art.stdout)
                future = max(future, (bld / 'assets.bin').stat().st_mtime) + 2
                os.utime(art / 'palms.png', (future, future))
                rebuilt_hand = subprocess.run(['ninja', '-C', str(bld)], check=True, capture_output=True, text=True)
                self.assertNotIn('no work to do', rebuilt_hand.stdout)
                (art / 'rest.png').unlink()
                broken = subprocess.run(['ninja', '-C', str(bld)], capture_output=True, text=True)
                self.assertNotEqual(broken.returncode, 0)
            else:
                out_bin, out_dep = t / 'assets.bin', t / 'assets.bin.d'
                subprocess.run([
                    sys.executable, str(pack_script),
                    '--output', str(out_bin), '--depfile', str(out_dep),
                    '--font-file', str(font_file),
                    '--primary-rig', str(art / 'concert.json'),
                    '--hand-atlas', str(art / 'palms.json'),
                ], check=True, capture_output=True, text=True)
                dep_text = out_dep.read_text(encoding='utf-8')
                self.assertIn(str((art / 'rest.png').resolve()), dep_text)
                self.assertIn(str((art / 'palms.png').resolve()), dep_text)


if __name__ == "__main__":
    unittest.main()
