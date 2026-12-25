#!/usr/bin/env python3
"""Pack the default Showcase EMS1 roster, detached props, and CJK font into assets.bin."""

from __future__ import annotations

import argparse
from collections.abc import Mapping
import json
from pathlib import Path


SHOWCASE_PARTITION_LIMIT = 0xAF0000
FONT_COMPONENT = "78__xiaozhi-fonts"
FONT_ASSET = Path("cbin/font_noto_sans_common_16_4.bin")


def compute_checksum(data: bytes) -> int:
    return sum(data) & 0xFFFF


def sort_key(name: str) -> tuple[str, str]:
    p = Path(name)
    return (p.suffix, p.stem)


def _configured_font(project: Path) -> Path:
    description = project / "build/project_description.json"
    if description.is_file():
        build = json.loads(description.read_text(encoding="utf-8"))
        project_path = build.get("project_path")
        if project_path and Path(project_path).resolve() == project.resolve():
            component = build.get("build_component_info", {}).get(FONT_COMPONENT, {})
            if component.get("dir"):
                return Path(component["dir"]) / FONT_ASSET
    return project / "managed_components" / FONT_COMPONENT / FONT_ASSET


def collect_inputs(
    repo: Path,
    font_file: Path | None = None,
    *,
    overrides: Mapping[str, Path] | None = None,
) -> list[tuple[str, Path]]:
    project = repo / "projects/roster_showcase"
    local = project / "assets"
    overrides = overrides or {}
    font = font_file if font_file is not None else _configured_font(project)
    if not font.is_file():
        raise FileNotFoundError(f"Showcase font missing; capacity not verified: {font}")
    catalog_path = overrides.get("catalog.json", local / "catalog.json")
    catalog = json.loads(catalog_path.read_text(encoding="utf-8"))
    entries: dict[str, Path] = {font.name: font, "catalog.json": catalog_path}

    def add(name: str) -> None:
        if not name or name in entries:
            return
        path = overrides.get(name, local / name)
        if not path.is_file():
            raise FileNotFoundError(f"Showcase asset missing: {name}")
        entries[name] = path

    for avatar in catalog["avatars"]:
        for look in [avatar, *avatar.get("outfits", [])]:
            for key in ("scene_file", "prop_file"):
                if key in look:
                    add(look[key])

    return sorted(entries.items(), key=lambda item: sort_key(item[0]))


def pack_assets(entries: list[tuple[str, Path]], output: Path, max_size: int) -> None:
    max_name_len = 32
    merged_data = bytearray()
    file_info_list: list[tuple[str, int, int, int, int]] = []

    for file_name, file_path in entries:
        data = file_path.read_bytes()
        file_size = len(data)
        if (file_name.startswith("font_noto_sans_common_") and file_name.endswith(".bin")) or file_name.endswith(".ems1"):
            # Align payload start (after 2-byte 0x5A5A prefix) to 4 bytes for direct flash XIP read.
            merged_data.extend(bytes((-len(merged_data) - 2) % 4))
        file_info_list.append((file_name, len(merged_data), file_size, 0, 0))
        merged_data.extend(b"\x5A\x5A")
        merged_data.extend(data)

    mmap_table = bytearray()
    for file_name, offset, file_size, width, height in file_info_list:
        name_bytes = file_name.encode("utf-8")
        if len(name_bytes) > max_name_len:
            raise ValueError(f"Asset name exceeds {max_name_len} bytes: {file_name}")
        mmap_table.extend(name_bytes.ljust(max_name_len, b"\0"))
        mmap_table.extend(file_size.to_bytes(4, "little"))
        mmap_table.extend(offset.to_bytes(4, "little"))
        mmap_table.extend(width.to_bytes(2, "little"))
        mmap_table.extend(height.to_bytes(2, "little"))

    combined = bytes(mmap_table) + bytes(merged_data)
    checksum = compute_checksum(combined)
    header = (
        len(file_info_list).to_bytes(4, "little")
        + checksum.to_bytes(4, "little")
        + len(combined).to_bytes(4, "little")
    )
    final_data = header + combined

    if len(final_data) > max_size:
        raise ValueError(
            f"Packed assets.bin ({len(final_data)} bytes) exceeds partition limit ({max_size} bytes)"
        )

    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_bytes(final_data)
    print(
        f"Packed {len(file_info_list)} assets -> {output} "
        f"({len(final_data) / (1024 * 1024):.2f} MiB / {max_size / (1024 * 1024):.2f} MiB max)"
    )


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--partition-size", type=lambda s: int(s, 0), default=SHOWCASE_PARTITION_LIMIT)
    parser.add_argument("--font-file", type=Path, default=None)
    args = parser.parse_args()

    repo = args.repo.resolve()
    entries = collect_inputs(repo, args.font_file.resolve() if args.font_file else None)
    pack_assets(entries, args.output.resolve(), args.partition_size)


if __name__ == "__main__":
    main()
