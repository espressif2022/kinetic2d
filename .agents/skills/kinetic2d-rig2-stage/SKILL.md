---
name: kinetic2d-rig2-stage
description: 在 Kinetic2D 中编译、预览和主机验证多角度 RIG2 角色、HND1 手型与双角色舞台，检查视角槽位、纹理密度、兼容性和设备预算。
---

# RIG2 舞台角色检查

从 Kinetic2D 仓库根目录执行。按 [命令行手册](../../../docs/cli.md) 安装依赖。结合 [模型规范](../../../tools/rig2/registered_art.md) 和 [手型规范](../../../examples/rig2-hands/README.md) 核对目标工程。下面以柠小柚和小悠为例。

```sh
M=examples/rig2/ningxiaoyou
B=build/rig2-review
python3 tools/k2d.py inspect "$M/concert.json" --json
python3 tools/k2d.py export "$M/concert.json" --hands "$M/palms.json" \
  --companion examples/rig2/xiaoyou/manifest.json --out "$B/show.k2d"
python3 tools/k2d.py import "$B/show.k2d" --out "$B/fresh"
python3 tools/k2d.py validate "$B/fresh" --target tianyi_stage
for profile in body1 body2; do
  python3 tools/k2d.py preview "$B/fresh" --ms 1200 --profile "$profile" --out "$B/$profile.png"
done
```

1. 记录 16 个方向槽对应的视图名、实际原画及复用关系。核对头、身体、四肢、发束、表情和翅膀引用。缺图先修源清单。重复使用视图时单独记录绘制角度。
2. 检查 HND1 五姿态裁切、镜像、腕心和指根。确认主角和副角均能加载、往返切换。兼容模式按 [舞台示例](../../../examples/rig2/README.md) 组合原生 EMS1 与 RIG2 检查。
3. 主机预览采样主角。用同一动作时间点比较全身及放大后的脸、颈领、腕部和透明边缘。参照舞台示例的 stage_concert 检查连续动作，记录实际看过的正侧背、遮挡、转身接缝和切换跳变。明确列出未看到的角度。
4. 记录角色 flags、头身密度、压缩和展开字节、最大纹理和表情缓存。目标字库可用时用 pack 核对实际分区余量。交付源工程、实帧、预算和已知问题。按 [板端记录表](../../../docs/stage-hardware-review.md) 标注未测项，预览任务不改 catalog 或刷板。
