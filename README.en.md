# Kinetic2D

**A C11 character animation engine for embedded displays.** Tune expressions, movement and interaction on a computer, then run the same rendering code on ESP32 to produce RGB565 frames.

[简体中文](README.md) · [Render one frame](#first-frame) · [Hardware](#device) · [CLI](docs/cli.md) · [Asset licenses](#licenses)　[![Host CI](https://github.com/espressif2022/kinetic2d/actions/workflows/host-ci.yml/badge.svg)](https://github.com/espressif2022/kinetic2d/actions/workflows/host-ci.yml)

<img src="docs/images/kinetic2d.gif" width="752" alt="Lihe opens her mouth, Mochi waves and turns, and Xingling looks toward a moving blue dot">

Frames from the native C player. A simulated audio level drives Lihe’s mouth, and Xingling follows the blue pointer.

## Choose a starting point

| What you have | What you want to do | Start here |
| --- | --- | --- |
| One front-facing portrait | Make a character blink, speak and follow a pointer | [Quick Face with Lihe](#quick-face) |
| Layered SVGs and artwork for several views | Animate the whole body, turn, walk and control occlusion | [Motion Rig with a three-view wave](#motion-rig) |
| Multi-view PNG atlases and a model manifest, or a compiled RIG2 | Make a character dance to Bluetooth audio | [Live Stage with two performers](#stage) |

<a id="first-frame"></a>

## Render one frame on your computer

With CMake and a C11 compiler installed, run these commands from the repository root:

```sh
cmake -S examples/esp32-minimal/host -B build/mini
cmake --build build/mini -j
ctest --test-dir build/mini --output-on-failure
```

<img src="docs/images/minimal.png" width="144" alt="Expected output of the minimal portrait example">

The test renders the bundled Lihe portrait at two speech levels, checks that the pixels change and writes the open-mouth frame to `build/mini/portrait.ppm`. The device uses the [same playback code](examples/esp32-minimal/main/portrait.c).

<a id="quick-face"></a>

## Quick Face · Animate a portrait

Drop a front-facing PNG, JPEG or WebP into the local Studio. Align the eyes and mouth, switch between idle, closed-eye and open-mouth frames, then export the EMS1 model. Place the landmarks manually or enable the optional browser-side MediaPipe detector.

<img src="docs/images/quick-face-studio.png" width="620" alt="Lihe’s portrait, facial landmarks and rendered expressions in Quick Face Studio">

[Launch Studio](tools/quick_face/README.md) · [Try the Lihe portrait](examples/quick-face-bust/README.md) · [Ten-portrait device showcase](projects/quick_face_showcase/README.md)

<a id="motion-rig"></a>

## Motion Rig · Animate the whole body

Three views of Tidewatch share a 1.6-second wave. Change the sleeve rotation binding’s `scale` from `0.38` to `0.20` to reduce the wave amplitude. Each view retains its own draw order where the sleeve crosses the coat. Walking characters can advance their gait with distance traveled and select artwork by heading.

<img src="docs/images/tidewatch.gif" width="590" alt="Left, front and right views of Tidewatch waving in sync">

[Edit the wave and compare all three views](examples/host-avatar-scene/README.md#preview) · [Explore outfits, locomotion and touch](projects/roster_showcase/README.md)

<a id="stage"></a>

## Live Stage · Dance to Bluetooth audio

An ESP32-S31 receives Bluetooth A2DP audio, selects phrases from six dance banks using beat and intensity, and animates the mouth in response to vocals. Xiaoyou and Ningxiaoyou share the motion library and can switch places during playback. To add a performer, supply multi-view layered atlases with a manifest or use a compiled RIG2 model.

<img src="docs/images/live-stage-roles.webp" width="722" alt="Device captures before and after switching from Xiaoyou to Ningxiaoyou on ESP32-S31">

Two device captures from a role switch. Xiaoyou is on the left and Ningxiaoyou on the right. The default build includes Xiaoyou. The dual-role configuration adds Ningxiaoyou and a hand atlas.

[Build the stage and explore phrase selection](projects/live_stage/README.md) · [Author a RIG2 model](examples/rig2/README.md) · [Stage artwork credits](THIRD_PARTY_NOTICES.md)

<a id="device"></a>
<a id="esp32"></a>

## Connect a display

Start with the [minimal ESP-IDF example](examples/esp32-minimal/README.md). It prints pixel samples over serial by default. Implement `present_rgb565` to send the frame to your LCD. The engine writes to a framebuffer, and the application supplies the UI and display driver.

| Measurement | Result and conditions |
| --- | --- |
| Single frame | 450 KiB at 480 × 480 RGB565. Textures, player state and UI use additional memory. |
| Minimal firmware | 446.1 KiB on ESP32-S3 and 460 KiB on S31, including the 143.6 KiB Lihe model. Build sizes measured without an LCD attached. |
| Ten-portrait showcase | 18.12 FPS mean render-loop rate across a full rotation on S31 with bilinear filtering disabled. |

Mosaico also supports the [XiaoZhi voice assistant integration](projects/xiaozhi_dafeiyu/README.md). See the [integration notes](docs/integration.md) for display ports and measurement conditions.

<a id="agent"></a>
<a id="agent-skills"></a>

## Developer tools and licenses

Use the [CLI](docs/cli.md) to inspect assets, build models, preview frames and import editable projects. For clients that support repository skills, the [authoring guide](.agents/skills/kinetic2d/SKILL.md) links to [Quick Face](.agents/skills/kinetic2d-quick-face/SKILL.md), [Motion Rig](.agents/skills/kinetic2d-motion-rig/SKILL.md) and [Live Stage](.agents/skills/kinetic2d-rig2-stage/SKILL.md).

<a id="licenses"></a>

The engine and tools use Apache-2.0. The XiaoZhi integration includes MIT and Apache-2.0 code. Dance banks are retargeted from G1 Moves under CC BY 4.0. Character artwork has separate terms. The two stage performers are included for non-commercial technical demonstrations. Check the [license scope](LICENSE) and [per-asset notices](THIRD_PARTY_NOTICES.md) before distributing source, models or firmware.
