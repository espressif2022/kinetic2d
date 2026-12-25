<div align="center">

# Kinetic2D

**A C11 character animation engine for embedded displays**

Turn a portrait into a talking avatar or animate layered SVGs across multiple views. Preview the same EMS1 scene on a desktop and an ESP32.

[简体中文](README.md) · [Quick Face](#quick-face) · [Motion Rig](#motion-rig) · [ESP32](#esp32) · [Agent skills](#agent-skills)

[![Host CI](https://github.com/espressif2022/kinetic2d/actions/workflows/host-ci.yml/badge.svg)](https://github.com/espressif2022/kinetic2d/actions/workflows/host-ci.yml)

<img src="docs/images/kinetic2d.gif" width="752" alt="Lihe speaking, Mochi waving and turning, and Xingling following a simulated pointer">

<sub>Lihe · audio-level mouth animation　|　Mochi · wave and turn　|　Xingling · pointer tracking</sub>

</div>

The animation above uses the native C player with simulated inputs. The blue dot marks the pointer. The runtime renders RGB565 pixels without a dependency on LVGL, SDL or a particular LCD driver.

## Pick a starting point

| What you have | What to try |
| --- | --- |
| A C compiler and CMake | [Render one frame](examples/esp32-minimal/README.md#english) with no Python, model downloads or hardware |
| A front-facing PNG, JPEG or WebP | [Quick Face Studio](#quick-face) for blinks, speech and head movement |
| Layered SVGs and animation tracks | [Motion Rig](#motion-rig) for pivots, deformation and view switching |
| A board and your own LCD driver | [Minimal ESP-IDF player](#esp32) with a single display callback |

## Render one frame

From the repository root, run the following commands on a desktop.

```sh
cmake -S examples/esp32-minimal/host -B build/mini
cmake --build build/mini -j
ctest --test-dir build/mini --output-on-failure
```

[View the expected output](docs/images/minimal.png). The test writes `build/mini/portrait.ppm` and checks that the talk level changes the rendered pixels. The same [playback code](examples/esp32-minimal/main/portrait.c) runs on ESP-IDF.

## Quick Face

Use Python 3.10+, CMake and a C compiler. A virtual environment is recommended.

```sh
python3 -m pip install -r tools/quick_face/requirements.txt
cmake -S tools/quick_face -B tools/quick_face/build -DCMAKE_BUILD_TYPE=Release
cmake --build tools/quick_face/build -j
python3 tools/quick_face/serve.py
```

Open [Quick Face Studio](http://127.0.0.1:8765/) and drop in [Lihe](examples/quick-face-bust/lihe.png) or a portrait of your own. Check both eyes and the closed mouth line. If the automatic points miss, click the left eye, right eye and mouth as seen on screen. Adjust each eye box to cover the iris without painting over bangs. Review the closed eyes and open mouth before exporting.

<img src="docs/images/quick-face-studio.png" width="740" alt="Quick Face Studio showing Lihe, the facial anchors and native preview frames">

The screenshot uses the [calibrated Lihe example](examples/quick-face-bust/README.md). NumPy and manual placement work offline. Optional MediaPipe inference runs in the browser only. To rebuild the sample on Linux with GNU patch, CMake and sanitizer support, run `python3 examples/quick-face-bust/build.py`.

[Quick Face Showcase](projects/quick_face_showcase/README.md) cycles through ten calibrated portraits on ESP32-S31. Speech is driven by a synthetic level envelope. No speech service or XiaoZhi submodule is required.

![Ten portraits captured on an ESP32-S31](projects/quick_face_showcase/preview.png)

## Motion Rig

<img src="docs/images/roster_showcase_live.png" width="240" align="right" alt="Full-body character running in Roster Showcase">

Define parts in SVG, set up pivots and view mappings in [Tidewatch](examples/host-avatar-scene/tidewatch.scene.json), and share [one wave motion](examples/host-avatar-scene/wave.motion.json) across three views.

```sh
mkdir -p build
python3 tools/compile_scene.py examples/host-avatar-scene/tidewatch.scene.json \
  --ems1 build/tidewatch.ems1 --all-views
```

[Roster Showcase](projects/roster_showcase/README.md) demonstrates turning, walking, outfit changes and touch or IMU input. Each character needs its own views and motion tracks.

<br clear="right">

## ESP32

With ESP-IDF 6.2 activated and an ESP32-S3 with octal PSRAM, build the [minimal example](examples/esp32-minimal/README.md#english).

```sh
idf.py -C examples/esp32-minimal set-target esp32s3
idf.py -C examples/esp32-minimal build
```

By default it logs a pixel sample over serial. Replace [present_rgb565](examples/esp32-minimal/main/main.c) to drive a panel. The minimal project uses standard IDF partitions. Use a Mosaico project below for Iris updates.

| Measurement | Result | Scope |
| --- | --- | --- |
| Single framebuffer | 450 KiB | 480 × 480 RGB565, excludes textures, runtime and UI |
| Lihe EMS1 | 143.6 KiB | [Bundled portrait](projects/quick_face_showcase/assets/bust02.ems1) |
| Minimal app binary | 446.1 KiB on S3, 460 KiB on S31 | ESP-IDF 6.2 cross-builds with Lihe, no LCD driver |
| Quick Face Showcase | 18.12 FPS | Mean of render-loop samples over one ten-character cycle on S31. No bilinear filtering. This is not panel refresh rate. |

The following apps require `MOSAICO_VIBE_ROOT` pointing to an esp-mosaico-vibe checkout with board dependencies. Only XiaoZhi needs the upstream submodule. Check partition layouts before switching apps.

| Application | Build from the repository root |
| --- | --- |
| [Ten portraits](projects/quick_face_showcase/README.md) | `idf.py --preview -C projects/quick_face_showcase build` |
| [Full-body characters](projects/roster_showcase/README.md) | `idf.py --preview -C projects/roster_showcase build` |
| [XiaoZhi voice assistant](projects/xiaozhi_dafeiyu/README.md) | `./projects/xiaozhi_dafeiyu/build.sh` |

## Agent skills

Try this in a client that discovers repository skills.

> Use $kinetic2d-quick-face to make an EMS1 portrait from this image. Show the idle, blink, quiet and open-mouth frames. Check the bangs and mouth line before any device update.

[Quick Face skill](.agents/skills/kinetic2d-quick-face/SKILL.md) covers calibration, review and registration. [Motion Rig skill](.agents/skills/kinetic2d-motion-rig/SKILL.md) covers layered SVG scenes and multi-view tests.

## Runtime and licensing

Both authoring paths compile to EMS1. The [C11 runtime](components/emote_motion/README.md) loads the scene, mixes channels, deforms meshes and renders into your framebuffer. See [integration notes](docs/integration.md) for host tests and input handling.

The engine and tools use Apache-2.0. The XiaoZhi integration includes MIT and Apache-2.0 code. Some artwork is restricted to non-commercial demonstrations, and Dafeiyu has attribution and share-alike terms. Check [LICENSE](LICENSE) and [third-party notices](THIRD_PARTY_NOTICES.md) before redistributing assets.
