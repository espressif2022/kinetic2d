# 引擎接入与验证

以下命令从仓库根目录运行。胸像视觉复检见 [Quick Face](../tools/quick_face/README.md)。

## 快速开始（主机端，无需硬件）

依赖：`cmake`、C11 编译器（GCC / Clang）、Python 3.10+。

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
for scene in projects/quick_face_showcase/assets/*.ems1 \
             projects/roster_showcase/assets/*_native.ems1 \
             projects/xiaozhi_dafeiyu/assets/wardrobe/*.ems1; do
  /tmp/kinetic2d-host/emote_scene_loader_tests "$scene" || exit 1
done
```

---

## 扩展与二次开发指南

### 给角色接入「拖动 + BMI270 IMU」2.5D 视差

`components/emote_motion` 已在引擎层暴露 2.5D 视线与倾斜控制接口（见 `components/emote_motion/include/emote_motion/widget/em_scene_player.h`）：

- `em_scene_player_set_tilt(player, tilt_x)`：设置设备左右倾斜驱动量
- 播放器视线 / 视差状态：`look_x`、`look_y`、`tilt_x`、`parallax_x`、`parallax_y`

可以直接对照 `projects/roster_showcase/` 中已验证的完整实现移植到 `xiaozhi_dafeiyu` 或你自己的应用：

- **视线 / 头肩 / 手臂联动平滑滤波**：`projects/roster_showcase/main/parallax_follow.h`
- **BMI270 传感器接入与触控融合**：`projects/roster_showcase/main/roster_app.cc`（搜索 `bmi270`、`parallax_`、`em_scene_player_set_tilt`）
- **小智端接入点**：`projects/xiaozhi_dafeiyu/overlay/main/display/ems1_avatar.{h,cc}` 中封装的 `em_scene_player_t* player_`

- **小智端点击事件与角色切换**：参考 `projects/xiaozhi_dafeiyu/overlay/main/display/emote_motion_display.cc` 中的 `TouchZone`（头 / 脸 / 躯干 / 下半身分区触发）与 `kRoleOptions`（当前保留 `kMaxRoles = 3` 顶层角色槽位；自定义 `.ems1` 建议通过 `register_avatar.py --target xiaozhi_dafeiyu` 作为衣柜造型接入，或按需扩展 `kRoleOptions`）。

---

> **分区提示**：`projects/xiaozhi_dafeiyu` 的 `assets` 分区为 `0x970000`（9.44 MiB），请保留其目录内 4.1 MB 的 16 视角 `lili_native.ems1`，切勿用 `roster_showcase/assets/` 中 5.8 MB 的 22 视角版本覆盖。

## 历史实测基线（ESP32-S31 Mosaico 480×480）

| 检查项 | 结果 |
| --- | --- |
| 主机组件单测（`ctest` + ASan/UBSan） | `8/8` 通过 |
| `EMS1` 加载与转身回归（`emote_scene_loader_tests` / `test_turn`） | 全部通过（当时的 2 组原创 SVG + 7 个设备包） |
| `roster_showcase` 整编与实板烧录 | `1556/1556` 编译通过，`assets.bin` 10.01 / 10.94 MiB，实机启动 `crash_count = 0` |
| 实板资源加载与内存水位（大肥鱼 22 视角） | 6 个资源包 mmap 挂载 **382 ms**，首角色加载 **148 ms**；空闲内部 RAM **~290 KB**（最低 214 KB），空闲 PSRAM **~9.3 MB** |
| `esp32-minimal` 最小应用固件 | ESP-IDF 6.2 交叉编译，含 143.6 KiB 栗禾模型（`projects/quick_face_showcase/assets/bust02.ems1`），未接 LCD 驱动：ESP32-S3 **446.1 KiB** / ESP32-S31 **460 KiB** |
| `quick_face_showcase` 十人胸像轮播 | ESP32-S31 上关闭双线性过滤，完整轮播一轮的渲染循环采样均值 **18.12 FPS**（不代表面板刷新率） |
