"""Shared Showcase input resolution, validation and mmap packing."""
from collections.abc import Mapping
import json
from pathlib import Path

from catalog_release import asset_name, validate_catalog
from release_io import atomic_write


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
    project: Path,
    font_file: Path | None = None,
    *,
    overrides: Mapping[str, Path] | None = None,
) -> list[tuple[str, Path]]:
    local = project / "assets"
    overrides = overrides or {}
    font = font_file if font_file is not None else _configured_font(project)
    if not font.is_file():
        raise FileNotFoundError(f"Showcase font missing; capacity not verified: {font}")
    catalog_path = overrides.get("catalog.json", local / "catalog.json")
    catalog = json.loads(catalog_path.read_text(encoding="utf-8"))
    entries: dict[str, Path] = {font.name: font, "catalog.json": catalog_path}

    def add(name: str) -> None:
        asset_name(name)
        if name in entries:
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


def build_image(entries, max_size, target, *, portrait=None):
    files = {name: path.read_bytes() for name, path in entries}
    if len(files) != len(entries):
        raise ValueError('Duplicate asset filename')
    validate_catalog(files, target, portrait=portrait)
    max_name_len = 32
    merged_data = bytearray()
    file_info_list: list[tuple[str, int, int, int, int]] = []

    for file_name, data in files.items():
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

    return final_data


def write_image(entries, output, max_size, target):
    data = build_image(entries, max_size, target)
    atomic_write(output, data)
    print(f"Packed {len(entries)} assets -> {output} ({len(data)} / {max_size} bytes)")
