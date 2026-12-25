---
name: kinetic2d-quick-face
description: 在 Kinetic2D 中把单张正面图片制作成会眨眼和说话的 EMS1 胸像，校准眼嘴、检查原生渲染、修复表情错位或注册 Quick Face Showcase。已有分层 SVG 的多视角动作请使用 kinetic2d-motion-rig。
---

# Quick Face 胸像制作

先定位目标仓库，确认存在 `tools/quick_face/quick_face.py`。以下路径相对仓库根目录。仅查看、未授权写工程或仅做仿真时，用临时目录放所有输出，跳过项目注册和设备操作。已有角色先保留原图和校准记录。

## 制作

- 确认输入是单角色正面 PNG、JPEG 或 WebP。优先使用闭嘴、双眼睁开、露出额头和肩颈的胸像。全身图人脸太小时，尊重用户要求的构图，必要时另做胸像取景对照。已有 EMS1 直接进入复检。
- 按 [Studio 说明](../../../tools/quick_face/README.md) 安装依赖并编译 rig_frame。无工程写权限时把 CMake 的 -B 指向临时目录，并设置 `QUICK_FACE_FRAME_BIN` 指向其中的 rig_frame。
- 网页可选本地 MediaPipe；未安装模型时使用 NumPy 或手动三点。CLI 的自动检测使用 NumPy。报告实际检测途径，不能把后备定位计为 MediaPipe 命中。
- 自动初稿用 `python3 tools/quick_face/quick_face.py portrait.png -o build/portrait.ems1 --gate`，先创建输出目录。已有校准参数、误检或需要律动时，参照[栗禾示例](../../../examples/quick-face-bust/README.md)与[校准和验收](references/visual-review.md)，按原画调整参数。不要把栗禾坐标照搬给其他人物。

## 复检与交付

```sh
python3 tools/avatar_ems1_gate.py --mode portrait build/portrait.ems1
python3 tools/quick_face/review_portrait.py build/portrait.ems1 -o build/review
```

打开实际输出的 PNG 或 index.html，逐张核对原图、待机、闭眼、轻声、张嘴、回正。检查眼珠残留、刘海缺口、双嘴、颈部断层和静音误开口。技术检查只说明模型能否运行。失败时保留首次结果，修正眼框或锚点、重新编译，再用同一时间点对照。缺少必要素材或无法查看实帧时标记未验证项。

提供原图位置、校准值、EMS1、预览和检查结果。用户要求批量验证时，分别统计自动命中、后备命中、实际出包和视觉可用数量。仅当请求涉及项目注册、板端测试或固件部署时，读取[项目接入](references/deployment.md)。
