---
name: kinetic2d
description: 在 Kinetic2D 仓库中判断混合角色素材、现有工程或未知运行包的制作路线、可用目标和交付缺项。用于需要选择 Quick Face、Motion Rig 或 RIG2 舞台的请求。
---

# 选择制作路线

在仓库根目录依次执行 `python3 tools/k2d.py inspect <输入> --json`。报告识别出的格式、可编辑源、视角、缺少的依赖和候选目标。遇到工程压缩包，先说明只识别了类型，待导入到新目录并复编后再确认内容。

- 单张正脸与眨眼、口型交给 [Quick Face](../kinetic2d-quick-face/SKILL.md)。自动定位失败时按 480×480 坐标补左眼、右眼、嘴心，保留配方和复核帧。
- 分层 SVG、scene 与动作文件交给 [Motion Rig](../kinetic2d-motion-rig/SKILL.md)。缺少 scene 时先整理部件、支点、贴图和动作引用。
- 多方向图集、RIG2、HND1 和舞台演出交给 [RIG2 Stage](../kinetic2d-rig2-stage/SKILL.md)。单张图无法证明背面和侧面覆盖。
- 只有 EMS1 时用 `validate --target` 和 `preview` 检查。需要改原画时指出缺少的配方或场景源。

按 [命令行手册](../../../docs/cli.md) 核对指定播放器。只要求预览时只输出指定帧。注册前用 `register --dry-run` 展示拟改路径、容量、备份与恢复方法。获得明确发布指令后才写入，设备操作与推送分别按用户授权执行。交付时分列原生加载、实帧目视检查和设备验收结果。
