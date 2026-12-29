# Third-Party Notices & Asset Attribution

本仓库的代码与角色美术资产适用**不同协议**，二次分发或衍生开发前请务必逐项核对：

## 代码依赖与来源

- **`components/emote_motion/`**（Apache-2.0）：基于 `esp_emote_gfx`（commit `349c189a0335936def4759ff640843139c53530`）并内化了 Q8、UV、覆盖率、clip 修复与 Vector Puppet 的 nonzero 路径实现。详见 `components/emote_motion/NOTICE` 与 `components/emote_motion/upstream.json`（源码已内化，构建不依赖访问原仓库）。
- **`projects/xiaozhi_dafeiyu/`**（MIT）：基于 [`78/xiaozhi-esp32`](https://github.com/78/xiaozhi-esp32)，通过 `third_party/xiaozhi-esp32` 子模块引入，保留原 `LICENSE`。
- **`projects/xiaozhi_dafeiyu/overlay/components/esp_display_present/`**（Apache-2.0）：来自 `espressif/esp-iot-solution`。
- **`tools/quick_face/mediapipe/`**（Apache-2.0）：可选通过 `tools/quick_face/fetch_mediapipe.py` 按需下载的 Google MediaPipe Face Landmarker（`@mediapipe/tasks-vision@0.10.21` WASM 运行时与 `face_landmarker.task` float16 模型，Copyright The MediaPipe Authors），详见 `tools/quick_face/mediapipe/LICENSE` 与 `README.md`。
- **`projects/tianyi_vmd/main/idle_vrma.bin`**（Apache-2.0）：由本仓库 `tools/rig2/generate_stage_motion.py` 纯程序化生成的六段待机动作（`breathing`、`relax`、`look_around`、`thinking`、`wave`、`shy`）。
- **`projects/tianyi_vmd/main/dance.bin`、`extra.bin`、`fingers.bin`、`phrase_table.inc` 及 `stage_corrections.inc` 中的 `pose_bridge`**（[CC-BY-4.0](https://creativecommons.org/licenses/by/4.0/)，允许商业使用与再分发）：
  - 上游数据来源：[**G1 Moves (`exptech/g1-moves`)**](https://huggingface.co/datasets/exptech/g1-moves)，Copyright Experiential Technologies / Mitch Chaiet，舞蹈表演者 **Jasmine Coro**（MOVIN TRACIN 60 FPS 无标记动捕，锁定 HuggingFace revision `9ed267dcd6d1938e31eb4068dfead483b76f817c`）。
  - 衍生修改说明：通过本仓库 `tools/rig2/retarget_stage_motion.py` 将以下 6 段原始 51 骨 BVH 重采样至 30 Hz、执行零相位 Savitzky-Golay 平滑并重定向到 19 骨舞台协议及 10 路手指弯曲轨（可运行 `python3 tools/rig2/retarget_stage_motion.py --source-dir <dir> --download` 校验 SHA-256 并逐字节复现）：
    - Bank 0 (`groove`)：`dance/J_Dance12_LushLife/capture/J_Dance12_LushLife.bvh`（SHA-256 `91204ffe59ebf824c73e925b15ff0c32f8bf40b880d41f4b08f6e2816c748cb3`）
    - Bank 1 (`sway`)：`dance/J_Dance23_MidnightSun/capture/J_Dance23_MidnightSun.bvh`（SHA-256 `b3683fbe1b12c5b146160dfe06b4d376bcc6bebebe8c322ba110d108be5263ef`）
    - Bank 2 (`spark`)：`dance/J_Dance5_Hype/capture/J_Dance5_Hype.bvh`（SHA-256 `ec51fc60154e8c011e1da3b3f1327c07419552fd47be5f5419330d0d2fecf76c`）
    - Bank 3 (`starlight`)：`dance/J_Dance19_LetsGO/capture/J_Dance19_LetsGO.bvh`（SHA-256 `0d5293d9ed2cc567408392321bc26837a3730c2edc78a18fd8d7c03d7ffeb8cc`）
    - Bank 4 (`salsa`)：`dance/J_Dance2_Salsa/capture/J_Dance2_Salsa.bvh`（SHA-256 `a73461e17dc470956f150e4921028cd0158590b2d20ff4a1efc83f02b29f684e`）
    - Bank 5 (`shuffle`)：`dance/J_Dance17_Shuffle/capture/J_Dance17_Shuffle.bvh`（SHA-256 `f644570f5ac8a576a75c2c99793c51f1ba099dd82d914e9a7cd881122ae3eb17`）

## 角色美术与 `.ems1` 演示资产（严禁用于商业用途）

以下第三方角色包及配套封面图**不适用**代码部分的 Apache-2.0 / MIT 协议：

- **大肥鱼 / 溟月（`dafeiyu_native.ems1`）**
  - 原创角色「溟月」版权归 B 站 UP 主 **「上善无形」** 所有。
  - 矢量部件与社区二创绑定参考 **ZipZipPipe** 公开作品。
  - 协议：**CC BY-NC-SA 4.0（署名-非商业性使用-相同方式共享 4.0 国际）**。
  - `docs/images/motion-dafeiyu.gif` 由仓库中的大肥鱼模型和模拟触摸输入渲染，沿用 [CC BY-NC-SA 4.0](https://creativecommons.org/licenses/by-nc-sa/4.0/)。

## 2.5D 骨骼舞台演示资产（严禁用于商业用途）

以下蓝牙双歌姬舞台演示角色素材与预览动图**不适用**代码部分的 Apache-2.0 协议，仅随工程用于非商业性技术演示，严禁商业使用或再分发：

- **小悠 / 标准 RIG2 舞台演示角色（`examples/rig2/xiaoyou/`、`examples/rig2/standard-pair.png`、`projects/live_stage/wardrobe/live_stage.bg`、`docs/images/stage-tianyi.gif`）**
  - 舞台演示角色与背景素材，仅作非商业性技术演示。双角色舞姿渲染图 `docs/images/live-stage-roles.webp` 同时展示小悠和柠小柚，沿用舞台角色美术的使用限制。
- **柠小柚 / RIG2 演示角色与共享手型（`examples/rig2/ningxiaoyou/`、`examples/rig2-hands/hands.png`、`docs/images/stage-ningxiaoyou.gif`、`docs/images/ningxiaoyou-concert.png`）**
  - 角色外观参考自小红书账号「浅林柠小柚」（小红书号 1445223145，主页署名「By-青柠舍」）发布的柠小柚演唱会系列插画。该账号主页注明「免费下载（商用需告知）」。
  - 项目目前尚未记录明确涵盖角色模型改编、可编辑图集公开分发、商业固件交付或下游再分发的授权。计划用于这些场景时，应向权利人确认具体范围及署名方式。
  - 按参考图生成并手工分层标注的 RIG2 / HND1 验证素材，含头部、服饰、表情、薄翼、手型与背景图集（`costume.png`、`wing.png`、`palms.png`、`vocal.png`、`reverse.png`、`rest.png`、`delight.png`、`garden.png` 等），仅作非商业性技术演示。
  - 配套动作、表情轨和镜头由 `concert.py` 程序化编排，演示不含音乐。

## 原创示例资产

以下示例资产为本项目原创制作或本地生成：

- **`examples/host-avatar-scene/`**（`tidewatch`、`clayfox`）：仓库原创极简 SVG 示例。
- **`projects/roster_showcase/assets/mochi_inspector_native.ems1`**：仓库原创程序化生成角色示例（对应 `docs/images/motion-mochi_inspector.gif`）。
- **`projects/roster_showcase/assets/lili_native.ems1`、`lingya_native.ems1`、`docs/images/motion-lili.gif`**：本项目本地原创生成的角色与多套换装示例。莉莉模型及其预览动图仅供非商业技术演示。
- **`examples/quick-face-bust/lihe.png`、`projects/quick_face_showcase/assets/bust*.ems1`**：本项目使用图像生成工具制作的原创胸像，经过人工五官校准。首页动图由栗禾、Mochi 和星绫三个场景包在主机上渲染。最小示例复用栗禾模型。
