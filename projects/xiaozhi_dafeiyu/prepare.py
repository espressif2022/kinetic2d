#!/usr/bin/env python3
"""Materialize XiaoZhi without modifying its submodule or previous build outputs."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
UPSTREAM = 'third_party/xiaozhi-esp32'
OUTPUT = HERE.parent / '.xiaozhi_dafeiyu'
sys.path.insert(0, str(ROOT / 'tools'))
from release_io import directory_lock


def prepare():
    source = ROOT / UPSTREAM
    pin = subprocess.check_output(
        ['git', 'rev-parse', ':' + UPSTREAM], cwd=ROOT, text=True).strip()
    if not (source / '.git').exists() or subprocess.check_output(
            ['git', 'rev-parse', 'HEAD'], cwd=source, text=True).strip() != pin:
        subprocess.run(['git', 'submodule', 'update', '--init', '--', UPSTREAM],
                       cwd=ROOT, check=True)
    with tempfile.TemporaryDirectory(dir=OUTPUT.parent) as tmp:
        work = Path(tmp)
        with tempfile.TemporaryFile() as archive:
            subprocess.run(['git', 'archive', pin], cwd=source, stdout=archive, check=True)
            archive.seek(0)
            subprocess.run(['tar', '-xf', '-'], cwd=work, stdin=archive, check=True)
        patches = sorted((HERE / 'patches').glob('*.patch'))
        # Isolate git apply from the parent repository and its path prefix.
        env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(work.parent))
        for flags in (['--check'], []):
            subprocess.run(['git', 'apply', *flags, *patches], cwd=work, env=env, check=True)
        for file in (HERE / 'overlay').rglob('*'):
            if file.is_file():
                dest = work / file.relative_to(HERE / 'overlay')
                if dest.exists():
                    raise RuntimeError(f'Overlay shadows upstream file: {dest}')
                dest.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(file, dest)
        with directory_lock(HERE / 'assets/wardrobe', shared=True):
            shutil.copytree(HERE / 'assets', work / 'assets')
        shutil.copytree(HERE / 'device', work / 'device')
        for name in ('mosaico-ideas.json', 'dependencies.lock'):
            shutil.copy2(HERE / name, work / name)
        marker = '.kinetic2d-generated'
        (work / marker).touch()
        if OUTPUT.exists():
            if not (OUTPUT / marker).is_file() or OUTPUT.is_symlink():
                raise RuntimeError(f'Refusing to replace {OUTPUT}')
            for name in ('managed_components', 'sdkconfig'):
                if (OUTPUT / name).exists():
                    (OUTPUT / name).rename(work / name)
            shutil.rmtree(OUTPUT)
        work.rename(OUTPUT)
    print(f'Prepared {OUTPUT} from {pin}')


if __name__ == '__main__':
    prepare()
