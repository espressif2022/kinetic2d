# 最小 SVG 角色场景示例 (`motion.scene/1` → `.ems1`)

本目录包含两个原创、无第三方版权限制的极简 SVG 示例角色：

- `tidewatch.scene.json`：3 视角（正面 / 左侧 / 右侧）示例，配 `wave.motion.json` 挥手动作。
- `clayfox.scene.json`：单正面视角示例。

## 4 步编译并验证

在仓库根目录执行（只需 C11 编译器、CMake 与 Python 3.10+ 标准库）：

```sh
# 1. 构建独立的 emote_motion 主机库与测试
cmake -S components/emote_motion -B /tmp/emote-motion-host -DEMOTE_MOTION_SANITIZE=ON
cmake --build /tmp/emote-motion-host -j

# 2. 跑 8 组组件单元测试
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 \
  ctest --test-dir /tmp/emote-motion-host --output-on-failure

# 3. 编译 SVG + motion.scene/1 为 .ems1
python3 tools/compile_scene.py examples/host-avatar-scene/tidewatch.scene.json \
  --ems1 /tmp/tidewatch.ems1 --all-views
python3 tools/compile_scene.py examples/host-avatar-scene/clayfox.scene.json \
  --ems1 /tmp/clayfox.ems1 --all-views

# 4. 用 C 端真实加载器验证产物
/tmp/emote-motion-host/emote_scene_loader_tests /tmp/tidewatch.ems1
/tmp/emote-motion-host/emote_scene_loader_tests /tmp/clayfox.ems1
```

> 若使用 `--normalize-svg` 参数，依赖同目录的 `tools/svg_normalize.py`；若使用 `--zopfli` 压缩，需要安装可选第三方包 `zopfli`（不传该参数时默认使用标准库 `zlib`）。

<a id="preview"></a>
## 三视角预览 · Preview the wave

![从左至右为 270°、0°、90° 的挥手动作](../../docs/images/tidewatch.gif)

在仓库根目录执行以下命令。主机渲染工具 `rig_frame` 使用与板端相同的 C 播放器。以下示例在小端主机上用 FFmpeg 将 RGB565 帧转成 PNG。

Run from the repository root. On a little-endian host, these commands use the native C player and FFmpeg to export PNGs. Edit only the copy in `build/wave-demo`.

```sh
cmake -S tools/quick_face -B build/rig -DCMAKE_BUILD_TYPE=Release
cmake --build build/rig -j
mkdir -p build/wave-demo
cp examples/host-avatar-scene/tidewatch*.svg examples/host-avatar-scene/*.json build/wave-demo/
cd build/wave-demo

render_wave() {
  python3 ../../tools/compile_scene.py tidewatch.scene.json --ems1 "$1.ems1" --all-views || return 1
  for angle in 270 0 90; do
    ../rig/rig_frame "$1.ems1" 0 400 "$angle" "$1-$angle.rgb565" || return 1
    ffmpeg -v error -y -f rawvideo -pixel_format rgb565le -video_size 480x480 \
      -i "$1-$angle.rgb565" -frames:v 1 "$1-$angle.png" || return 1
  done
}
render_wave before
```

在当前目录的 `tidewatch.scene.json` 中找到 `node_bindings` 下的 `carrier`，将 `rot` 绑定的 `scale` 从 `0.38` 改成 `0.20`，在同一终端执行 `render_wave after`。比较每对 `before-*.png` 和 `after-*.png`。400 ms 时 `arm_wave` 为 1，手臂正好位于动作极值。正面和右侧的手臂位置会变化，左侧在这一帧完全相同。查看 270° 视图的 `draw_order`，袖子和棱镜先绘制，随后被外套遮住。

In the copied `tidewatch.scene.json`, change the rotation scale of `carrier` under `node_bindings` from `0.38` to `0.20`. Run `render_wave after` in the same shell. Compare each pair at 400 ms, when `arm_wave` reaches 1. The front and right views show less arm movement. The left-facing frames at this instant are identical. In the 270° view, `draw_order` puts the jacket in front of the sleeve and prism.
