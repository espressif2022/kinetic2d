# Kinetic2D

Lightweight C11 2D/2.5D character rig & motion engine for embedded displays (with ESP32-S31 Mosaico demos).

独立整理的二维/2.5D 角色渲染引擎与嵌入式交互示例仓库，包含：

- **`components/emote_motion/`**（Apache-2.0）：纯 C11 独立矢量/网格混合渲染与动作驱动引擎，可在主机或 ESP-IDF 上独立编译与测试。
- **`projects/roster_showcase/`**：轻量 EMS1 多角色演示工程，**内置触控拖拽 + BMI270 IMU 2.5D 视差参考实现**、360° 转身拖拽与双指缩放。
- **`projects/xiaozhi_dafeiyu/`**（MIT 基座）：Mosaico Ideas「小智语音数字人 · 大肥鱼」（安装码 `200303`）当前可运行源码，已与 `roster_showcase` 解耦。
- **`examples/host-avatar-scene/` + `tools/compile_scene.py`**：零第三方 IP 的最小 `motion.scene/1` → `.ems1` 示例与编译器。

> **协议说明**：本仓库代码与角色美术资产采用不同协议。代码为 Apache-2.0 / MIT；角色资产（含 `dafeiyu_native.ems1` CC BY-NC-SA 4.0、`lingya_native.ems1`、`lili_native.ems1`）**仅供非商业性技术演示使用**。详见 [LICENSE](LICENSE) 与 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。

---

## 目录结构

```text
kinetic2d/
├── components/emote_motion/       # 独立渲染与动作组件（含 Host CMake 与 8 组单测）
├── tools/                         # 最小 standalone SVG -> EMS1 编译器
│   ├── compile_scene.py
│   ├── compile_actions.py
│   ├── svg_utils.py
│   ├── svg_normalize.py
│   └── zlib_opt.py
├── examples/host-avatar-scene/    # 原创极简角色示例（tidewatch / clayfox）
├── projects/
│   ├── roster_showcase/           # EMS1 + BMI270 IMU 2.5D 视差 + 转身/缩放演示
│   └── xiaozhi_dafeiyu/           # 小智语音数字人（独立包含 3 个 .ems1）
├── LICENSE
└── THIRD_PARTY_NOTICES.md
```

---

## 快速开始：主机端测试与编译最小角色

依赖：CMake、C11 编译器、Python 3.9+。

```sh
# 1. 构建并运行 emote_motion 主机单元测试（ASan/UBSan）
cmake -S components/emote_motion -B /tmp/emote-motion-host -DEMOTE_MOTION_SANITIZE=ON
cmake --build /tmp/emote-motion-host -j
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 \
  ctest --test-dir /tmp/emote-motion-host --output-on-failure

# 2. 编译原创 3 视角 SVG 示例并用 C 端加载器验证
python3 tools/compile_scene.py examples/host-avatar-scene/tidewatch.scene.json \
  --ems1 /tmp/tidewatch.ems1 --all-views
/tmp/emote-motion-host/emote_scene_loader_tests /tmp/tidewatch.ems1

# 3. 校验全部随仓分发的 .ems1 资产包
for scene in projects/roster_showcase/assets/*_native.ems1 projects/xiaozhi_dafeiyu/assets/wardrobe/*.ems1; do
  /tmp/emote-motion-host/emote_scene_loader_tests "$scene" || exit 1
done
```

---

## 常见扩展指引

### 1. 给「鲸尾女仆」增加拖动与 IMU 2.5D 视差

`components/emote_motion` 已内置 2.5D 视线与视差接口（见 `include/emote_motion/widget/em_scene_player.h`）：

- `em_scene_player_set_tilt(player, tilt_x)`
- 场景通道 / 播放器字段：`look_x`、`look_y`、`tilt_x`、`parallax_x`、`parallax_y`

**完整可运行的参考实现**位于 `projects/roster_showcase/`：

- 平滑跟随与手臂联动算法：`projects/roster_showcase/main/parallax_follow.h`
- BMI270 传感器初始化与触控/IMU 融合：`projects/roster_showcase/main/roster_app.cc`（搜索 `bmi270` / `parallax_` / `em_scene_player_set_tilt`）

`projects/xiaozhi_dafeiyu` 当前版本尚未接入 BMI270，可通过 `main/display/ems1_avatar.{h,cc}` 封装的 `player_` 直接接入上述接口。

### 2. 添加自己的角色与点击事件

- **最小自定义角色**：按 `examples/host-avatar-scene/tidewatch.scene.json` 准备分层 SVG 与动作 JSON，用 `tools/compile_scene.py --ems1` 编译出 `.ems1`，再通过 `catalog.json` 注册。
- **小智端点击分区与角色列表**：见 `projects/xiaozhi_dafeiyu/main/display/emote_motion_display.cc`（`TouchZone` 点击分区、`kRoleOptions` 与 `catalog.json` 读取逻辑）。
- **当前限制**：通用角色自动导入工具仍在整理中；目前 `xiaozhi_dafeiyu` 内部仍存在部分角色 ID/别名与 `kMaxRoles = 3` 的硬编码，新增角色需要同步更新 `kRoleOptions`。

---

## ESP32-S31 Mosaico 构建说明

- **ESP-IDF 版本**：`7b9cc1ac79f865983f59bb8ff3ff43eb74ff1dbe`（ESP32-S31 preview；`components/emote_motion/idf_component.yml` 要求 `idf >= 6.2`）。
- **依赖工作区**：需要外部 `esp-mosaico-vibe` checkout，通过环境变量或 `-DMOSAICO_VIBE_ROOT=...` 指定。

```sh
export MOSAICO_VIBE_ROOT=/path/to/esp-mosaico-vibe

# 构建 Roster Showcase（含 BMI270 2.5D 视差）
idf.py --preview -C projects/roster_showcase -DMOSAICO_VIBE_ROOT="$MOSAICO_VIBE_ROOT" -B /tmp/roster-build build

# 构建 小智语音数字人（务必传入 --language zh-CN，因 sdkconfig.defaults.esp32s31 锁定中文）
cd projects/xiaozhi_dafeiyu
python3 scripts/build.py espressif/esp-mosaico --language zh-CN
# 或直接调用 idf.py：
idf.py --preview -DMOSAICO_VIBE_ROOT="$MOSAICO_VIBE_ROOT" -B /tmp/xiaozhi-build build
```

> 注意：`projects/xiaozhi_dafeiyu` 的 `assets` 分区为 `0x970000`（约 9.44 MiB），请保留其目录内 4.1 MB 的 16 视角 `lili_native.ems1`，勿用 `roster_showcase/assets/` 中 5.8 MB 的 22 视角版本覆盖。
