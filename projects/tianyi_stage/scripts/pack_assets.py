#!/usr/bin/env python3
"""Pack the standalone Tianyi Live Stage Bluetooth speaker assets.bin."""

import argparse
from pathlib import Path
import struct
import sys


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


def pack_assets(entries: list[tuple[str, Path | bytes]], output: Path, max_size: int) -> None:
    max_name_len = 32
    merged_data = bytearray()
    file_info_list: list[tuple[str, int, int, int, int]] = []

    for file_name, file_path in entries:
        data = file_path.read_bytes() if isinstance(file_path, Path) else file_path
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
    output.write_bytes(payload)
    print(
        f"Packed {total_files} assets -> {output} "
        f"({len(payload) / 1048576:.2f} MiB / {max_size / 1048576:.2f} MiB max)"
    )


def main() -> None:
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
    parser.add_argument("--hand-atlas", type=Path, help="Optional HND1 hand atlas (.bin or .json)")
    parser.add_argument("--with-native", action="store_true", help="Keep Tianyi EMS1 alongside --role-rig")
    args = parser.parse_args()
    if args.with_native and not args.role_rig:
        parser.error("--with-native requires --role-rig")

    labels = project_dir / "main/stage_ui_text.h"
    required = ("live_stage.bg",) if args.role_rig and not args.with_native else ("tianyi_live.ems1", "live_stage.bg")
    for name in required:
        if not (wardrobe / name).is_file():
            raise FileNotFoundError(f"Missing required stage resource: {wardrobe / name}")

    entries: list[tuple[str, Path | bytes]] = [
        (name, wardrobe / name) for name in required
    ]
    if args.role_rig is not None:
        if args.role_rig.suffix == ".json":
            sys.path.insert(0, str(project_dir.parent.parent / "tools/rig2"))
            from registered_art import compile_sheet
            entries.append(("stage_role.rig2", compile_sheet(args.role_rig, fmt="rig2")))
        else:
            entries.append(("stage_role.rig2", args.role_rig))
    if args.hand_atlas is not None:
        if args.hand_atlas.suffix == ".json":
            sys.path.insert(0, str(project_dir.parent.parent / "tools/rig2"))
            from hand_atlas import compile_hands
            hands = compile_hands(args.hand_atlas)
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
        entries.append((vmd_name, vmd_path))
    entries.append(("font_stage_ui.bin", load_full_ui_font(args.font_file, labels)))
    entries.sort(key=lambda item: sort_key(item[0]))
    pack_assets(entries, args.output, args.partition_size)


if __name__ == "__main__":
    main()
