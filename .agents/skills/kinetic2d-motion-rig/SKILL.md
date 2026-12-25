---
name: kinetic2d-motion-rig
description: 在 Kinetic2D 中创建或修改分层 SVG、motion.scene/1、motion.actions/1，编译多视角 EMS1 并用原生加载器检查。单张头像眨眼和说话请使用 kinetic2d-quick-face。
---

# 分层 SVG 与动作

从目标仓库根目录执行。先看 [Tidewatch 三视角场景](../../../examples/host-avatar-scene/tidewatch.scene.json) 和[动作文件](../../../examples/host-avatar-scene/wave.motion.json)。单视角可参考同目录的 Clayfox。

1. 核对 scene 的 motion、各角度 svg 路径、部件 ID、part_map、pivots 和画序。保留原有通道名称和未请求修改的视角。缺少侧背素材时记录覆盖范围，不虚报完整转身。
2. 调整动作时先找出受驱动的通道与节点，检查关键帧时长、首尾姿势和循环边界。持物动作观察握点、肩袖和不应跟动的头发。不要将其他项目的格式直接改扩展名当作 EMS1。
3. 使用 [Host 示例说明](../../../examples/host-avatar-scene/README.md) 构建 C11 运行时，然后编译和加载实际目标。以下命令可先跑通样例。

```sh
cmake -S components/emote_motion -B build/host -DEMOTE_MOTION_SANITIZE=ON
cmake --build build/host -j
ctest --test-dir build/host --output-on-failure
python3 tools/compile_scene.py examples/host-avatar-scene/tidewatch.scene.json --ems1 build/tidewatch.ems1 --all-views
build/host/emote_scene_loader_tests build/tidewatch.ems1
```

4. 需要预览时按 [Quick Face 工具说明](../../../tools/quick_face/README.md) 构建共用的 rig_frame。它的单帧命令为 `rig_frame <ems1> <动画索引> <毫秒> <角度> <输出文件>`，输出为原始 RGB565。对已登记角度抽取中性、动作极值和回正帧，分别检查遮挡与实际位移。C 加载成功不能替代画面检查。
5. 交付可编辑 SVG、JSON、编译包与验证结果。多视角角色参考 [Roster Showcase](../../../projects/roster_showcase/README.md) 配置；仅在用户需要集成时修改工程。
