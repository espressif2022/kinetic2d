#!/usr/bin/env python3
"""Pack the default Showcase EMS1 roster, detached props, and CJK font into assets.bin."""

from __future__ import annotations

import argparse
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
import showcase_assets
from release_io import directory_lock

SHOWCASE_PARTITION_LIMIT = showcase_assets.SHOWCASE_PARTITION_LIMIT


def collect_inputs(repo, font_file=None, *, overrides=None):
    return showcase_assets.collect_inputs(repo / "projects/roster_showcase", font_file, overrides=overrides)


def pack_assets(entries, output, max_size):
    showcase_assets.write_image(entries, output, max_size, "roster_showcase")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--partition-size", type=lambda s: int(s, 0), default=SHOWCASE_PARTITION_LIMIT)
    parser.add_argument("--font-file", type=Path, default=None)
    args = parser.parse_args()

    repo = args.repo.resolve()
    with directory_lock(repo / "projects/roster_showcase" / "assets", shared=True):
        entries = collect_inputs(repo, args.font_file.resolve() if args.font_file else None)
        pack_assets(entries, args.output.resolve(), args.partition_size)


if __name__ == "__main__":
    main()
