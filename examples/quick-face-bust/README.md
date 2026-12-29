# 栗禾 · 从一张胸像到 EMS1

<img src="lihe.png" width="240" alt="原始透明胸像">
<img src="../../projects/quick_face_showcase/preview.png" width="500" alt="板端十人轮播，栗禾排在第二位">

[原图](lihe.png) 和 [校准参数](calibration.json) 是可编辑输入。内置轮播中对应的历史成品为 [bust02.ems1](../../projects/quick_face_showcase/assets/bust02.ems1)。编译器、贴图切分和动作版本会影响文件大小，重编不会替换历史成品。

## 从仓库根目录运行

使用 Python 3.10+、CMake、C 编译器 和支持 ASan/UBSan 的主机环境。无需设备、MediaPipe 或预先生成的工作区。

```sh
python3 -m pip install -r tools/quick_face/requirements.txt
cmake -S tools/quick_face -B tools/quick_face/build -DCMAKE_BUILD_TYPE=Release
cmake --build tools/quick_face/build -j
E=examples/quick-face-bust
python3 "$E/build.py"
python3 tools/quick_face/review_portrait.py "$E/build/front.ems1" -o "$E/build/review"
```

将 `build/project.zip` 拖回 Studio 可继续校准。打开 `examples/quick-face-bust/build/review/index.html` 查看关键帧。`build/gate.json` 记录原生加载和动作检查结果，`build/meta.json` 记录眼嘴坐标。需要完整试播时，安装带 libx264 的 FFmpeg 后执行以下命令。

```sh
python3 examples/quick-face-bust/preview.py
```

生成 `build/live.mp4`，480 × 480，30 FPS。前 3.6 秒待机，随后 4.8 秒说话。用模拟音量驱动，无音频。暂停在 2.77 秒看闭眼，在 4.04 秒看嘴型。

## 复用这套流程

1. 复制校准 JSON。`anchors` 依次是画面左眼、画面右眼、闭嘴线中心。`boxes` 是两个眼框，顺序为左、上、右、下，均为等比缩放并居中后的 480 × 480 画布坐标。
2. `breath` 为纵向缩放增量，`lean` 为各动作的侧摆弧度。`head_y_gain` 和 `roll_gain` 调整头部起伏和旋转。示例仅调整待机与说话。
3. `calibration.json` 的 `lid` 控制闭眼弧度、边缘过渡和前发保护。它针对栗禾的画风。换角色时要重新确认眼框、肤色和发丝遮挡。
4. 使用 `python3 examples/quick-face-bust/build.py --image avatar.png --calibration avatar.json --output-dir build/avatar`。复检后按[注册说明](../../tools/quick_face/README.md)加入独立 Showcase。
