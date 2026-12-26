# VRM 1.0 离线烘焙实验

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

输入限于正面朝 +Z、Y 向上、水平 T 姿势的 VRM 1.0 人形。只读内嵌缓冲区、蒙皮三角网格、每顶点四个权重、不透明基础色和内嵌 PNG/JPEG 的浮点 TEXCOORD_0。使用正交投影和深度测试，忽略 MToon 光照、描边、表情、SpringBone、材质采样器及约束。多场景、独立静态挂件、透明衣饰、复杂裙摆尚未验证。

按三角形累计权重切分，肩袖、长发和关节重叠区域采用几何启发式处理。头、躯干和鞋生成 16 个方向，手和肢体复用标准姿势。请检查肩袖、手腕、头发遮挡及侧背面。当前样本的胸前发束会归入后发，手型固定。可编辑 PNG 和 manifest.json 后用现有 RIG2 工具重编。

输出中的 vrm-source.json 记录原模型摘要和授权元数据。常规 .k2d 导出仅收录 RIG2 工程及舞台依赖，分享时请另附原模型的授权记录。实机性能、其他模型兼容性需单独验证。
