#!/usr/bin/env python3
"""Pack the standalone Tianyi Live Stage Bluetooth speaker assets.bin."""

import argparse
import json
import os
from pathlib import Path
import struct
import sys
import zlib
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
from release_io import atomic_write, directory_lock


def compute_checksum(data: bytes) -> int:
    return sum(data) & 0xFFFF


def sort_key(name: str) -> tuple[str, str]:
    p = Path(name)
    return (p.suffix, p.stem)


def load_full_ui_font(font_path: Path, labels: Path) -> bytes:
    """Validate and bundle the full common CJK + ASCII CBIN font so arbitrary BT song titles render cleanly."""
    scripts = font_path.parent.parent / "scripts"
    if not font_path.is_file() or not (scripts / "glyph_provider.py").is_file():
        raise FileNotFoundError(
            f"Font component missing at {font_path.parent.parent}. Pass --font-file."
        )
    sys.path.insert(0, str(scripts))
    from glyph_provider import CbinFont

    font = CbinFont.from_file(font_path)
    font.assert_wire_compatible()
    text = [
        line.split('"')[1]
        for line in labels.read_text(encoding="utf-8").splitlines()
        if line.startswith("#define STAGE_UI_")
    ]
    chars = sorted(set(map(ord, "".join(text))))
    missing = [chr(ch) for ch in chars if font.glyph(ch) is None]
    if missing:
        raise ValueError(f"Missing UI glyphs {missing!r} in {font_path.name}")
    total_glyphs = sum(cmap["count"] or cmap["length"] for cmap in font.cmaps)
    print(
        f"Stage UI full CJK font: {font_path.name} "
        f"(~{total_glyphs} glyphs, {len(font.data) / 1024:.1f} KiB)"
    )
    return font.data


def pack_assets(entries: list[tuple[str, bytes]], output: Path, max_size: int):
    max_name_len = 32
    merged_data = bytearray()
    file_info_list: list[tuple[str, int, int, int, int]] = []

    for file_name, data in entries:
        file_size = len(data)
        if ( file_name.endswith((".ems1", ".bin", ".rig2")) ):
            merged_data.extend(bytes((-len(merged_data) - 2) % 4))
        file_info_list.append((file_name, len(merged_data), file_size, 0, 0))
        merged_data.extend(b"\x5A\x5A")
        merged_data.extend(data)

    total_files = len(file_info_list)
    mmap_table = bytearray()
    for file_name, offset, file_size, width, height in file_info_list:
        fixed_name = file_name.encode("utf-8").ljust(max_name_len, b"\x00")[:max_name_len]
        mmap_table.extend(fixed_name)
        mmap_table.extend(struct.pack("<IIHH", file_size, offset, width, height))

    combined_data = bytes(mmap_table) + bytes(merged_data)
    checksum = compute_checksum(combined_data)
    header = struct.pack("<III", total_files, checksum, len(combined_data))
    payload = header + combined_data
    if len(payload) > max_size:
        raise ValueError(
            f"Asset image {len(payload)} bytes exceeds partition limit {max_size} bytes"
        )
    output.parent.mkdir(parents=True, exist_ok=True)
    caches, _ = validate_stage(dict(entries))
    atomic_write(output, payload)
    print(
        f"Packed {total_files} assets -> {output} "
        f"({len(payload) / 1048576:.2f} MiB / {max_size / 1048576:.2f} MiB max)"
    )
    return caches


def read_role(path: Path, *, allow_rig1=False, dependencies: set[Path] | None = None) -> bytes:
    if dependencies is not None:
        dependencies.add(path.resolve())
    if path.suffix == ".json":
        sys.path.insert(0, str(ROOT / "tools/rig2"))
        from registered_art import compile_sheet
        data = compile_sheet(path, fmt="rig2", dependencies=dependencies)
    else:
        data = path.read_bytes()
    if allow_rig1 and data[:4] == b"RIG1":
        return data
    rig_info(data, path)
    return data


def write_depfile(depfile: Path, output: Path, dependencies: set[Path]):
    def esc(path: Path) -> str:
        return (
            str(path)
            .replace("\\", "\\\\")
            .replace(" ", "\\ ")
            .replace("#", "\\#")
            .replace("$", "$$")
        )

    ordered = sorted(p.resolve() for p in dependencies)
    lines = [f"{esc(output)}: \\"] if ordered else [f"{esc(output)}:"]
    for idx, dep in enumerate(ordered):
        suffix = " \\" if idx + 1 < len(ordered) else ""
        lines.append(f"  {esc(dep)}{suffix}")
    depfile.parent.mkdir(parents=True, exist_ok=True)
    atomic_write(depfile, ("\n".join(lines) + "\n").encode("utf-8"))


def rig_info(data, path):
    if len(data) < 16 or data[:4] != b"RIG2":
        raise ValueError(f"Expected a RIG2 model: {path}")
    size = struct.unpack_from("<I", data, 4)[0]
    if not 96 <= size <= 16 * 1024 * 1024:
        raise ValueError(f"Unsupported RIG2 size: {path}")
    decoder = zlib.decompressobj()
    raw = decoder.decompress(data[8:], size + 1)
    if not decoder.eof or decoder.unused_data or len(raw) != size:
        raise ValueError(f"Malformed RIG2: {path}")
    flags = struct.unpack_from("<I", raw, 76)[0]
    if flags & ~0x1fff or not flags & 0x80:
        raise ValueError(f"Unsupported or noncanonical RIG2 flags {flags:#x}: {path}")
    count = struct.unpack_from("<H", raw, 86)[0]
    if not 1 <= count <= 1024:
        raise ValueError(f"Invalid RIG2 texture count: {count}")
    offset, largest = 88, 0
    for _ in range(count):
        if offset + 8 > len(raw):
            raise ValueError(f"Truncated texture pool: {path}")
        w, h = struct.unpack_from("<HH", raw, offset + 4)
        if not 1 <= w <= 480 or not 1 <= h <= 480:
            raise ValueError(f"Invalid texture dimensions: {w}x{h}")
        size = 4 * w * h
        largest = max(largest, size)
        offset += 8 + size
    if offset >= len(raw):
        raise ValueError(f"Truncated RIG2: {path}")
    return dict(flags=f"0x{flags:04x}", compressed_bytes=len(data), inflated_bytes=len(raw),
                texture_count=count, largest_texture_bytes=largest,
                body_density=2 if flags & 0x400 else 1, head_density=2 if flags & 0x200 else 1)


def _host_run(command, label, cwd=None):
    env = os.environ.copy()
    for key in ("CC", "CXX", "CPP", "AR", "AS", "LD", "CFLAGS", "CXXFLAGS", "CPPFLAGS",
                "LDFLAGS", "CMAKE_TOOLCHAIN_FILE", "CMAKE_PREFIX_PATH", "CMAKE_GENERATOR",
                "CMAKE_GENERATOR_PLATFORM", "CMAKE_GENERATOR_TOOLSET", "CMAKE_SYSROOT"):
        env.pop(key, None)
    try:
        result = subprocess.run(command, cwd=cwd, env=env, capture_output=True,
                                text=True, errors="replace", timeout=180)
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise ValueError(f"{label}: {exc}") from exc
    if result.returncode:
        raise ValueError(f"{label} (exit {result.returncode})\n{result.stderr}\n{result.stdout}")
    return result.stdout


def validate_stage(files, *, preview=False, ms=0):
    """Exercise the actual primary, secondary, motion and hand loaders together."""
    host = ROOT / "projects/tianyi_stage/host"
    build = ROOT / "build/stage-pack-check-native"
    build.mkdir(exist_ok=True, parents=True)
    with directory_lock(build):
        for args in (["-S", host, "-B", build, "-DCMAKE_BUILD_TYPE=Release"],
                     ["--build", build, "--target", "stage_vmd_test", "-j4"]):
            _host_run(["cmake", *args], "Host probe build failed (requires native C/C++ and zlib)")
    primary = next(n for n in ("stage_primary.rig2", "tianyi_live.ems1", "stage_role.rig2")
                   if n in files)
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        for name, data in files.items():
            if Path(name).name != name:
                raise ValueError(f"Invalid stage filename: {name}")
            (work / name).write_bytes(data)
        secondary = "stage_role.rig2"
        dual = secondary in files and secondary != primary
        command = [build / "stage_vmd_test", primary, work, "--preview" if preview else "--check-pack",
                   secondary if dual else "-",
                   "hands.bin" if "hands.bin" in files else "-"]
        if preview:
            command.append(str(ms))
        output = _host_run(command, f"Native stage loader rejected {primary} or accompanying assets", work)
        records = [line.removeprefix("K2D_CACHE ") for line in output.splitlines()
                   if line.startswith("K2D_CACHE ")]
        try:
            record, = records
            data = json.loads(record)
            caches = {primary: data["primary"]}
            if dual:
                caches[secondary] = data["secondary"]
            if any(type(v) is not int or v < 0 for v in caches.values()):
                raise ValueError("Invalid cache size")
        except (KeyError, TypeError, ValueError) as exc:
            raise ValueError(f"Invalid native stage cache report: {output}") from exc
        return caches, (work / 'frame.rgb565').read_bytes() if preview else None


def read_background(bg):
    raw = bg.read_bytes()
    size = 480 * 480 * 2
    if raw[:8] != b"ZBG1" + struct.pack("<I", size):
        raise ValueError("Expected a 480x480 ZBG1 background")
    decoder = zlib.decompressobj()
    if len(decoder.decompress(raw[8:], size + 1)) != size or not decoder.eof or decoder.unused_data:
        raise ValueError("Malformed ZBG1 background")
    return raw


def main():
    project_dir = Path(__file__).resolve().parent.parent
    wardrobe = project_dir / "wardrobe"
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--partition-size", type=lambda s: int(s, 0), default=0xAF0000)
    parser.add_argument(
        "--font-file",
        type=Path,
        default=project_dir
        / "managed_components/78__xiaozhi-fonts/cbin/font_noto_sans_common_16_4.bin",
    )
    parser.add_argument(
        "--role-rig",
        type=Path,
        default=None,
        help="Optional rig.json or .rig2 bundle to pack as stage_role.rig2 for S31 stage override",
    )
    parser.add_argument("--primary-rig", type=Path,
                        help="Use a RIG2 primary instead of EMS1. --role-rig then selects a companion.")
    parser.add_argument("--hand-atlas", type=Path, help="Optional HND1 hand atlas (.bin or .json)")
    parser.add_argument("--background", type=Path, help="Optional 480x480 RGB565 ZBG1 backdrop")
    parser.add_argument("--with-native", action="store_true", help="Keep Tianyi EMS1 alongside --role-rig")
    parser.add_argument("--allow-rig1", action="store_true",
                        help="Allow a legacy RIG1 via --role-rig only with EMS1 or alone")
    parser.add_argument("--depfile", type=Path,
                        help="Optional Makefile depfile listing all resolved inputs (including manifest PNG sheets)")
    args = parser.parse_args()
    if args.allow_rig1 and (args.primary_rig or not args.role_rig):
        parser.error("--allow-rig1 requires --role-rig without --primary-rig")
    if args.primary_rig and args.with_native:
        parser.error("--primary-rig cannot be combined with --with-native")
    if args.with_native and not args.role_rig:
        parser.error("--with-native requires --role-rig")

    deps: set[Path] = set()
    labels = project_dir / "main/stage_ui_text.h"
    deps.add(labels.resolve())
    include_native = args.with_native or not (args.primary_rig or args.role_rig)
    bg = args.background or wardrobe / "live_stage.bg"
    deps.add(bg.resolve())
    raw = read_background(bg)
    entries = [("live_stage.bg", raw)]
    if include_native:
        native_path = wardrobe / "tianyi_live.ems1"
        deps.add(native_path.resolve())
        native = native_path.read_bytes()
        if native[:4] != b"EMS1":
            raise ValueError("Expected native EMS1")
        entries.append(("tianyi_live.ems1", native))
    if args.primary_rig is not None:
        entries.append(("stage_primary.rig2", read_role(args.primary_rig, dependencies=deps)))
    if args.role_rig is not None:
        entries.append(("stage_role.rig2", read_role(args.role_rig, allow_rig1=args.allow_rig1, dependencies=deps)))
    if args.hand_atlas is not None:
        deps.add(args.hand_atlas.resolve())
        if args.hand_atlas.suffix == ".json":
            sys.path.insert(0, str(project_dir.parent.parent / "tools/rig2"))
            from hand_atlas import compile_hands
            hands = compile_hands(args.hand_atlas, dependencies=deps)
        else:
            hands = args.hand_atlas.read_bytes()
        if hands[:4] != b"HND1":
            raise ValueError("Expected an HND1 hand atlas")
        entries.append(("hands.bin", hands))
    vmd_main = project_dir.parent / "tianyi_vmd/main"
    for vmd_name in ("dance.bin", "extra.bin", "fingers.bin", "idle_vrma.bin"):
        vmd_path = vmd_main / vmd_name
        if not vmd_path.is_file():
            raise FileNotFoundError(f"Missing required VMD pack resource: {vmd_path}")
        deps.add(vmd_path.resolve())
        entries.append((vmd_name, vmd_path.read_bytes()))
    deps.add(args.font_file.resolve())
    entries.append(("font_stage_ui.bin", load_full_ui_font(args.font_file, labels)))
    entries.sort(key=lambda item: sort_key(item[0]))
    pack_assets(entries, args.output, args.partition_size)
    if args.depfile is not None:
        write_depfile(args.depfile, args.output, deps)


if __name__ == "__main__":
    main()
