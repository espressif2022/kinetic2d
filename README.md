<div align="center">

# Kinetic2D

**面向嵌入式屏幕的 C11 角色动画引擎**

从一张头像做出眨眼、口型与 8 种表情，用分层 SVG 编排多视角全身动作，或把多视角分层图集编译为 RIG2 接入 2.5D 骨骼舞蹈舞台。电脑和 ESP32 共用同一套 C11 渲染引擎。

[![Host CI](https://github.com/espressif2022/kinetic2d/actions/workflows/host-ci.yml/badge.svg)](https://github.com/espressif2022/kinetic2d/actions/workflows/host-ci.yml)

<img src="docs/images/kinetic2d.gif" width="752" alt="栗禾随音量张嘴，Mochi 挥手和转身，星绫跟随蓝色指针">

<sub>栗禾 · 音量口型　｜　Mochi · 挥手与转身　｜　星绫 · 指针跟随</sub>

[English](README.en.md) · [渲染第一帧](#first-frame) · [制作胸像](#quick-face) · [编排全身动作](#motion-rig) · [2.5D 舞台](#stage) · [用 AI 助手制作](#agent) · [在板上运行](#device)

</div>

上图由原生 C 播放器渲染，采用模拟音量和指针输入，蓝点标出指针位置。引擎直接写入 RGB565 帧缓冲，不依赖 LVGL、SDL 或特定 LCD 驱动。

## 从手头的素材开始

| 我有 | 可以做什么 | 第一个示例 |
| --- | --- | --- |
| CMake 和 C11 编译器 | 在电脑上播放已打包的角色，无需 Python 或开发板 | [渲染第一帧](#first-frame) |
| 一张正面 PNG、JPEG 或 WebP | 校准双眼和嘴线，预览呼吸、眨眼、口型与头部跟随 | [栗禾 · 从原图到 EMS1](examples/quick-face-bust/README.md) |
| 分层 SVG、部件支点和动作设计 | 编排动作轨道，切换视角，控制部件遮挡与形变 | [潮汐观察员 · 三视角挥手](examples/host-avatar-scene/README.md) |
| 多视角分层 PNG 图集与 `manifest.json` | 编译规范化 RIG2 角色，接入 2.5D 骨骼舞蹈与蓝牙舞台 | [柠小柚 · RIG2 与双歌姬舞台](examples/rig2/README.md) |
| 已编译的 EMS1 或自己的显示驱动 | 加载场景，输入音量和触摸位置，渲染到 RGB565 缓冲区 | [最小 ESP-IDF 示例](examples/esp32-minimal/README.md) |

<a id="first-frame"></a>
## 先在电脑上渲染一帧

在仓库根目录执行以下命令。主机测试与开发板共用[同一份 C 播放代码](examples/esp32-minimal/main/portrait.c)。

```sh
cmake -S examples/esp32-minimal/host -B build/mini
cmake --build build/mini -j
ctest --test-dir build/mini --output-on-failure
```

测试会在同一时刻分别渲染静音和张嘴两帧，检查像素变化，并将张嘴帧写到 `build/mini/portrait.ppm`。[查看预期效果](docs/images/minimal.png)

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

[Quick Face Showcase](projects/quick_face_showcase/README.md) 收录了 10 个校准后的角色，支持待机、说话、开心、星星眼、害羞、惊讶、生气与委屈 8 种表情动作。板上可切换角色、锁定当前人物或自动轮播，演示口型用模拟音量驱动。无需语音服务或小智子模块。

![十个胸像的 ESP32-S31 实机截图](projects/quick_face_showcase/preview.png)

<a id="motion-rig"></a>
## Motion Rig · 编排全身动作

想让角色走到屏幕另一侧、转身再跑回来？先为它准备正面、侧面和背面等视角，再让播放器根据方向选图、按移动距离推进步态。下面三个例子取自 [Roster Showcase](projects/roster_showcase/README.md)，由主机端 C 播放器渲染。

| Mochi · 转身与走跑 | 莉莉 · 挥手与欢笑 | 大肥鱼 · 触摸跟随 |
| :---: | :---: | :---: |
| ![Mochi 向右走，转身后向左跑](docs/images/motion-mochi_inspector.gif) | ![莉莉戴草帽眨眼挥手，换上奶白冬装后举起双手眯眼笑](docs/images/motion-lili.gif) | ![大肥鱼跟随蓝点转头、侧倾和抬手](docs/images/motion-dafeiyu.gif) |
| 22 个视角，按步幅移动 | 草帽野餐裙与奶白绒领冬装 | 蓝点代表模拟触摸位置 |

大肥鱼原画角色「溟月」由上善无形创作，绑定参考 ZipZipPipe，动图按 [CC BY-NC-SA 4.0](https://creativecommons.org/licenses/by-nc-sa/4.0/) 分享。莉莉仅供非商业技术演示。[素材说明](THIRD_PARTY_NOTICES.md)

### 先选制作方式

| 需求 | Quick Face | Motion Rig | 2.5D 舞台 · RIG2 |
| --- | --- | --- | --- |
| 起始素材 | 一张正面头像或胸像 | 分层 SVG、节点支点和动作轨道 | 多视角分层 PNG 图集与 `manifest.json` |
| 输出格式与播放器 | EMS1 → `em_scene_player` | EMS1 → `em_scene_player` | RIG2（并兼容既有 16 视角 EMS1）→ `tianyi_vmd/demo.c` |
| 表情与交互 | 校准眼嘴，驱动眨眼、口型、8 种表情与头肩跟随 | 将表情、肢体和实时输入绑定到独立通道 | 实时蓝牙节拍/人声共振峰驱动全身舞蹈、口型与手势 |
| 转身与动作 | 以正面表情为主 | 手工提供视角与步态，支持多套造型 | 共用离线 VMD/VRMA 舞蹈与待机动作包，支持 360° 视角切换 |

三条路线底层都运行在同一个 `emote_motion` C11 引擎上。Quick Face 与 Motion Rig 输出 EMS1；2.5D 舞台离线烘焙为 RIG2。单张 PNG 不会自动生成背面、被遮挡的肢体或整套步态。

**运行时如何组合动作？** 节点层级让道具跟随手臂，纹理网格让衣物局部形变。分层动作可以把身体动作和音量驱动的口型分开控制。板端还可以把触摸或 BMI270 倾斜量映射到视线、头部和肩膀。换装由[角色目录](projects/roster_showcase/assets/catalog.json)选择模型与造型。

### 调一次挥手幅度，看三个视角

[潮汐观察员](examples/host-avatar-scene/tidewatch.scene.json) 的左侧、正面和右侧共用一条 [1.6 秒的挥手动作](examples/host-avatar-scene/wave.motion.json)。注意左侧视图的绘制顺序，外套会挡住袖子和棱镜。

![Tidewatch 的 270°、0°、90° 三个视角同步挥手](docs/images/tidewatch.gif)

1. **画部件**　在 [SVG](examples/host-avatar-scene/tidewatch-front.svg) 中用 `sleeve`、`helmet` 等 ID 标记可动部件。
2. **设支点**　在 `.scene.json` 中把袖子节点 `carrier` 挂到胸部，分别设置各视角的支点和绘制顺序。棱镜作为子节点跟随手臂，`curve_spring` 控制局部形变。
3. **编动作**　在 `.motion.json` 中为 `arm_wave` 通道写入关键帧。试着把场景中 `carrier` 的旋转绑定 `scale` 从 `0.38` 改为 `0.20`，正面和右侧能看到挥手幅度变小，节奏保持不变。

在仓库根目录编译并用 C 加载器检查三个视角：

```sh
cmake -S components/emote_motion -B build/host
cmake --build build/host -j
python3 tools/compile_scene.py examples/host-avatar-scene/tidewatch.scene.json \
  --ems1 build/tidewatch.ems1 --all-views
build/host/emote_scene_loader_tests build/tidewatch.ems1
```

[查看实帧和修改前后对比](examples/host-avatar-scene/README.md#preview) · [步幅与转向接口](components/emote_motion/include/emote_motion/widget/em_scene_locomotion.h) · [触摸与 BMI270 跟随实现](projects/roster_showcase/main/parallax_follow.h) · [全身角色实机截图](docs/images/roster_showcase_live.png)

<a id="stage"></a>
### 2.5D 骨骼舞台与 RIG2（蓝牙双歌姬）

除走 `em_scene_player` 的 Quick Face 和 Motion Rig 外，仓库还收录了基于 `emote_motion` 的 **2.5D 骨骼舞台链路**（`projects/tianyi_stage` + `projects/tianyi_vmd` + `tools/rig2`），用离线 VMD/VRMA 动作包与蓝牙 A2DP 实时节拍/人声分析驱动全身舞蹈与口型。下面两张预览由同一份主机端 C 播放器渲染、共用同一段舞蹈动作：

| 小悠 · 规范化 RIG2 | 柠小柚 · 规范化 RIG2 |
| :---: | :---: |
| ![小悠在星夜舞台随节拍起舞、闭眼唱歌并转身](docs/images/stage-tianyi.gif) | ![柠小柚演唱会模型的主机渲染](docs/images/stage-ningxiaoyou.gif) |
| 16 视角分层图集 RIG2、双马尾物理与连续口型表情 | 分层图集离线烘焙 RIG2 + 共享五姿态手型 HND1 |

上述双歌姬舞台角色美术仅作非商业技术演示；四套舞台舞段由 [exptech/g1-moves](https://huggingface.co/datasets/exptech/g1-moves)（[CC-BY-4.0](https://creativecommons.org/licenses/by/4.0/)）动捕数据重定向生成，待机包为本仓库程序化原创生成（Apache-2.0）。[素材说明](THIRD_PARTY_NOTICES.md)

[柠小柚「星光花园」](examples/rig2/README.md#concert)提供可编辑的人物、手型、舞台和两种镜头的主机预览；[小悠与柠小柚「星光花园」](examples/rig2/README.md#双-rig2-舞台)提供双 RIG2 角色切换与可重编图集。

舞台统一采用规范化 **RIG2** 角色包并支持实时切换双角色，详见 [蓝牙双歌姬舞台构建说明](projects/tianyi_stage/README.md)、[RIG2 示例](examples/rig2/README.md)、[共享手型 HND1](examples/rig2-hands/README.md) 与 [RIG2 打包说明](tools/rig2/registered_art.md)。

```sh
python3 -m pip install -r tools/rig2/requirements.txt
cmake -S projects/tianyi_stage/host -B build/stage-check -DCMAKE_BUILD_TYPE=Release
cmake --build build/stage-check --target stage_vmd_test stage_concert -j
ctest --test-dir build/stage-check --output-on-failure
python3 tools/rig2/registered_art.py examples/rig2/xiaoyou/manifest.json build/stage-check/xiaoyou.rig2
python3 tools/rig2/registered_art.py examples/rig2/ningxiaoyou/concert.json build/stage-check/ning.rig2
build/stage-check/stage_vmd_test build/stage-check/xiaoyou.rig2 projects/tianyi_vmd/main build/stage-check/ning.rig2 --expect-mouth --expect-blink
```

<a id="agent"></a>
## 用 AI 助手制作

在支持仓库 Skill 的客户端里打开本仓库，附上素材。可以从下面这条请求开始。

> 使用 $kinetic2d-quick-face，把这张头像做成 EMS1。先给我看待机、闭眼、轻声和张嘴实帧，检查原嘴线和刘海。先不写入设备。

- [统一命令行](docs/cli.md) 和 [入口 Skill](.agents/skills/kinetic2d/SKILL.md) 用于识别素材、回导工程、预览和发布预检。
- [RIG2 舞台 Skill](.agents/skills/kinetic2d-rig2-stage/SKILL.md) 用于双角色、手型、同镜头密度对照和[板端验收](docs/stage-hardware-review.md)。
- [Quick Face Skill](.agents/skills/kinetic2d-quick-face/SKILL.md) 包含五官校准、视觉复检、模型验收与项目注册步骤。
- [Motion Rig Skill](.agents/skills/kinetic2d-motion-rig/SKILL.md) 用于已有分层 SVG 和场景工程的编译、动作修改与多视角验证。

<a id="device"></a>
## 在 ESP32 上运行

### 接自己的 LCD

[最小示例](examples/esp32-minimal/README.md) 把栗禾直接嵌入固件，不依赖 Mosaico、LVGL 或小智。加载 ESP-IDF 6.2 后，可以用带八线 PSRAM 的 ESP32-S3 编译。

```sh
idf.py -C examples/esp32-minimal set-target esp32s3
idf.py -C examples/esp32-minimal build
```

默认通过串口输出像素采样值。接入 LCD 时，替换 [present_rgb565](examples/esp32-minimal/main/main.c) 即可。这个例子使用 IDF 默认分区，Mosaico 设备请使用下方专用工程。

| 测量项 | 数值 | 条件 |
| --- | ---: | --- |
| 单帧缓冲 | 450 KiB | 480 × 480 RGB565，另需纹理解码、播放器和 UI 内存 |
| 栗禾模型 | 143.6 KiB | [内置 EMS1](projects/quick_face_showcase/assets/bust02.ems1) |
| 最小应用固件 | S3 446.1 KiB / S31 460 KiB | ESP-IDF 6.2 交叉编译，含栗禾模型，未接 LCD |
| Quick Face Showcase | 18.12 FPS | S31 十角色轮播一轮的渲染循环采样均值，关闭双线性过滤，不代表面板刷新率 |

### ESP32-S31 Mosaico 应用

| 独立工程 | 展示内容 | 构建入口 |
| --- | --- | --- |
| [Quick Face Showcase](projects/quick_face_showcase/README.md) | 十人胸像轮播、8 种表情与模拟口型 | `idf.py --preview -C projects/quick_face_showcase build` |
| [Roster Showcase](projects/roster_showcase/README.md) | 全身动作、多视角与交互 | `idf.py --preview -C projects/roster_showcase build` |
| [蓝牙双歌姬舞台](projects/tianyi_stage/README.md) | 蓝牙 A2DP 节拍舞蹈、EMS1 与 RIG2 双角色切换 | `idf.py --preview -C projects/tianyi_stage build`（双角色参数见工程 README） |
| [小智数字人](projects/xiaozhi_dafeiyu/README.md) | 将语音、触摸和表情接入应用 | `./projects/xiaozhi_dafeiyu/build.sh` |

先加载 ESP-IDF 6.2 环境，设置 `MOSAICO_VIBE_ROOT` 指向带板级依赖的 `esp-mosaico-vibe` 工作区。实测 ESP-IDF 提交为 `7b9cc1ac79f865983f59bb8ff3ff43eb74ff1dbe`。只有小智工程需要初始化上游子模块。切换应用前阅读对应项目的分区与更新说明。

## 运行时与移植

```mermaid
flowchart LR
    A["正面图片"] --> Q["Quick Face Studio"]
    B["分层 SVG + 场景与动作 JSON"] --> C["Scene Compiler"]
    Q --> C
    C --> E["EMS1"]
    E --> P["em_scene_player"]
    G["多视角分层 PNG + manifest.json"] --> RC["RIG2 / HND1 Compiler"]
    RC --> RG["RIG2 + VMD/VRMA 动作包"]
    RG --> V["2.5D 舞台播放器 · demo.c"]
    P --> R["emote_motion · C11"]
    V --> R
    R --> H["主机预览与测试"]
    R --> D["RGB565 显示缓冲区"]
    D --> F["Quick Face Showcase"]
    D --> S["Roster Showcase"]
    D --> T["蓝牙双歌姬舞台"]
    D --> X["小智集成"]
```

[C11 引擎](components/emote_motion/README.md)支持矢量光栅化、纹理网格、局部裁剪、弹簧与动作混合。显示驱动和 UI 由应用提供。参阅[主机测试、视差接入和实测记录](docs/integration.md)。

## 代码与角色资产

引擎和工具采用 Apache-2.0，舞台舞段动作包采用 CC-BY-4.0，小智集成包含 MIT 和 Apache-2.0 代码。部分角色及封面仅允许非商业演示，大肥鱼素材另有署名与相同方式共享要求。分发前请核对 [LICENSE](LICENSE) 和[逐项来源与限制](THIRD_PARTY_NOTICES.md)。
