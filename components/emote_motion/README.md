# emote_motion

独立维护的嵌入式二维动画组件，版本 0.1.0。提供 motion 场景/姿态、Q8 外部驱动、纯色覆盖率、RGB565/A8 纹理网格、局部 A8 clip 和同步 RGB565 画布。C 源码可用于 ESP-IDF，也可在主机独立构建；不依赖完整的 esp_emote_gfx、raylib、SDL、LCD 或触摸驱动。

来源为 esp_emote_gfx 提交 `349c189a03357936def4759ff640843139c53530` 加本项目已经验证的 Q8、UV、覆盖率和 clip 修复，以及 Vector Puppet 的 nonzero 矢量路径实现。源文件保留许可证，逐文件来源与抽取前 SHA-256 见 `upstream.json`，许可见 `LICENSE` 和 `NOTICE`。

## 集成

ESP-IDF 将本目录放进工程 `components/`，或加入 `EXTRA_COMPONENT_DIRS`，应用声明 `REQUIRES emote_motion`。组件仅依赖 IDF 的 `esp_timer`、`freertos`、`heap`；没有自己的显示任务、屏幕驱动或触摸轮询。

桌面独立验证：

```sh
cmake -S components/emote_motion -B /tmp/emote-motion-build -DEMOTE_MOTION_SANITIZE=ON
cmake --build /tmp/emote-motion-build -j6
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 \
  ctest --test-dir /tmp/emote-motion-build --output-on-failure
```

也可以从应用 `add_subdirectory()` 后链接 `emote::motion`。主机适配在 `port/host`；IDF 使用原生平台接口。当前图片解码仅包含原始 RGB565 / RGB565A8，不提供 JPEG 解码器。

## 公共入口

```c
#include "emote_motion.h"
#include "emote_motion/em_vector.h"

em_canvas_t *canvas = em_canvas_create(480, 480);
em_motion_player_t player = {0};
em_motion_player_init_external(&player, em_canvas_display(canvas), &compiled_asset);

/* 由应用的唯一时钟求姿态，输入点仍是资产设计坐标，精度为 Q8。 */
em_motion_player_set_canvas(&player, x, y, width, height);
em_motion_player_commit_q8(&player, points_q8, point_count);
em_canvas_render(canvas, rgb565_framebuffer, stride_in_pixels);

em_motion_player_deinit(&player);
em_canvas_destroy(canvas);
```

直接矢量绘制使用 `em_canvas_begin_vector_frame()` → `em_vg_path_begin/move_to/cubic_to/fill()` → `em_canvas_end_frame()`。局部裁剪使用 `em_mesh_img_set_clip()`；描述符被复制，但 A8 与工作区由调用方持有，须存活到对象清除 clip 或销毁。

画布最大宽 512，立即式 nonzero 矢量入口最大宽 480。所有示例当前为 480×480。目标缓冲与 stride 由应用提供，画布不会异步使用它。低层高级接口位于 `include/emote_motion`；应用无需包含 `src` 内的私有头文件。

符号使用 `em_` / `EM_`，头文件位于 `emote_motion/`，与原 `gfx_` / `GFX_` 命名空间隔离。旧资产需迁移类型/常量名称后重新编译，不能跨两个库混用对象指针。

## 本轮边界

- motion 外部驱动的纯色 fill/open strip/capsule：8 个垂直子样本、连续水平覆盖率、单轮廓 evenodd；保留 Q8。
- 立即式矢量路径：保留 Puppet 的 nonzero、多子路径、矩阵、二次/三次曲线和渐变宽度描边；4 个垂直子样本，沿用原先的覆盖率精度。边/交点超限会计入 `em_vg_get_stats().overflows`，调用方应拒绝该帧。
- 纹理：固定拓扑网格、Q8 UV、共享边单次混合；当前仍为最近邻采样。
- 这两种路径填充还没有合并成同一个算法；本轮先保留各自的视觉和填充规则，集中到一个组件维护。通用非零/奇偶填充与自适应细分留给后续。
- 动作通道和场景播放器位于组件内。角色行为、素材编译器和 UI 位于示例工程。
- 由一个渲染所有者串行调用。画布图片解码器使用引用计数，可安全交替创建/销毁多个画布；立即式矢量接口保留一个当前目标，不支持并行绘制。

组件内部的纹理行采样、边缘抗锯齿和扫描线内存均提供主机测试与基准校验。

## 维护与验证

`sources.cmake` 是唯一源码清单，CMake 和 ESP-IDF 共用。`tests/` 独立维护 8 组检查：组件生命周期/nonzero 孔洞/预算、覆盖率 oracle、纹理共享边/UV、解析边缘质量，局部 clip/外部姿态/旧播放器生命周期、动作通道、场景播放器以及 EMS1 加载器。主机测试使用 ASan/UBSan。

本仓库已包含两个完整的 ESP-Mosaico 板端示例：`projects/roster_showcase`（多角色展示与 BMI270 2.5D 视差）和 `projects/xiaozhi_dafeiyu`（小智语音数字人）。
