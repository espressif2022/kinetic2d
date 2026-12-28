# 柠小柚 · 连续转身实验

用星光花园现有的 2D 原画测试 0° 到左右 90° 的连续投影。实验在 Linux 主机上离线渲染，保持 RIG2 格式和设备播放代码原样。主机用三倍边长超采样重画部分图层，再回到 480 × 480。对照视频左侧是现有软件播放器，右侧是实验版。视频的 30 fps 代表回放速度。

## 复现

从仓库根目录运行，需要 Python 3.10 或更高版本、CMake、C 编译器、zlib 开发包，以及带 libx264 的 FFmpeg。中间帧和重编文件约需 1 GB 空间。

```sh
python3 -m pip install -r tools/rig2/requirements.txt
B=build/surface-preview
python3 examples/rig2/ningxiaoyou/concert.py "$B/show"
python3 -m examples.rig2.surface_preview.capture --repo . --show "$B/show" --out "$B/capture"
python3 -m examples.rig2.surface_preview.preview --capture "$B/capture" --out "$B/page"
python3 -m unittest examples.rig2.surface_preview.test_hair examples.rig2.surface_preview.test_surface
```

在浏览器打开输出目录中的 `page/index.html`。按 1、2、3 切换转身、待机、舞蹈，按左右方向键逐帧。页面的定位按钮停在舞蹈第 48 帧，帧号从零计。需要重用实际设备背景时，采集命令可加 `--background /path/to/garden.bg`。不同 FFmpeg 版本产生的背景量化可能略有差异。

## 画面从哪里来

- `capture.py` 只在采集目录中构建带记录点的播放器副本。每帧只求解一次姿态，先输出原始 RGB565 帧，再从同一绘制队列提取舞台、翅膀和四肢底板及其深度。记录点不匹配时立即报错。色彩和有符号深度均为小端 16 位，深度除以 16，越小越近。
- `turn` 固定 VRMA 第一帧，头在第 0、55、115、175、232 帧依次经过 0°、90°、0°、−90°、0°，身体晚 7 帧。`idle` 从稳定待机开始，持续 6 秒。`dance` 用原 VMD 动作前 8 秒。三段使用同一个 0.85 倍镜头，全程没有语音输入。
- `bindings.py` 与 `face.py` 把头图对应到同一组眉眼、下颌、鬓角和轮廓节点。近眼、远眼和发缘分别控制材质权重。静默嘴线来自 `rest.png`，花饰取自带花和无花图的配准差异。右转时保留正面刘海分缝。五官和衣片的对应点由人工标注。
- `hair.py` 在屏幕空间求解固定长度的发链。`locks.py` 将同一张后发图绑定到 5 条链，另有两条鬓发。独立根点跟随头部，发尾响应根点加速度、转速和轻风。原稿没有逐束完整底画，后发内部仍为共享表面。
- `outfit.py` 将正面和侧面衣裙的领口、肩部、腰线和裙褶对应起来。胸胯分别驱动同一张网格，领口到下颌之间单独拉伸。`mesh.c` 在三角形内采样两套 UV，用带符号距离插值轮廓，结合原播放器的深度作遮挡。每帧检查所有可见表面的三角形朝向。

## 验收边界

`report.json` 中每个差值数组依次对应原版和实验版。对编码前每侧 x ∈ [100, 380)、y ∈ [35, 255) 的 8 位 BGR 像素，逐对相邻帧取绝对差均值，汇总峰值和 P95。它同时包含身体运动、头发运动和轮廓变化。发尾数据是五条后发链末端相对静形的横向偏移峰值，单位为屏幕像素。

这份绑定只覆盖柠小柚的星光花园。斜侧面仍有刘海、耳饰和领口纹理过渡，手臂与裙摆的交界沿用原有肢体深度。未覆盖背面、说话口型、蓝牙播放及板端性能。迁移其他角色需要重新标注图层和对应点。
