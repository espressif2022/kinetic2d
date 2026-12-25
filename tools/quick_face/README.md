# Quick Face Studio (`tools/quick_face/`)

把**单张正面立绘**（PNG / JPEG / WebP）快速生成可直接在 **ESP32-S31 Mosaico** 上运行的 `.ems1` 动作包：自动分离头/身层、生成闭眼 (`blink`) 与笑眼 (`happy_blink`) 补丁、保留原画闭嘴 (`mouth_rest`) 并在说话时切换原生矢量口型、内置标准动作与 2.5D 眼神/头部跟随参数。

- **零 OpenCV 依赖**：仅需 `numpy` + `Pillow`（纯 NumPy 积分图双眼初定位 + PIL 画笔保护前发）。
- **MediaPipe 可选离线化**：默认不把 23 MB WASM/模型打进 Git；需要浏览器端 468 点自动人脸检测时运行 `fetch_mediapipe.py`（锁定 `@mediapipe/tasks-vision@0.10.21`，严格 SHA-256 校验，无外发遥测）；未下载时自动降级到后端 NumPy 定位 + 3 点手动点击。
- **注册到三个独立项目**：默认 Layer 0 为 `idle`（静音时 `mouth_open = 0`，避免待机嘴乱动），配置 `press_react = 0` 与 `pointer_radius = 180`（适配触摸与 BMI270 2.5D 视差），可直接通过 `register_avatar.py` 注册到 `projects/quick_face_showcase`、`projects/roster_showcase` 或 `projects/xiaozhi_dafeiyu`。

先试 [栗禾可复现示例](../../examples/quick-face-bust/README.md)，或使用 [Quick Face Skill](../../.agents/skills/kinetic2d-quick-face/SKILL.md) 引导 Agent 制作。以下命令均在仓库根目录执行。优先使用五官清晰、双眼睁开、闭嘴的胸像。全身图中脸部过小时，请先确认是否要改用头像取景。

## 1. 安装依赖与编译本地原生渲染器（推荐）

```bash
python3 -m pip install -r tools/quick_face/requirements.txt

# 编译纯 C11 原生渲染器 rig_frame（仅链接 emote::motion 与 libm）
cmake -S tools/quick_face -B tools/quick_face/build -DCMAKE_BUILD_TYPE=Release
cmake --build tools/quick_face/build -j
```

## 2. 方式 A：浏览器交互式制作（推荐）

```bash
# （可选）下载本地 MediaPipe Face Landmarker（约 23 MB，仅首次需要）
python3 tools/quick_face/fetch_mediapipe.py

# 启动本地 Web UI（默认仅监听 127.0.0.1:8765）
python3 tools/quick_face/serve.py
```

打开 `http://127.0.0.1:8765/`：
1. 拖入正面立绘（透明底 PNG 效果最佳）；若自动定位未命中，依次点击画面**左眼 → 右眼 → 嘴中心**。
2. 在主画布中切换 `idle / speak / happy / shy / surprise / sad ...` 动作，播放试听音频或上传自定义语音预览实时口型，**按住拖动**画布预览 2.5D 头部跟随。
3. 在下方四格实帧面板中，可拖框调整闭眼范围、用画笔保护前发、点击嘴中心微调口型，或导出/导入局部精修 PNG。
4. 点击 **保存并校验出包** 后即可下载 `<name>_portrait.ems1`。

![栗禾校准示例的 Studio 预览](../../docs/images/quick-face-studio.png)

## 3. 方式 B：命令行一键出包（支持 CI / 批处理）

```bash
# 自动定位双眼并输出 EMS1 + 运行 portrait 级 ASan/UBSan 门禁验收
python3 tools/quick_face/quick_face.py portrait.png -o my_avatar_portrait.ems1 --gate

# 或手动指定 480x480 舞台坐标下的锚点 (lx,ly,rx,ry,mx,my)
python3 tools/quick_face/quick_face.py portrait.png -o my_avatar_portrait.ems1 \
  --anchors 200,190,280,190,240,238 --gate
```

## 4. 从实际 EMS1 复检

CLI 没有指定锚点时用 NumPy 定位。MediaPipe 仅在装好模型的浏览器编辑器中使用。网页保存时会试渲染，仍需对导出文件单独运行 portrait 检查。检查依赖 CMake、C 编译器、ASan 和 UBSan。

```sh
python3 tools/avatar_ems1_gate.py --mode portrait my_avatar_portrait.ems1
python3 tools/quick_face/review_portrait.py my_avatar_portrait.ems1 -o build/review
```

打开 `build/review/index.html` 查看待机、闭眼、轻声、张嘴和回正。预览要求先编译 rig_frame。若角色使用自定义眨眼时间，请按实际轨道取帧。检查全部十个内置角色可将输入换成 `projects/quick_face_showcase/assets/*.ems1`。

## 5. 注册到项目

- **添加到 [Quick Face Showcase](../../projects/quick_face_showcase/README.md)**。新角色使用单视角、空皮肤名和 0.83 缩放，默认轮播待机和说话。可在对应条目的 `opening_actions` 追加模型已有的动作。

```sh
python3 tools/quick_face/register_avatar.py my_avatar_portrait.ems1 \
  --target quick_face_showcase --id my_avatar --name "我的角色"
```

注册会复制模型并更新对应目录的 `catalog.json`，不会烧录。ID 以小写字母开头，共 2–18 个小写字母、数字或下划线。默认拒绝重名，确认替换目标后才使用 `--force`。


- **添加到 `projects/roster_showcase`（独立角色）**：

```bash
python3 tools/quick_face/register_avatar.py my_avatar_portrait.ems1 \
  --target roster_showcase --id my_avatar --name "我的角色"
```

- **添加到 `projects/xiaozhi_dafeiyu`（作为 `dafeiyu` 衣柜造型，无需修改 C++ `kRoleOptions`）**：

```bash
python3 tools/quick_face/register_avatar.py my_avatar_portrait.ems1 \
  --target xiaozhi_dafeiyu --id my_avatar --name "我的角色" --parent-role dafeiyu
```

随后按根目录 `README.md` 中的 ESP-IDF / Mosaico 编译步骤重新构建并烧录即可在设备上切换体验。

## 6. 回归与审片

Host CI 检查十个示例的眼区和嘴区是否有预期的亮度变化，待机结束时是否回正。每次运行还会生成 `portrait-review` 归档。解压后打开 `index.html` 查看栗禾重编结果和内置胸像。区域变化检查不能判断眼皮形状是否自然，仍需查看实帧。
