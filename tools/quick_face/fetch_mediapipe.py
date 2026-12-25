#!/usr/bin/env python3
"""Download and SHA-256 verify pinned MediaPipe Face Landmarker assets for local offline use.

Pinned to @mediapipe/tasks-vision@0.10.21 (Apache-2.0, zero external telemetry) and
face_landmarker float16 v1 (~23 MB total). Files are stored under
``tools/quick_face/mediapipe/`` and gitignored so the repository stays lightweight.
"""
from __future__ import annotations

import argparse
import hashlib
import io
import os
from pathlib import Path
import sys
import tarfile
import urllib.error
import urllib.request

MEDIAPIPE_DIR = Path(__file__).resolve().parent / 'mediapipe'

PKG_VERSION = '0.10.21'
NPM_TARBALL_URLS = (
    f'https://registry.npmjs.org/@mediapipe/tasks-vision/-/tasks-vision-{PKG_VERSION}.tgz',
    f'https://registry.npmmirror.com/@mediapipe/tasks-vision/-/tasks-vision-{PKG_VERSION}.tgz',
)
MODEL_URLS = (
    'https://storage.googleapis.com/mediapipe-models/face_landmarker/face_landmarker/float16/1/face_landmarker.task',
    'https://huggingface.co/spaces/Xenova/mediapipe-models/resolve/main/face_landmarker/face_landmarker/float16/1/face_landmarker.task',
)

# Exact SHA-256 digests verified from @mediapipe/tasks-vision@0.10.21 and float16 v1 model.
WASM_MEMBERS: dict[str, tuple[str, str]] = {
    'vision_bundle.js': (
        'package/vision_bundle.cjs',
        'bf58c9b3f592304422947b51e1f7de360c67d4dfeaa900064352da0c5a7c9115',
    ),
    'vision_wasm_internal.js': (
        'package/wasm/vision_wasm_internal.js',
        '4a97e2520ba506c680ecd6ba6acfb146888afa0e2746d57f205352bc6ebb82eb',
    ),
    'vision_wasm_internal.wasm': (
        'package/wasm/vision_wasm_internal.wasm',
        'f00ec4731faa23b3e714d00e88d4d10e2df5c0a427d3a2b4ae6e3526fdd14ef7',
    ),
    'vision_wasm_nosimd_internal.js': (
        'package/wasm/vision_wasm_nosimd_internal.js',
        '927def7b465c51b86e4b3060f93646aca4e27121f4b8fc0483786e407ea9cf1f',
    ),
    'vision_wasm_nosimd_internal.wasm': (
        'package/wasm/vision_wasm_nosimd_internal.wasm',
        '3821ea9b1f7fb8c549ef2a064ef5c85750bf375c545a49fd6eea0df44a95f1f4',
    ),
}

MODEL_FILENAME = 'face_landmarker.task'
MODEL_SHA256 = '64184e229b263107bc2b804c6625db1341ff2bb731874b0bcc2fe6544e0bc9ff'

ALL_EXPECTED: dict[str, str] = {
    **{name: sha for name, (_, sha) in WASM_MEMBERS.items()},
    MODEL_FILENAME: MODEL_SHA256,
}


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open('rb') as fh:
        for chunk in iter(lambda: fh.read(1 << 16), b''):
            h.update(chunk)
    return h.hexdigest()


def is_mediapipe_ready(target_dir: Path = MEDIAPIPE_DIR) -> bool:
    """Return True if all 6 MediaPipe runtime & model files exist with valid non-zero size."""
    return all((target_dir / name).is_file() and (target_dir / name).stat().st_size > 0
               for name in ALL_EXPECTED)


def verify_all(target_dir: Path = MEDIAPIPE_DIR) -> list[str]:
    """Return a list of missing or checksum-mismatched files."""
    problems: list[str] = []
    for name, expected in ALL_EXPECTED.items():
        path = target_dir / name
        if not path.is_file():
            problems.append(f'{name}: missing')
            continue
        actual = sha256_file(path)
        if actual != expected:
            problems.append(f'{name}: sha256 mismatch (got {actual[:12]}, expected {expected[:12]})')
    return problems


def _download_any(urls: tuple[str, ...], timeout: int = 120) -> bytes:
    last_err: Exception | None = None
    for url in urls:
        print(f'Downloading {url} ...', flush=True)
        req = urllib.request.Request(url, headers={'User-Agent': 'kinetic2d-fetch-mediapipe/1.0'})
        try:
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                data = resp.read()
            if data:
                return data
        except (urllib.error.URLError, TimeoutError, OSError) as exc:
            print(f'  mirror failed ({exc}), trying next ...', file=sys.stderr)
            last_err = exc
    raise RuntimeError(f'All download mirrors failed: {last_err}')


def _atomic_write(path: Path, data: bytes) -> None:
    tmp = path.with_suffix(path.suffix + f'.tmp.{os.getpid()}')
    tmp.write_bytes(data)
    tmp.replace(path)


def fetch(target_dir: Path = MEDIAPIPE_DIR, *, force: bool = False) -> None:
    target_dir.mkdir(parents=True, exist_ok=True)

    missing_wasm = [
        name for name, (_, sha) in WASM_MEMBERS.items()
        if force or not (target_dir / name).is_file() or sha256_file(target_dir / name) != sha
    ]
    if missing_wasm:
        tgz_bytes = _download_any(NPM_TARBALL_URLS)
        with tarfile.open(fileobj=io.BytesIO(tgz_bytes), mode='r:gz') as tf:
            for name in missing_wasm:
                member_path, expected_sha = WASM_MEMBERS[name]
                # Try both .cjs and .js if upstream packaging differs slightly.
                member = None
                for candidate in (member_path, member_path.replace('.cjs', '.js')):
                    try:
                        member = tf.getmember(candidate)
                        break
                    except KeyError:
                        continue
                if member is None:
                    raise RuntimeError(f'Member {member_path} not found in tasks-vision-{PKG_VERSION}.tgz')
                extracted = tf.extractfile(member)
                assert extracted is not None
                payload = extracted.read()
                actual_sha = sha256_bytes(payload)
                if actual_sha != expected_sha:
                    raise RuntimeError(
                        f'SHA-256 mismatch for {name}: got {actual_sha}, expected {expected_sha}'
                    )
                _atomic_write(target_dir / name, payload)
                print(f'  verified {name} ({len(payload):,} bytes)')

    model_path = target_dir / MODEL_FILENAME
    if force or not model_path.is_file() or sha256_file(model_path) != MODEL_SHA256:
        model_bytes = _download_any(MODEL_URLS)
        actual_sha = sha256_bytes(model_bytes)
        if actual_sha != MODEL_SHA256:
            raise RuntimeError(
                f'SHA-256 mismatch for {MODEL_FILENAME}: got {actual_sha}, expected {MODEL_SHA256}'
            )
        _atomic_write(model_path, model_bytes)
        print(f'  verified {MODEL_FILENAME} ({len(model_bytes):,} bytes)')


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--dir', type=Path, default=MEDIAPIPE_DIR, help='Target directory')
    parser.add_argument('--check', action='store_true', help='Verify existing files without downloading')
    parser.add_argument('--force', action='store_true', help='Re-download and overwrite existing files')
    args = parser.parse_args(argv)

    if args.check:
        problems = verify_all(args.dir)
        if problems:
            for p in problems:
                print(f'FAIL: {p}', file=sys.stderr)
            return 1
        print(f'OK: all {len(ALL_EXPECTED)} MediaPipe assets verified in {args.dir}')
        return 0

    fetch(args.dir, force=args.force)
    problems = verify_all(args.dir)
    if problems:
        for p in problems:
            print(f'FAIL: {p}', file=sys.stderr)
        return 1
    print(f'Done! All {len(ALL_EXPECTED)} MediaPipe assets ready in {args.dir}')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
