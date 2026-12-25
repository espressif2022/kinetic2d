<div align="center">

# Kinetic2D

**面向嵌入式屏幕的 C11 角色动画引擎**

从一张头像做出眨眼和口型，或用分层 SVG 编排多视角动作。电脑和 ESP32-S31 播放同一份 EMS1 场景包。

[![Host CI](https://github.com/espressif2022/kinetic2d/actions/workflows/host-ci.yml/badge.svg)](https://github.com/espressif2022/kinetic2d/actions/workflows/host-ci.yml)

<img src="docs/images/kinetic2d.gif" width="660" alt="莓桃、栗禾和星绫的呼吸、眨眼与模拟说话，由主机端 C 播放器渲染">

<sub>莓桃 · 栗禾 · 星绫　｜　EMS1 原生渲染，模拟音量驱动，静音循环</sub>

[制作胸像](#quick-face) · [编排全身动作](#motion-rig) · [用 AI 助手制作](#agent) · [在板上运行](#device)

</div>

## 从手头的素材开始

| 我有 | 可以做什么 | 第一个示例 |
| --- | --- | --- |
| 一张正面 PNG、JPEG 或 WebP | 校准双眼和嘴线，预览呼吸、眨眼、口型与头部跟随 | [栗禾 · 从原图到 EMS1](examples/quick-face-bust/README.md) |
| 分层 SVG、部件支点和动作设计 | 编排动作轨道，切换视角，控制部件遮挡与形变 | [潮汐观察员 · 三视角挥手](examples/host-avatar-scene/README.md) |
| 已编译的 EMS1 或自己的显示驱动 | 加载场景，输入音量和触摸位置，渲染到 RGB565 缓冲区 | [C11 引擎与接口](components/emote_motion/README.md) |

<a id="quick-face"></a>
## Quick Face · 让一张头像开口说话

在仓库根目录执行。主机需要 Python 3.10+、CMake 和 C 编译器。建议在 Python 虚拟环境中安装依赖。

```sh
python3 -m pip install -r tools/quick_face/requirements.txt
cmake -S tools/quick_face -B tools/quick_face/build -DCMAKE_BUILD_TYPE=Release
cmake --build tools/quick_face/build -j
python3 tools/quick_face/serve.py
```

打开 [本地编辑器](http://127.0.0.1:8765/)，拖入 [栗禾原图](examples/quick-face-bust/lihe.png) 或自己的正面图。核对双眼和嘴中心，试听口型，再检查闭眼帧。如果睫毛下还有虹膜，请调整眼框。如果下巴出现第二张嘴，请把嘴中心移回原嘴线。

<img src="docs/images/quick-face-studio.png" width="740" alt="Quick Face Studio 编辑栗禾，显示眼嘴标点、待机、闭眼和张嘴实帧">

图中使用了[栗禾示例的人工校准与闭眼参数](examples/quick-face-bust/README.md)。默认可离线使用 NumPy 和手动三点定位。可选的 MediaPipe 只在主机浏览器中运行。参阅 [Studio 使用、命令行导出与注册](tools/quick_face/README.md)。

### 十人胸像轮播

[Quick Face Showcase](projects/quick_face_showcase/README.md) 收录了 10 个校准后的角色。板上可切换角色、锁定当前人物或自动轮播，演示口型用模拟音量驱动。无需语音服务或小智子模块。

![十个胸像的 ESP32-S31 实机截图](projects/quick_face_showcase/preview.png)

<a id="motion-rig"></a>
## Motion Rig · 编排全身动作

<img src="docs/images/roster_showcase_live.png" width="290" align="right" alt="Roster Showcase 圆屏全身角色演示">

用 SVG 标出可动部件，在 `motion.scene/1` 中登记视角、支点和部件映射，再用 `motion.actions/1` 定义通道与关键帧。以 [Tidewatch](examples/host-avatar-scene/tidewatch.scene.json) 为例，正面、左侧和右侧共享一条[挥手动作](examples/host-avatar-scene/wave.motion.json)。

```sh
mkdir -p build
python3 tools/compile_scene.py examples/host-avatar-scene/tidewatch.scene.json \
  --ems1 build/tidewatch.ems1 --all-views
```

[完整示例](examples/host-avatar-scene/README.md) 包括 C 加载器验证。[Roster Showcase](projects/roster_showcase/README.md) 展示多视角转身、走跑、换装、触控和 BMI270 倾斜交互。可用动作取决于角色实际提供的视角和轨道。

<br clear="right">

<a id="agent"></a>
## 用 AI 助手制作

在支持仓库 Skill 的客户端里打开本仓库，附上素材。可以从下面这条请求开始。

> 使用 $kinetic2d-quick-face，把这张头像做成 EMS1。先给我看待机、闭眼、轻声和张嘴实帧，检查原嘴线和刘海。先不写入设备。

- [Quick Face Skill](.agents/skills/kinetic2d-quick-face/SKILL.md) 包含五官校准、视觉复检、模型验收与项目注册步骤。
- [Motion Rig Skill](.agents/skills/kinetic2d-motion-rig/SKILL.md) 用于已有分层 SVG 和场景工程的编译、动作修改与多视角验证。

<a id="device"></a>
## 在 ESP32-S31 Mosaico 上运行

| 独立工程 | 展示内容 | 构建入口 |
| --- | --- | --- |
| [Quick Face Showcase](projects/quick_face_showcase/README.md) | 胸像轮播、模拟口型 | `idf.py --preview -C projects/quick_face_showcase build` |
| [Roster Showcase](projects/roster_showcase/README.md) | 全身动作、多视角与交互 | `idf.py --preview -C projects/roster_showcase build` |
| [小智数字人](projects/xiaozhi_dafeiyu/README.md) | 将语音、触摸和表情接入应用 | `./projects/xiaozhi_dafeiyu/build.sh` |

先加载 ESP-IDF 6.2 环境，设置 `MOSAICO_VIBE_ROOT` 指向带板级依赖的 `esp-mosaico-vibe` 工作区。实测 ESP-IDF 提交为 `7b9cc1ac79f865983f59bb8ff3ff43eb74ff1dbe`。只有小智工程需要初始化上游子模块。切换应用前阅读对应项目的分区与更新说明。

## 运行时与移植

```mermaid
flowchart LR
    A["正面图片"] --> Q["Quick Face Studio"]
    B["分层 SVG + 场景与动作 JSON"] --> C["Scene Compiler"]
    Q --> C
    C --> E["EMS1"]
    E --> R["emote_motion · C11"]
    R --> H["主机预览与测试"]
    R --> D["RGB565 显示缓冲区"]
    D --> F["Quick Face Showcase"]
    D --> S["Roster Showcase"]
    D --> X["小智集成"]
```

核心支持矢量光栅化、纹理网格、局部裁剪、弹簧与动作混合。显示驱动和 UI 由应用提供。参阅[主机测试、视差接入和实测记录](docs/integration.md)。

## 代码与角色资产

引擎和工具采用 Apache-2.0，小智集成包含 MIT 和 Apache-2.0 代码。部分角色及封面仅允许非商业演示，大肥鱼素材另有署名与相同方式共享要求。分发前请核对 [LICENSE](LICENSE) 和[逐项来源与限制](THIRD_PARTY_NOTICES.md)。
