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
