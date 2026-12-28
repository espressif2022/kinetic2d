"""Black box contract checks for the k2d command line."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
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

    def test_validate_rejects_bust_for_tianyi_stage(self):
        data = self.payload(self.invoke("validate", PORTRAIT, "--target", "tianyi_stage"), False)
        self.assertTrue(any("bust" in str(item).lower() or "胸像" in str(item)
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


    def test_native_stage_accepts_full_ems1(self):
        native = ROOT / 'projects/tianyi_stage/wardrobe/tianyi_live.ems1'
        data = self.payload(self.invoke('validate', native, '--target', 'tianyi_stage'), True)
        self.assertEqual(data['views'], 32)
        self.assertIn('native_stage_load', data['checks'])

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
                                     ROOT / 'projects/tianyi_stage/wardrobe/live_stage.bg',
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


if __name__ == "__main__":
    unittest.main()
