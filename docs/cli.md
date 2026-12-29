# Kinetic2D 命令行

在仓库根目录使用 Python 3.10+、CMake、C/C++ 编译器和 zlib 开发库。建议用独立虚拟环境安装依赖。EMS1 实帧预览和场景导出使用 rig_frame。舞台原生检查会按需构建到 build/stage-pack-check-native。

```sh
python3 -m pip install -r tools/quick_face/requirements.txt -r tools/rig2/requirements.txt
cmake -S tools/quick_face -B tools/quick_face/build
cmake --build tools/quick_face/build -j
```

所有子命令在标准输出返回 `kinetic2d.result/1`。加 `--json` 输出单行，失败退出码非零。查看 `checks`、`skipped`、`diagnostics`、`outputs`、`budget` 和 `next`。仅 inspect 时不会编译。压缩包在 import 时复编验证。每次 import 都选一个尚不存在的目录，避免覆盖已有工程。其余生成文件的命令会替换指定输出。

| 输入 | 处理路线 | 检查范围 |
|---|---|---|
| 正脸 PNG、JPEG、WebP、Quick Face ZIP 或回导目录 | quick_face | EMS1、眨眼、指针与口型，支持胸像注册预检 |
| motion.scene/1、Motion 工程 | motion_rig | 编译所有视角，检查引用和原生加载。单独 SVG 或 actions 只做识别 |
| EMS1 | ems1 | 查看皮肤和角度，按目标验证或预览。可编辑源需要另行提供 |
| 舞台清单、RIG2、舞台工程 | rig2 | live_stage 加载、可选双角色切换、手型及动作。改密度和导出需要源工程 |
| 手型清单、HND1 | hands | build、validate，使用原生舞台和默认主角 |
| RIG1、SNG1、ZBG1 | 辅助识别 | 兼容旧包用专用脚本。ZBG1 检查尺寸和解压 |

`candidate_targets` 列出候选项。用 `validate --target` 测试指定目标。ems1 做通用视图加载，quick_face_showcase 还检查胸像行为。roster_showcase、xiaozhi_dafeiyu 的目录、可用动作和容量在注册试打包时核对。live_stage 需要舞台播放器可加载的模型，视图数量不能单独证明兼容性。预览不会更改 catalog、刷机或推送。

## Quick Face

```sh
Q=examples/quick-face-bust
python3 tools/k2d.py inspect "$Q/lihe.png" --json
python3 tools/k2d.py export "$Q/lihe.png" --recipe "$Q/calibration.json" --out build/lihe.zip
python3 tools/k2d.py import build/lihe.zip --route quick_face --out build/lihe
python3 tools/k2d.py build build/lihe --out build/lihe.ems1
python3 tools/k2d.py validate build/lihe.ems1 --target quick_face_showcase
python3 tools/k2d.py preview build/lihe.ems1 --ms 2770 --out build/blink.png
```

不带配方时自动定位。失败可传 `--anchors 198,213,284,213,241,268`，依次为 480×480 舞台坐标系的左眼、右眼、嘴心。回导后编辑 recipe.json 和 source.png。导出默认保留工作图，另存原图需显式选择 `--include-original`。视觉验收用 [Quick Face 工作流](../.agents/skills/kinetic2d-quick-face/SKILL.md)。

## Motion Rig

```sh
S=examples/host-avatar-scene/tidewatch.scene.json
python3 tools/k2d.py inspect "$S" --json
python3 tools/k2d.py export "$S" --out build/tide.k2d
python3 tools/k2d.py import build/tide.k2d --out build/tide
python3 tools/k2d.py build build/tide --out build/tide.ems1
python3 tools/k2d.py preview build/tide --angle 90 --clip 0 --ms 300 --out build/right.png
```

工程包含 scene、引用的 SVG、贴图和外部动作、运行包及一帧参考图。EMS1 预览按播放器的角度选择规则渲染。缺少指定视角时会提示使用了最近视角，核对实际视角请查看 angles_by_skin。

## RIG2 舞台

```sh
M=examples/rig2/ningxiaoyou
python3 tools/k2d.py export "$M/concert.json" --hands "$M/palms.json" \
  --companion examples/rig2/xiaoyou/manifest.json --out build/show.k2d
python3 tools/k2d.py import build/show.k2d --out build/show
python3 tools/k2d.py validate build/show --target live_stage
for profile in body1 body2; do
  python3 tools/k2d.py build build/show --profile "$profile" --out "build/$profile.rig2"
  python3 tools/k2d.py preview build/show --profile "$profile" --shot full --ms 1200 \
    --out "build/$profile.png"
done
```

`export` 默认使用 `--scope model`，只收录用户提供的主副角清单及实际图集、所选手型源、运行包、预算及主角参考帧，**不会自动打包仓库自带的舞台背景和动作库**。需要导出完整封闭舞台包时显式传 `--scope stage`（可配合 `--background PATH.bg` 和 `--stage-dir DIR` 指定自定义舞台背景与四份动作数据）。两类 `.k2d` 都保存 SHA-256 清单，导入时逐项核对并比较重编产物。校验和用于检查内容一致性，来源可信度需另行判断。编译依赖版本差异可能导致重编不一致。

build 只生成主角。source 沿用清单，body1 和 body2 只覆盖主角身体纹理密度，头部密度与显示比例保持不变。舞台预览用 `--ms` 采样主角，暂不支持指定角度或片段。双角色加载和切换已在主机单独检查。部署前还需核对目标固件支持的 flags。

字库从目标工程单独提供。配置好 IDF 依赖后可用默认字库，或传入相同版本的文件。pack 生成完整的舞台 assets.bin 并按 partitions.csv 核对容量。

```sh
python3 tools/k2d.py pack build/show --profile body2 --font-file "$FONT" --out build/assets.bin
```

报告中 compressed_bytes 是角色文件大小，inflated_bytes 是展开载荷，face_cache_bytes 来自原生播放器。设备 PSRAM、首帧和蓝牙稳定性请填写[板端记录表](stage-hardware-review.md)。

## 显式注册

```sh
python3 tools/k2d.py register build/lihe.ems1 --target roster_showcase \
  --id lihe_review --name 栗禾 --font-file "$FONT" --dry-run
```

先检查返回的 plan、packed_bytes 和 remaining_bytes。小智目标先按项目说明 prepare，并提供 `--base-assets`。确认写入后将 `--dry-run` 改为 `--write`。同名更新还需要 `--force`。保留原 catalog 和模型以便恢复。若写入被中断，先检查注册目录旁的 .register-*/pending.json 与 original 备份。

旧脚本的 `--target tianyi_stage` 仍可使用，结果中的规范名称为 `live_stage`。
