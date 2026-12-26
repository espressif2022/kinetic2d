# VRM 0.x / 1.0 离线烘焙实验

已验样本为 [VRM1_Constraint_Twist_Sample](https://github.com/vrm-c/vrm-specification/tree/master/samples/VRM1_Constraint_Twist_Sample)，© 2022 pixiv Inc.，版本 v1.0.1。遵循 [VRM Public License 1.0](https://vrm.dev/licenses/1.0/) 和模型内的 meta。仓库不包含样本。使用其他模型前请检查修改与再分发授权。

只处理可信的本地输入。先安装 tools/rig2/requirements.txt 和 tools/quick_face/requirements.txt，准备好 CMake 与 C/C++ 编译器。将 K2D_PIXIV_VRM 设为上述样本的本地路径，输出目录须为新路径。

```sh
python3 tools/rig2/vrm_bake.py "$K2D_PIXIV_VRM" build/avatar
python3 tools/k2d.py validate build/avatar/manifest.json --target tianyi_stage
python3 tools/k2d.py preview build/avatar/manifest.json --ms 1200 --out build/avatar.png
python3 tools/k2d.py export build/avatar/manifest.json --out build/avatar.k2d
python3 tools/k2d.py import build/avatar.k2d --out build/rebuilt
cmp build/avatar/avatar.rig2 build/rebuilt/runtime/stage_primary.rig2
python3 -m unittest discover -s tests -p test_vrm_bake.py -v
```

输入限于 Y 向上、水平 T 姿势的人形，VRM 0.x 默认朝 -Z，1.0 默认朝 +Z。只读内嵌缓冲区、蒙皮三角网格、每顶点四个权重、基础色和内嵌 PNG/JPEG 的浮点 TEXCOORD_0。使用正交投影和深度测试，忽略 MToon 光照、描边、表情、SpringBone、材质采样器及约束。多场景、独立静态挂件、多层半透明衣饰尚未验证。MASK 使用材质阈值，BLEND 在超采样时按 0.35 阈值裁切。

按三角形累计权重切分，肩袖、长发和关节重叠区域采用几何启发式处理。头、躯干和鞋生成 16 个方向，手和肢体复用标准姿势。请检查肩袖、手腕、头发遮挡及侧背面。当前样本的胸前发束会归入后发，手型固定。可编辑 PNG 和 manifest.json 后用现有 RIG2 工具重编。

输出中的 vrm-source.json 记录原模型摘要和授权元数据。常规 .k2d 导出仅收录 RIG2 工程及舞台依赖，分享时请另附原模型的授权记录。实机性能、其他模型兼容性需单独验证。

## 裙装回归

[VRoid Studio 样本](https://opengameart.org/content/vroid-studio-cc0-models) 的 AvatarSample_D Darkness 和 AvatarSample_E 分别覆盖黑色长裙与围裙蕾丝。用 K2D_DARK_VRM 和 K2D_VIVI_VRM 指向解压出的文件后执行上面的 unittest。识别名称含 skirt 或 スカート 的辅助骨骼，将其图元交给躯干并启用腰线分割。未模拟独立布料物理。检查动作时重点观察抬腿的裙侧、膝盖和袖口。要测试双倍纹理密度，在生成的清单中设置 head_density 和 body_density 为 2 后重新编译。
