<div align="center">

# Kinetic2D

**Lightweight C11 2D/2.5D Character Rig & Motion Engine for Embedded Displays**

纯 C11 编写的轻量级二维 / 2.5D 角色骨骼、网格与动作驱动引擎，支持桌面主机独立验证与 **ESP32-S31 Mosaico** 480×480 圆屏实时交互。

<p>
  <a href="https://github.com/espressif2022/kinetic2d/actions/workflows/host-ci.yml"><img alt="Host CI" src="https://github.com/espressif2022/kinetic2d/actions/workflows/host-ci.yml/badge.svg?style=flat-square"></a>
  <img alt="Language" src="https://img.shields.io/badge/C11-emote__motion-2b7a78?style=flat-square">
  <img alt="Target" src="https://img.shields.io/badge/Target-Host%20%7C%20ESP32--S31-1f6feb?style=flat-square">
  <img alt="Code License" src="https://img.shields.io/badge/Code-Apache--2.0%20%2F%20MIT-2ea043?style=flat-square">
  <img alt="Assets License" src="https://img.shields.io/badge/Character%20Assets-Non--Commercial-d97706?style=flat-square">
</p>

<img src="projects/xiaozhi_dafeiyu/assets/ideas-gallery/01-overview.png" alt="Kinetic2D Overview" width="88%">

</div>

---

## 实机效果一览

<table>
  <tr>
    <td align="center" width="33%">
      <img src="docs/images/roster_showcase_live.png" alt="Roster Showcase 实机截图" width="260"><br>
      <sub><b>Roster Showcase（实机 480×480）</b><br>22 视角转身 · 走跑 · 触控/BMI270 2.5D 视差</sub>
    </td>
    <td align="center" width="33%">
      <img src="projects/xiaozhi_dafeiyu/assets/cover_hero.png" alt="小智语音数字人 · 大肥鱼" width="260"><br>
      <sub><b>小智语音数字人 · 大肥鱼</b><br>语音唤醒 · 实时口型 · 分区点击交互</sub>
    </td>
    <td align="center" width="33%">
      <img src="projects/xiaozhi_dafeiyu/assets/cover_emotions.png" alt="表情与动作预览" width="260"><br>
      <sub><b>多层动作与表情混合</b><br>待机 · 挥手 · 害羞 · 思考 · 说话口型叠加</sub>
    </td>
  </tr>
</table>

---

## 核心特性

- **零 UI 框架耦合的 C11 引擎（`components/emote_motion/`）**：矢量覆盖率光栅化 + RGB565/A8 纹理网格 + 局部 A8 裁剪 + 弹簧物理 + 分层动作通道混合，不依赖 LVGL / SDL / 特定 LCD 驱动，可在主机端用 ASan/UBSan 独立编译与测试。
- **统一的 `EMS1` 场景包格式**：单文件封装多视角贴图、骨骼绑定、遮挡顺序、表情与动作轨道，支持嵌入式 Flash XIP mmap 直接加载。
- **内置 2.5D 视差与跟手交互**：原生提供 `em_scene_player_set_tilt()` 与 `look_x / look_y / parallax_x / parallax_y` 通道；`projects/roster_showcase/` 附带完整的 **触控拖拽 + BMI270 IMU 倾斜** 参考实现、360° 随手转身与 75%–300% 双指捏合缩放。
- **开箱可编的最小工具链**：内置纯 Python 标准库 `tools/compile_scene.py` 与零第三方版权的原创 SVG 示例（`tidewatch` / `clayfox`），30 秒即可在电脑上编译并验证自己的 `.ems1`。

---

## 整体架构

```mermaid
flowchart LR
    subgraph Authoring["创作与打包 (Host / Python)"]
        SVG["SVG 分层图 +<br/>motion.scene/1 +<br/>motion.actions/1"]
        COMP["tools/compile_scene.py"]
        EMS1[".ems1 场景包"]
        SVG --> COMP --> EMS1
    end

    subgraph Core["核心运行时 (C11 / Apache-2.0)"]
        LOADER["em_scene_loader<br/>(Flash XIP / 内存零拷贝)"]
        PLAYER["em_scene_player<br/>(通道混合 / 弹簧 / 口型 / 2.5D 视差)"]
        CANVAS["em_canvas<br/>(矢量 + 网格 -> RGB565)"]
        LOADER --> PLAYER --> CANVAS
    end

    subgraph Apps["目标端"]
        HOST["主机验证<br/>8 组 CTest + Loader / Turn 测试"]
        SHOWCASE["projects/roster_showcase<br/>4 角色 + BMI270 2.5D 视差"]
        XIAOZHI["projects/xiaozhi_dafeiyu<br/>小智语音助手 + 触控数字人"]
    end

    EMS1 --> LOADER
    CANVAS --> HOST
    CANVAS --> SHOWCASE
    CANVAS --> XIAOZHI
```

---

## 仓库导航

| 路径 | 职责说明 | 代码协议 | 入口文档 |
| --- | --- | --- | --- |
| `components/emote_motion/` | 独立 C11 渲染与动作引擎（含 8 组 Host 单测） | Apache-2.0 | [组件说明](components/emote_motion/README.md) |
| `tools/` | SVG → `.ems1` 编译器、EMS1 验收门禁与 **Quick Face 单图立绘工具** | Apache-2.0 | [Quick Face 说明](tools/quick_face/README.md) |
| `examples/host-avatar-scene/` | 原创极简示例：`tidewatch`（3 视角）与 `clayfox`（单视角） | Apache-2.0 | [编译示例](examples/host-avatar-scene/README.md) |
| `projects/quick_face_showcase/` | 独立胸像轮播，含 10 个角色的待机、眨眼和模拟口型 | Apache-2.0（代码） | [Quick Face Showcase](projects/quick_face_showcase/README.md) |
| `projects/roster_showcase/` | 轻量 EMS1 多角色演示（含 **BMI270 2.5D 视差**、转身、缩放） | Apache-2.0 | [Showcase 说明](projects/roster_showcase/README.md) |
| `projects/xiaozhi_dafeiyu/` | 小智语音数字人（Mosaico Ideas 安装码 `200303`，基于固定版本的 submodule） | MIT | [小智大肥鱼说明](projects/xiaozhi_dafeiyu/README.md) |

> **说明**：`projects/*/assets/` 中的部分角色 `.ems1` 与封面图受**非商业演示协议**约束，不适用代码部分的 Apache-2.0 / MIT，请务必查看 [协议与资产归属](#协议与资产归属)。

---

## 快速开始（主机端，无需硬件）

依赖：`cmake`、C11 编译器（GCC / Clang）、Python 3.9+。

```sh
# 1. 构建并运行 emote_motion 8 组单元测试（ASan / UBSan / LSan）
cmake -S components/emote_motion -B /tmp/kinetic2d-host -DEMOTE_MOTION_SANITIZE=ON
cmake --build /tmp/kinetic2d-host -j
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 \
  ctest --test-dir /tmp/kinetic2d-host --output-on-failure

# 2. 编译原创 3 视角 SVG 示例并用 C 端加载器校验
python3 tools/compile_scene.py examples/host-avatar-scene/tidewatch.scene.json \
  --ems1 /tmp/tidewatch.ems1 --all-views
/tmp/kinetic2d-host/emote_scene_loader_tests /tmp/tidewatch.ems1

# 3. 批量校验仓库内所有预编译 .ems1 资源包
for scene in projects/roster_showcase/assets/*_native.ems1 \
             projects/xiaozhi_dafeiyu/assets/wardrobe/*.ems1; do
  /tmp/kinetic2d-host/emote_scene_loader_tests "$scene" || exit 1
done
```

---

## 扩展与二次开发指南

### 1. 给角色接入「拖动 + BMI270 IMU」2.5D 视差

`components/emote_motion` 已在引擎层暴露 2.5D 视线与倾斜控制接口（见 `components/emote_motion/include/emote_motion/widget/em_scene_player.h`）：

- `em_scene_player_set_tilt(player, tilt_x)`：设置设备左右倾斜驱动量
- 播放器视线 / 视差状态：`look_x`、`look_y`、`tilt_x`、`parallax_x`、`parallax_y`

可以直接对照 `projects/roster_showcase/` 中已验证的完整实现移植到 `xiaozhi_dafeiyu` 或你自己的应用：

- **视线 / 头肩 / 手臂联动平滑滤波**：`projects/roster_showcase/main/parallax_follow.h`
- **BMI270 传感器接入与触控融合**：`projects/roster_showcase/main/roster_app.cc`（搜索 `bmi270`、`parallax_`、`em_scene_player_set_tilt`）
- **小智端接入点**：`projects/xiaozhi_dafeiyu/overlay/main/display/ems1_avatar.{h,cc}` 中封装的 `em_scene_player_t* player_`

### 2. 添加自定义角色与点击交互

- **方式 A · 单张正面立绘一键生成（推荐）**：使用 [`tools/quick_face/`](tools/quick_face/README.md)（支持浏览器 Web UI + 可选离线 MediaPipe 468 点定位 + 命令行一键出包），可从单张 PNG/JPEG 立绘直接生成带闭眼 / 笑眼 / 实时矢量口型 / 12 组标准动作 / 2.5D 跟随的 `.ems1` 包，并通过 `tools/quick_face/register_avatar.py` 一键注册到 `roster_showcase` 或 `xiaozhi_dafeiyu`（作为衣柜造型，无需修改 C++ `kRoleOptions`）：
  ```sh
  # 命令行一键出包并通过 portrait 门禁验收
  python3 tools/quick_face/quick_face.py portrait.png -o my_avatar_portrait.ems1 --gate
  # 或启动本地 Web UI 交互调校（默认 http://127.0.0.1:8765/）
  python3 tools/quick_face/serve.py
  ```
- **方式 B · 从矢量 SVG 制作多视角角色**：参考 `examples/host-avatar-scene/tidewatch.scene.json` 与 `wave.motion.json`，使用 `tools/compile_scene.py --ems1 --all-views` 编译，再通过 `catalog.json` 注册。
- **小智端点击事件与角色切换**：参考 `projects/xiaozhi_dafeiyu/overlay/main/display/emote_motion_display.cc` 中的 `TouchZone`（头 / 脸 / 躯干 / 下半身分区触发）与 `kRoleOptions`（当前保留 `kMaxRoles = 3` 顶层角色槽位；自定义 `.ems1` 建议通过 `register_avatar.py --target xiaozhi_dafeiyu` 作为衣柜造型接入，或按需扩展 `kRoleOptions`）。

---

## ESP32-S31 Mosaico 构建与实测基线

### 环境要求

- **ESP-IDF**：`7b9cc1ac79f865983f59bb8ff3ff43eb74ff1dbe`（ESP32-S31 preview；`components/emote_motion/idf_component.yml` 声明 `idf >= 6.2`）
- **板级支持工作区**：需要本地 `esp-mosaico-vibe` checkout，通过环境变量或 `-DMOSAICO_VIBE_ROOT=...` 指定

```sh
export MOSAICO_VIBE_ROOT=/path/to/esp-mosaico-vibe

# 构建独立的十角色胸像展示
idf.py --preview -C projects/quick_face_showcase build

# 构建 Roster Showcase（含 BMI270 2.5D 视差）
idf.py --preview -C projects/roster_showcase \
  -DMOSAICO_VIBE_ROOT="$MOSAICO_VIBE_ROOT" -B /tmp/roster-build build

# 小智语音数字人，首次运行自动初始化小智子模块
./projects/xiaozhi_dafeiyu/build.sh
```

> **分区提示**：`projects/xiaozhi_dafeiyu` 的 `assets` 分区为 `0x970000`（9.44 MiB），请保留其目录内 4.1 MB 的 16 视角 `lili_native.ems1`，切勿用 `roster_showcase/assets/` 中 5.8 MB 的 22 视角版本覆盖。

### 实测基线（ESP32-S31 Mosaico 480×480）

| 检查项 | 结果 |
| --- | --- |
| 主机组件单测（`ctest` + ASan/UBSan） | `8/8` 通过 |
| `EMS1` 加载与转身回归（`emote_scene_loader_tests` / `test_turn`） | 全部通过（2 组原创 SVG + 7 个设备包） |
| `roster_showcase` 整编与实板烧录 | `1556/1556` 编译通过，`assets.bin` 10.01 / 10.94 MiB，实机启动 `crash_count = 0` |
| 实板资源加载与内存水位（大肥鱼 22 视角） | 6 个资源包 mmap 挂载 **382 ms**，首角色加载 **148 ms**；空闲内部 RAM **~290 KB**（最低 214 KB），空闲 PSRAM **~9.3 MB** |

---

## 协议与资产归属

本仓库**代码协议与角色美术资产协议分离**，二次分发前请逐项核对 [LICENSE](LICENSE) 与 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)：

| 范围 | 协议 / 限制 | 说明 |
| --- | --- | --- |
| `components/emote_motion/`、`tools/`、`examples/host-avatar-scene/`、`projects/roster_showcase/`（代码） | **Apache-2.0** | 详见 `components/emote_motion/LICENSE` 与 `NOTICE` |
| `projects/xiaozhi_dafeiyu/`（代码） | **MIT** | 基于 [`78/xiaozhi-esp32`](https://github.com/78/xiaozhi-esp32)（`esp_display_present` 为 Apache-2.0） |
| `dafeiyu_native.ems1`（大肥鱼 / 溟月） | **CC BY-NC-SA 4.0（禁止商用）** | 原创角色版权归 B 站 UP 主 **「上善无形」**，矢量绑定参考 **ZipZipPipe** |
| `lingya_native.ems1`、`lili_native.ems1` 及对应封面图 | **仅限非商业性技术演示** | 不适用 Apache-2.0 / MIT |
| `mochi_inspector_native.ems1`、`tidewatch`、`clayfox` | **仓库原创示例** | 无第三方角色 IP 限制 |
