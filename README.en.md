<div align="center">

# Kinetic2D

**A C11 character animation engine for embedded displays**

Turn a portrait into an expressive talking avatar, animate layered SVGs across multiple views, or bake multi-view PNG atlases into RIG2 for a 2.5D skeletal dance stage. Desktop and ESP32 share the same C11 renderer.

[简体中文](README.md) · [Quick Face](#quick-face) · [Motion Rig](#motion-rig) · [2.5D Stage](#stage) · [ESP32](#esp32) · [Agent skills](#agent-skills)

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
| Multi-view layered PNG atlases (`manifest.json`) | [2.5D Stage & RIG2](examples/rig2/README.md) for VMD/VRMA dance playback and Bluetooth audio sync |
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

The screenshot uses the [calibrated Lihe example](examples/quick-face-bust/README.md). NumPy and manual placement work offline. Optional MediaPipe inference runs in the browser only. To rebuild the sample on Linux with CMake and sanitizer support, run `python3 examples/quick-face-bust/build.py`.

[Quick Face Showcase](projects/quick_face_showcase/README.md) cycles through ten calibrated portraits on ESP32-S31 with eight expressions (idle, speak, happy, sparkle, shy, surprised, angry, and teary). Speech is driven by a synthetic level envelope. No speech service or XiaoZhi submodule is required.

![Ten portraits captured on an ESP32-S31](projects/quick_face_showcase/preview.png)

## Motion Rig

To make a character walk across the screen, turn and run back, author the views and gait clips first. The player selects a view for each heading and advances the gait according to distance traveled. These host renders use assets from [Roster Showcase](projects/roster_showcase/README.md).

| Mochi · walk and run | Lili · wave and smile | Dafeiyu · follow touch |
| :---: | :---: | :---: |
| ![Mochi walks right, turns and runs left](docs/images/motion-mochi_inspector.gif) | ![Lili winks and waves in a straw hat, then raises both hands and smiles in a winter outfit](docs/images/motion-lili.gif) | ![Dafeiyu leans and reaches toward the blue dot](docs/images/motion-dafeiyu.gif) |
| 22 views and stride control | Picnic dress and winter coat | Blue dot shows simulated touch |

Dafeiyu features the character 溟月 by 上善无形, with rigging based on work by ZipZipPipe. The animation is shared under [CC BY-NC-SA 4.0](https://creativecommons.org/licenses/by-nc-sa/4.0/). Lili is for non-commercial technical demonstrations only. [Asset notices](THIRD_PARTY_NOTICES.md)

### Choose an authoring path

| Goal | Quick Face | Motion Rig | 2.5D Stage · RIG2 |
| --- | --- | --- | --- |
| Starting material | One front-facing portrait | Layered SVGs, pivots and tracks | Multi-view layered PNG atlases and `manifest.json` |
| Output & player | EMS1 → `em_scene_player` | EMS1 → `em_scene_player` | RIG2 (plus legacy 16-view EMS1) → `tianyi_vmd/demo.c` |
| Expression and interaction | Calibrate eyes and mouth for blinks, speech, 8 expressions and head movement | Bind facial expressions, limbs and live input to separate channels | Live Bluetooth beat/vocal analysis driving full-body dance, lip-sync and hand poses |
| Turns and motion | Designed for front-facing portraits | Supply views and gaits, with optional outfits | Shared offline VMD/VRMA dance and idle banks with 360° view switching |

All three paths run on the same `emote_motion` C11 renderer. Quick Face and Motion Rig compile to EMS1; the 2.5D stage bakes layered PNG atlases into RIG2. The scene compiler does not infer a back view, hidden limbs or a walk cycle from a single PNG.

**Combining motion at runtime.** Parent nodes carry props with an arm, and textured meshes deform clothing. Separate action layers let speech respond to audio levels while the body follows a clip. On the device, touch or BMI270 input can drive gaze, head and shoulder movement. The [roster catalog](projects/roster_showcase/assets/catalog.json) maps outfits to models and skins.

### Adjust one binding across three views

[Tidewatch](examples/host-avatar-scene/tidewatch.scene.json) shares [one 1.6-second wave](examples/host-avatar-scene/wave.motion.json) across three views. The left-facing view draws the sleeve and prism behind the jacket.

![Tidewatch waving in sync at 270, 0 and 90 degrees](docs/images/tidewatch.gif)

1. **Draw the parts.** Give each movable shape in the [SVG](examples/host-avatar-scene/tidewatch-front.svg) an ID such as `sleeve` or `helmet`.
2. **Set pivots.** In `.scene.json`, parent the sleeve node `carrier` to the chest. Each view can override pivots and draw order. The prism follows the arm and uses a `curve_spring` deformer.
3. **Animate.** Keyframe `arm_wave` in `.motion.json`. Change the `carrier` rotation binding's `scale` from `0.38` to `0.20` in the scene. The front and right views show a smaller wave with the same timing.

Build the scene and verify the three views with the native loader from the repository root.

```sh
cmake -S components/emote_motion -B build/host
cmake --build build/host -j
python3 tools/compile_scene.py examples/host-avatar-scene/tidewatch.scene.json \
  --ems1 build/tidewatch.ems1 --all-views
build/host/emote_scene_loader_tests build/tidewatch.ems1
```

[Preview and compare frames](examples/host-avatar-scene/README.md#preview) · [Stride and turn API](components/emote_motion/include/emote_motion/widget/em_scene_locomotion.h) · [Touch and BMI270 response](projects/roster_showcase/main/parallax_follow.h) · [Device screenshot](docs/images/roster_showcase_live.png)

<a id="stage"></a>
### 2.5D Skeletal Stage & RIG2 (Bluetooth Dual-Idol)

Alongside Quick Face and Motion Rig (both driven by `em_scene_player`), the repository includes a **2.5D skeletal stage pipeline** (`projects/tianyi_stage` + `projects/tianyi_vmd` + `tools/rig2`) built on `emote_motion`. It drives full-body dances and lip-sync from pre-packed VMD/VRMA motion banks and live Bluetooth A2DP beat/vocal analysis. Both previews below are rendered by the same native C player on the same dance bank:

| Xiaoyou · Canonical RIG2 | Ningxiaoyou · Canonical RIG2 |
| :---: | :---: |
| ![Xiaoyou dancing, singing and turning on the live stage](docs/images/stage-tianyi.gif) | ![Ningxiaoyou concert preview rendered on the host](docs/images/stage-ningxiaoyou.gif) |
| 16-view layered PNG RIG2 with twin-tail physics and continuous facial animation | Pre-baked layered PNG RIG2 + shared HND1 hand poses |

Stage character art is for non-commercial technical demonstrations only; the four stage dance banks are retargeted from [exptech/g1-moves](https://huggingface.co/datasets/exptech/g1-moves) ([CC-BY-4.0](https://creativecommons.org/licenses/by/4.0/)), and the idle motion bank is original procedural choreography generated in this repository (Apache-2.0). [Asset notices](THIRD_PARTY_NOTICES.md)

[Ningxiaoyou’s concert example](examples/rig2/README.md#concert) includes the layered model, hand poses and stage, with a fixed full-body shot and a moving camera. Both performers use the unified [canonical RIG2 pipeline](examples/rig2/README.md#双-rig2-舞台) with the Xiaoyou atlas and Ningxiaoyou’s Starlight Garden concert rig.

The stage switches live between dual RIG2 roles. See [Bluetooth stage build notes](projects/tianyi_stage/README.md), [RIG2 examples](examples/rig2/README.md), [shared HND1 hand poses](examples/rig2-hands/README.md), and [RIG2 packaging notes](tools/rig2/registered_art.md).

```sh
python3 -m pip install -r tools/rig2/requirements.txt
cmake -S projects/tianyi_stage/host -B build/stage-check -DCMAKE_BUILD_TYPE=Release
cmake --build build/stage-check --target stage_vmd_test stage_concert -j
ctest --test-dir build/stage-check --output-on-failure
python3 tools/rig2/registered_art.py examples/rig2/xiaoyou/manifest.json build/stage-check/xiaoyou.rig2
python3 tools/rig2/registered_art.py examples/rig2/ningxiaoyou/concert.json build/stage-check/ning.rig2
build/stage-check/stage_vmd_test build/stage-check/xiaoyou.rig2 projects/tianyi_vmd/main build/stage-check/ning.rig2 --expect-mouth --expect-blink
```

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
| [Ten portraits (8 expressions)](projects/quick_face_showcase/README.md) | `idf.py --preview -C projects/quick_face_showcase build` |
| [Full-body characters](projects/roster_showcase/README.md) | `idf.py --preview -C projects/roster_showcase build` |
| [Bluetooth dual-idol stage](projects/tianyi_stage/README.md) | `idf.py --preview -C projects/tianyi_stage build` (see project README for dual-role flags) |
| [XiaoZhi voice assistant](projects/xiaozhi_dafeiyu/README.md) | `./projects/xiaozhi_dafeiyu/build.sh` |

## Agent skills

Try this in a client that discovers repository skills.

> Use $kinetic2d-quick-face to make an EMS1 portrait from this image. Show the idle, blink, quiet and open-mouth frames. Check the bangs and mouth line before any device update.

Start with the [CLI guide](docs/cli.md) and [routing skill](.agents/skills/kinetic2d/SKILL.md) to identify assets and rebuild projects. The [RIG2 stage skill](.agents/skills/kinetic2d-rig2-stage/SKILL.md) covers role switching, hands, texture density comparisons and [device measurements](docs/stage-hardware-review.md).

[Quick Face skill](.agents/skills/kinetic2d-quick-face/SKILL.md) covers calibration, review and registration. [Motion Rig skill](.agents/skills/kinetic2d-motion-rig/SKILL.md) covers layered SVG scenes and multi-view tests.

## Runtime and licensing

```mermaid
flowchart LR
    A["Front Portrait"] --> Q["Quick Face Studio"]
    B["Layered SVG + Scene/Motion JSON"] --> C["Scene Compiler"]
    Q --> C
    C --> E["EMS1"]
    E --> P["em_scene_player"]
    G["Multi-view Layered PNG + manifest.json"] --> RC["RIG2 / HND1 Compiler"]
    RC --> RG["RIG2 + VMD/VRMA Banks"]
    RG --> V["2.5D Stage Player · demo.c"]
    P --> R["emote_motion · C11"]
    V --> R
    R --> H["Host Preview & Tests"]
    R --> D["RGB565 Framebuffer"]
    D --> F["Quick Face Showcase"]
    D --> S["Roster Showcase"]
    D --> T["Bluetooth Dual-Idol Stage"]
    D --> X["XiaoZhi Integration"]
```

Quick Face and Motion Rig compile to EMS1, while the 2.5D stage bakes layered PNG atlases into RIG2. All three render through the same [C11 runtime](components/emote_motion/README.md) into your RGB565 framebuffer. See [integration notes](docs/integration.md) for host tests and input handling.

The engine and tools use Apache-2.0, the retargeted stage dance banks use CC-BY-4.0, and the XiaoZhi integration includes MIT and Apache-2.0 code. Some artwork is restricted to non-commercial demonstrations, and Dafeiyu has attribution and share-alike terms. Check [LICENSE](LICENSE) and [third-party notices](THIRD_PARTY_NOTICES.md) before redistributing assets.
