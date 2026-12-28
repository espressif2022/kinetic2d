#!/usr/bin/env python3
"""Build a host probe of Kinetic2D's real player and capture the reference takes."""

import argparse
from pathlib import Path
import subprocess
import tempfile


HERE = Path(__file__).resolve().parent
PLAYER_MAIN = Path("projects/tianyi_vmd/main")
SEQUENCES = ("turn", "idle", "dance")


def instrument_demo(source):
    def replace(old, new):
        nonlocal source
        if source.count(old) != 1:
            raise ValueError(f"Expected one occurrence in demo.c of {old!r}")
        source = source.replace(old, new)

    replace(
        "    step_idle_scheduler(dt);",
        "    if (!capture_turn_enabled) step_idle_scheduler(dt);",
    )
    replace(
        "    solve(world,ms,from,mix);",
        "    if (capture_turn_enabled) capture_turn_pose(world);\n"
        "    else solve(world,ms,from,mix);",
    )
    replace(
        "bool demo_step(uint16_t *frame",
        '#include "capture_pose.inc"\n\nbool demo_step(uint16_t *frame',
    )
    replace(
        "    float body_yaw   = stage.f_body_yaw;",
        "    if (capture_turn_enabled) {\n"
        "        stage.f_body_yaw = stage.f_pelvis_yaw = capture_body_yaw;\n"
        "        stage.f_head_yaw = capture_head_yaw;\n"
        "    }\n"
        "    float body_yaw   = stage.f_body_yaw;",
    )
    replace(
        "    // 1) Skirt (registered outfits",
        "    capture_garment_start = order_used;\n"
        "    // 1) Skirt (registered outfits",
    )
    replace(
        "    // 2) Neck and upper garment\n"
        "    if (registered) {\n"
        "        float jaw_sx = head_sx, jaw_sy = head_sy;",
        "    // 2) Neck and upper garment\n"
        "    float jaw_sx = head_sx, jaw_sy = head_sy;\n"
        "    if (registered) {",
    )
    replace(
        "    // 3) Head + Hair / Twin-tails",
        "    capture_head_start = order_used;\n"
        "    // 3) Head + Hair / Twin-tails",
    )
    replace(
        "    // Smooth C1 ankle separation & chibi leg reach compression",
        "    capture_head_end = order_used;\n"
        "    binding = (CaptureBinding){\n"
        "        .head_pivot = {head_sx, head_sy}, .jaw = {jaw_sx, jaw_sy},\n"
        "        .skull = skull, .head_yaw = head_yaw, .head_pitch = head_pitch,\n"
        "        .roll = roll, .head_scale = head_scale, .head_a = ha, .head_b = hb,\n"
        "        .head_mix = w_head, .waist = {shirt_p.x, shirt_p.y},\n"
        "        .collar = {collar_sx, collar_sy}, .collar_lx = collar_lx,\n"
        "        .shirt = shirt, .hip = hip, .torso_yaw = torso_yaw, .chest_yaw = body_yaw,\n"
        "        .pelvis_yaw = pelvis_yaw, .tilt = tilt, .torso_scale = shirt_scale,\n"
        "        .torso_a = va, .torso_b = vb, .torso_mix = w_torso, .front_w = front_w,\n"
        "    };\n\n"
        "    // Smooth C1 ankle separation & chibi leg reach compression",
    )
    replace(
        "        memcpy(screen+y*480+left,dst+left,(right-left)*sizeof(*dst));",
        "        if (capture_depth) {\n"
        "            for (int x = left; x < right; ++x)\n"
        "                capture_depth[y * 480 + x] = depth[x] == 0x7f7f ? INT16_MAX : depth[x];\n"
        "        }\n"
        "        memcpy(screen+y*480+left,dst+left,(right-left)*sizeof(*dst));",
    )
    return source


def parse_args():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", required=True, type=Path, help="Kinetic2D source checkout")
    parser.add_argument("--show", required=True, type=Path, help="Directory containing the stage assets")
    parser.add_argument("--out", required=True, type=Path, help="Directory for the raw movies and JSONL")

    parser.add_argument("--motion-dir", type=Path, help="Directory containing motion banks (defaults to the player directory)")
    parser.add_argument("--rig", type=Path, help="Defaults to concert.rig2 under --show")
    parser.add_argument("--background", type=Path, help="Defaults to garden.bg under --show")
    parser.add_argument("--hands", type=Path, help="Defaults to palms.bin under --show")
    parser.add_argument("--sequence", choices=SEQUENCES, action="append", help="Capture one or more of these takes")
    parser.add_argument("--zoom", type=float, default=0.85)
    parser.add_argument("--focus-y", type=float, default=240.0)
    return parser.parse_args()


def main():
    args = parse_args()
    repo = args.repo.resolve(strict=True)
    out = args.out.resolve()
    build = out / ".build"
    show = args.show.resolve(strict=True)
    motion = args.motion_dir or repo / PLAYER_MAIN
    assets = [args.rig or show / "concert.rig2", args.background or show / "garden.bg",
              args.hands or show / "palms.bin", motion / "dance.bin", motion / "extra.bin",
              motion / "fingers.bin", motion / "idle_vrma.bin"]
    assets = [str(path.resolve(strict=True)) for path in assets]
    instrumented = instrument_demo((repo / PLAYER_MAIN / "demo.c").read_text(encoding="utf-8"))
    build.mkdir(parents=True, exist_ok=True)
    generated = build / "instrumented_demo.c"
    if not generated.exists() or generated.read_text(encoding="utf-8") != instrumented:
        generated.write_text(instrumented, encoding="utf-8")
    subprocess.run(["cmake", "-S", str(HERE), "-B", str(build), "-DCMAKE_BUILD_TYPE=Release",
                    f"-DKINETIC2D_SOURCE={repo}"], check=True)
    subprocess.run(["cmake", "--build", str(build), "--target", "reference_capture", "surface", "--parallel"], check=True)
    out.mkdir(parents=True, exist_ok=True)
    for sequence in dict.fromkeys(args.sequence or SEQUENCES):
        with tempfile.TemporaryDirectory(prefix=f".{sequence}-", dir=out) as staging:
            prefix = str(Path(staging) / sequence)
            subprocess.run([str(build / "reference_capture"), sequence, prefix, str(args.zoom),
                            str(args.focus_y), *assets], check=True)
            for path in Path(staging).iterdir():
                path.replace(out / path.name)


if __name__ == "__main__":
    main()
