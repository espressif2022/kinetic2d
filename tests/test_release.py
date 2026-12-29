"""End-to-end failure isolation for the actual registration and packing paths."""
import json
from pathlib import Path
import runpy
import shutil
import sys
import tempfile
import unittest
import struct
import zlib
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools/quick_face'))
import register_avatar as register
from projects.quick_face_showcase.scripts import pack_assets as pack
from projects.tianyi_stage.scripts import pack_assets as stage

PORTRAIT = ROOT / 'projects/quick_face_showcase/assets/bust02.ems1'
BUILDER = ROOT / 'projects/.xiaozhi_dafeiyu/scripts/build_default_assets.py'


class Release(unittest.TestCase):
    def test_probe_environment_and_diagnostics(self):
        with patch.dict('os.environ', CC='cross-gcc', CXX='cross-g++', CMAKE_TOOLCHAIN_FILE='cross'):
            stage._host_run([sys.executable, '-c',
                             'import os; assert not {"CC","CXX","CMAKE_TOOLCHAIN_FILE"} & os.environ.keys()'],
                            'host')
        with self.assertRaises(ValueError) as error:
            stage._host_run([sys.executable, '-c',
                             'import sys; print("trace"); sys.exit("failure detail")'], 'host')
        self.assertIn('failure detail', str(error.exception))
        self.assertIn('trace', str(error.exception))

    def test_rig2_flags_and_dual_role_cache(self):
        import k2d_stage as rig
        from tools.rig2.registered_art import compile_sheet
        model = compile_sheet(ROOT / 'examples/rig2/ningxiaoyou/concert.json')
        primary = compile_sheet(ROOT / 'examples/rig2/xiaoyou/manifest.json')
        files = {name: (ROOT / 'projects/tianyi_vmd/main' / name).read_bytes() for name in rig.BANKS}
        files['stage_role.rig2'] = model
        single, _ = stage.validate_stage(files)
        self.assertGreater(single['stage_role.rig2'], 0)
        files['stage_primary.rig2'] = primary
        dual, _ = stage.validate_stage(files)
        result = dict(checks=[], budget={})
        rig.record_budget(files, result, dual)
        self.assertGreater(result['budget']['roles']['stage_primary.rig2']['face_cache_bytes'], 0)
        self.assertEqual(result['budget']['roles']['stage_role.rig2']['face_cache_bytes'],
                         single['stage_role.rig2'])
        raw = bytearray(zlib.decompress(model[8:]))
        raw[77] |= 0x20  # unassigned flag 0x2000, no extra payload
        files['stage_role.rig2'] = model[:8] + zlib.compress(raw)
        with self.assertRaisesRegex(ValueError, 'Native stage loader'):
            stage.validate_stage(files)

    def test_zip_read_limit(self):
        import io
        from unittest.mock import MagicMock
        from release_io import read_zip_member
        archive = MagicMock()
        archive.namelist.return_value = ['source.png']
        archive.getinfo.return_value.file_size = 1
        archive.open.return_value = io.BytesIO(b'12345')
        with self.assertRaisesRegex(ValueError, 'exceeds limit'):
            read_zip_member(archive, 'source.png', 4)

    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.assets = self.root / 'assets'
        self.assets.mkdir()
        self.catalog = self.assets / 'catalog.json'
        self.catalog.write_text('{"avatars":[]}')
        self.font = self.root / 'font.bin'
        self.font.write_bytes(b'font')
        self.partition = self.root / 'partitions.csv'
        self.partition.write_text('assets,data,spiffs,0,0xaf0000,')

    def snapshot(self):
        return {p.relative_to(self.root): p.read_bytes() if p.is_file() else None
                for p in self.root.rglob('*')}

    def add(self, source=PORTRAIT, **options):
        return register.register_roster_showcase(source, 'test', '栗禾', quick_face=True,
                                                 project_root=self.root, font_file=self.font, **options)

    def test_trial_and_rollback(self):
        before = self.snapshot()
        trial = self.add(dry_run=True)
        self.assertEqual(self.snapshot(), before)
        original = Path.replace
        def fail(src, dst):
            if dst == self.catalog:
                raise OSError('injected catalog failure')
            return original(src, dst)
        with patch.object(Path, 'replace', fail), self.assertRaisesRegex(OSError, 'injected'):
            self.add()
        self.assertEqual(self.snapshot(), before)
        self.add()
        out = self.root / 'out'
        pack.pack_assets(pack.collect_inputs(self.root, self.font), out, 0xaf0000)
        self.assertEqual(trial['packed_bytes'], out.stat().st_size)
        before = self.snapshot()
        with patch.object(Path, 'replace', fail), self.assertRaisesRegex(OSError, 'injected'):
            self.add(PORTRAIT.with_name('bust03.ems1'), force=True)
        self.assertEqual(self.snapshot(), before)

    def test_interrupt_immediately_after_rename(self):
        original = Path.replace
        def interrupt(src, dst):
            original(src, dst)
            if src.parent.name == 'assets' and dst.parent == self.assets and dst != self.catalog:
                raise KeyboardInterrupt()
        for existing in (False, True):
            if existing:
                self.add()
            before = self.snapshot()
            with patch.object(Path, 'replace', interrupt), self.assertRaises(KeyboardInterrupt):
                self.add(PORTRAIT.with_name('bust03.ems1'), force=existing)
            self.assertEqual(before, self.snapshot())

    def test_partition_overhead(self):
        self.partition.write_text(f'assets,data,spiffs,0,{PORTRAIT.stat().st_size + 1024},')
        self.font.write_bytes(bytes(2048))
        before = self.snapshot()
        with self.assertRaisesRegex(ValueError, 'partition limit'):
            self.add()
        self.assertEqual(self.snapshot(), before)

    def test_wrong_file_and_catalog_bypass(self):
        bad = self.assets / 'bad.ems1'
        bad.write_bytes(b'RIG2' + bytes(100))
        before = self.snapshot()
        with self.assertRaisesRegex(ValueError, 'EMS1'):
            self.add(bad)
        self.assertEqual(self.snapshot(), before)
        out = self.root / 'out'
        out.write_bytes(b'prior')
        for changes in [dict(scene_file='bad.ems1'), dict(scene_skin='missing'),
                        dict(opening_actions=[dict(id='missing')]), dict(default_scale=2),
                        dict(scene_file='../bad.ems1')]:
            shutil.copy(PORTRAIT, self.assets / 'valid.ems1')
            item = dict(avatar_id='test', scene_file='valid.ems1')
            item.update(changes)
            self.catalog.write_text(json.dumps(dict(avatars=[item])))
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                pack.pack_assets(pack.collect_inputs(self.root, self.font), out, 0xaf0000)
            self.assertEqual(out.read_bytes(), b'prior')

    def test_xiaozhi_conflict(self):
        wardrobe = self.assets / 'wardrobe'
        wardrobe.mkdir()
        shared = dict(id='custom', scene_file='shared.ems1')
        role = dict(avatar_id='dafeiyu', scene_file='shared.ems1', outfits=[shared])
        (wardrobe / 'catalog.json').write_text(json.dumps(dict(avatars=[role])))
        before = self.snapshot()
        with self.assertRaises(FileExistsError):
            register.register_xiaozhi_outfit(PORTRAIT, 'custom', 'test', project_root=self.root)
        self.assertEqual(self.snapshot(), before)

    @unittest.skipUnless(BUILDER.exists(), 'run XiaoZhi prepare.py')
    def test_xiaozhi_registration(self):
        project = self.root / 'xiaozhi_dafeiyu'
        scripts = self.root / '.xiaozhi_dafeiyu/scripts'
        scripts.mkdir(parents=True)
        shutil.copy(BUILDER, scripts)
        source = ROOT / 'projects/xiaozhi_dafeiyu'
        shutil.copytree(source / 'assets', project / 'assets')
        (project / 'overlay').mkdir()
        shutil.copy(source / 'overlay/partitions.csv', project / 'overlay')
        base = self.root / 'base.bin'
        index = dict(extra_files=['catalog.json'], srmodels='srmodels.bin', text_font_fcz1='font.bin')
        files = {k: (b'fixture', 0, 0) for k in ('catalog.json', 'srmodels.bin', 'font.bin')}
        files['index.json'] = json.dumps(index).encode(), 0, 0
        base.write_bytes(runpy.run_path(str(BUILDER))['pack_assets_entries'](files))
        cat = register.register_xiaozhi_outfit(PORTRAIT, 'custom', 'test', project_root=project,
                                                base_assets=base)
        self.assertTrue((cat.parent / 'custom_portrait.ems1').is_file())
        self.assertIn('custom', cat.read_text())

    def test_stage_native_loader_rejects_fake_payload(self):
        out = self.root / 'assets.bin'
        out.write_bytes(b'prior')
        rig = self.root / 'bad.rig2'
        # Plausible header, size, compression and canonical flag but no geometry.
        raw = bytearray(104)
        struct.pack_into('<I', raw, 76, 0x80)
        rig.write_bytes(b'RIG2' + struct.pack('<I', len(raw)) + zlib.compress(raw))
        with self.assertRaisesRegex(ValueError, 'texture count'):
            stage.read_role(rig)
        # A single 1x1 texture gets past the static budget scan, but still lacks geometry.
        struct.pack_into('<H', raw, 86, 1)
        struct.pack_into('<HH', raw, 92, 1, 1)
        rig.write_bytes(b'RIG2' + struct.pack('<I', len(raw)) + zlib.compress(raw))
        args = ['pack', '--output', str(out), '--primary-rig',
                str(ROOT / 'examples/rig2/xiaoyou/manifest.json'), '--role-rig', str(rig)]
        with patch.object(stage, 'load_full_ui_font', return_value=b'font'), patch.object(sys, 'argv', args):
            with self.assertRaisesRegex(ValueError, 'Native stage loader'):
                stage.main()
        self.assertEqual(out.read_bytes(), b'prior')
        struct.pack_into('<I', raw, 76, 0x2080)
        rig.write_bytes(b'RIG2' + struct.pack('<I', len(raw)) + zlib.compress(raw))
        with self.assertRaisesRegex(ValueError, 'flags'):
            stage.read_role(rig)

    def test_interrupted_commit_blocks_reuse(self):
        journal = self.root / '.register-pending'
        journal.mkdir()
        (journal / 'pending.json').write_text('[]')
        before = self.snapshot()
        with self.assertRaises(RuntimeError):
            self.add()
        with self.assertRaises(RuntimeError):
            with pack.directory_lock(self.assets, shared=True):
                self.fail('Reader entered incomplete transaction')
        self.assertEqual(self.snapshot(), before)

    def test_stage_rejects_wrong_role_in_both_paths(self):
        out = self.root / 'assets.bin'
        out.write_bytes(b'prior')
        hands = self.root / 'hands.bin'
        hands.write_bytes(b'HND1' + bytes(100))
        for opts in (['--primary-rig', str(hands)],
                     ['--primary-rig', str(ROOT / 'examples/rig2/xiaoyou/manifest.json')], []):
            with patch.object(sys, 'argv', ['pack', '--output', str(out), '--role-rig', str(hands), *opts]):
                with self.assertRaisesRegex(ValueError, 'RIG2'):
                    stage.main()
            self.assertEqual(out.read_bytes(), b'prior')
