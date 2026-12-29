# Kinetic2D

**面向嵌入式屏幕的 C11 角色动画引擎。** 在电脑上调好角色的表情、动作和交互，再用同一套渲染代码在 ESP32 上输出 RGB565 画面。

[English](README.en.md) · [渲染第一帧](#first-frame) · [硬件接入](#device) · [统一 CLI](docs/cli.md) · [素材许可](#licenses)　[![Host CI](https://github.com/espressif2022/kinetic2d/actions/workflows/host-ci.yml/badge.svg)](https://github.com/espressif2022/kinetic2d/actions/workflows/host-ci.yml)

<img src="docs/images/kinetic2d.gif" width="752" alt="栗禾随音量开口，Mochi 挥手转身，星绫看向移动的蓝点">

主机 C 播放器实帧。栗禾的口型由模拟音量驱动，星绫的视线跟随蓝色指针。

## 从手头的素材开始

| 我有 | 我想做 | 从这里开始 |
| --- | --- | --- |
| 一张正面头像或胸像 | 让角色眨眼、说话、跟随指针 | [Quick Face · 栗禾](#quick-face) |
| 分层 SVG、多视角画稿 | 编排全身动作，控制转身、步态与遮挡 | [Motion Rig · 三视角挥手](#motion-rig) |
| 多视角 PNG 图集和模型清单，或现成的 RIG2 | 让角色在舞台上跟随蓝牙音乐跳舞 | [Live Stage · 双角色舞台](#stage) |

<a id="first-frame"></a>

## 在电脑上渲染第一帧

准备 CMake 和 C11 编译器，在仓库根目录运行：

```sh
cmake -S examples/esp32-minimal/host -B build/mini
cmake --build build/mini -j
ctest --test-dir build/mini --output-on-failure
```

<img src="docs/images/minimal.png" width="144" alt="最小示例的预期渲染画面">

测试用随仓库提供的栗禾模型渲染静音和张嘴两帧，检查像素变化，并把张嘴帧写到 `build/mini/portrait.ppm`。开发板使用[同一份播放代码](examples/esp32-minimal/main/portrait.c)。

<a id="quick-face"></a>

## Quick Face · 让一张头像开口说话

把正面 PNG、JPEG 或 WebP 拖进本地 Studio，校准双眼和嘴中心，在待机、闭眼和张嘴之间切换，确认效果后导出 EMS1。支持手动校准，也可以启用浏览器端 MediaPipe 辅助定位。

<img src="docs/images/quick-face-studio.png" width="620" alt="Quick Face Studio 中的栗禾原图、眼嘴校准点与表情实帧">

[启动 Studio](tools/quick_face/README.md) · [用栗禾原图练习](examples/quick-face-bust/README.md) · [十人胸像实机轮播](projects/quick_face_showcase/README.md)

<a id="motion-rig"></a>

## Motion Rig · 编排全身动作

潮汐观察员的三个视角共用一条 1.6 秒的挥手轨道。把袖子旋转绑定的 `scale` 从 `0.38` 调到 `0.20`，挥手幅度会变小，每个视角仍按自己的部件顺序绘制衣袖。走跑角色还可以按移动距离推进步态，并按朝向切换画稿。

<img src="docs/images/tidewatch.gif" width="590" alt="潮汐观察员从左侧、正面和右侧同步挥手">

[修改挥手并检查三视角](examples/host-avatar-scene/README.md#preview) · [查看换装、走跑与触摸示例](projects/roster_showcase/README.md)

<a id="stage"></a>

## Live Stage · 随蓝牙节拍选舞

ESP32-S31 接收蓝牙 A2DP 音频，按节拍和强度从六段舞中挑选动作，并根据人声驱动口型。小悠和柠小柚共用舞库，可在板上实时换人。制作自有舞台角色需要多视角分层图集与模型清单，已有 RIG2 包也能直接参与构建。

<img src="docs/images/live-stage-roles.webp" width="722" alt="ESP32-S31 舞台切换前后，小悠和柠小柚的板端截图">

实机切换前后各截一帧，左为小悠，右为柠小柚。默认构建打包小悠，双角色构建另选柠小柚与手型图集。

[构建双角色舞台与选舞规则](projects/live_stage/README.md) · [制作 RIG2 模型](examples/rig2/README.md) · [查看舞台角色来源](THIRD_PARTY_NOTICES.md)

<a id="device"></a>

## 接入硬件

[最小 ESP-IDF 示例](examples/esp32-minimal/README.md)适合接自己的 LCD。默认通过串口输出像素采样值，接屏时实现 `present_rgb565`。引擎可以直接写帧缓冲，UI 和显示驱动由应用提供。

| 已测项目 | 结果与条件 |
| --- | --- |
| 单帧缓冲 | 480 × 480 RGB565 占 450 KiB，纹理、播放器与 UI 另计 |
| 最小固件 | ESP32-S3 为 446.1 KiB，S31 为 460 KiB，均含 143.6 KiB 栗禾模型，编译测量时未接 LCD |
| 十人胸像轮播 | S31 上关闭双线性过滤，轮播一轮的渲染循环均值为 18.12 FPS |

Mosaico 应用另有[小智语音角色集成](projects/xiaozhi_dafeiyu/README.md)。显示移植与性能测量条件见[集成说明](docs/integration.md)。

<a id="agent"></a>

## 开发工具与许可

通过[统一 CLI](docs/cli.md)检查素材、编译模型、预览或回导工程。在支持仓库 skill 的客户端，从[制作入口](.agents/skills/kinetic2d/SKILL.md)选择 [Quick Face](.agents/skills/kinetic2d-quick-face/SKILL.md)、[Motion Rig](.agents/skills/kinetic2d-motion-rig/SKILL.md) 或 [Live Stage](.agents/skills/kinetic2d-rig2-stage/SKILL.md)。

<a id="licenses"></a>

引擎和工具采用 Apache-2.0，小智集成包含 MIT 和 Apache-2.0 代码。舞段由 G1 Moves 动捕重定向，采用 CC BY 4.0。角色美术另行授权，舞台两位角色仅作非商业技术演示。分发源码、模型或固件前，请核对[许可范围](LICENSE)和[逐项素材声明](THIRD_PARTY_NOTICES.md)。
