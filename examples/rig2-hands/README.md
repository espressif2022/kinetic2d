# 舞台共享手型（HND1）

`hands.png` 是本地生成的透明图集，包含张手、半握、握拳、指向和 V 字。每个姿态的标注按裁切框、腕心、食指根、拇指根的顺序排列，单位为原始图集像素。以拇指在画面左侧、指尖向上为参考方向。出包工具把这五个姿态统一到张手高度 32 纹素的相同比例。

## 本机验证

在仓库根目录执行。需要 CMake、C/C++ 编译器、zlib 和 Python 3。以下命令将手型编译为 HND1，加载小悠与柠小柚两套 RIG2 角色，并用同一套手型测试角色切换。

```sh
python3 -m pip install -r tools/rig2/requirements.txt
B="$PWD/build/stage-check"
cmake -S projects/tianyi_stage/host -B "$B" -DCMAKE_BUILD_TYPE=Release
cmake --build "$B" --target stage_vmd_test -j
python3 tools/rig2/registered_art.py examples/rig2/xiaoyou/manifest.json "$B/xiaoyou.rig2"
python3 tools/rig2/registered_art.py examples/rig2/ningxiaoyou/concert.json "$B/ning.rig2"
python3 tools/rig2/hand_atlas.py examples/rig2-hands/hand.json "$B/hands.bin"
"$B/stage_vmd_test" "$B/xiaoyou.rig2" \
  projects/tianyi_vmd/main "$B/ning.rig2" --expect-mouth --expect-blink \
  --hand-atlas "$B/hands.bin"
```

移除最后的 `--hand-atlas "$B/hands.bin"` 可测试原有的手部渲染。该测试只在终端报告结果。查看[星光花园样片与双角色构建步骤](../rig2/README.md#concert)时，注意演唱会使用下方的专用手型。静态手套、持物或者非人形角色不宜套用这组肤色和姿势。舞台资源构建时给 `projects/tianyi_stage/scripts/pack_assets.py` 增加 `--hand-atlas "$B/hands.bin"`，可与 `--role-rig` 一起使用。默认构建不带手型包。

[星光花园手型](../rig2/ningxiaoyou/palms.json)使用两个可选字段。`mirror` 同时翻转纹理、腕心和指根，默认关闭。`open_height` 指定张手时裁切框顶端到腕心的目标纹理高度，默认 32。打包后的每张贴图不能超过 64 × 64。

## 运行时注入

应用在初始化后调用 `demo_hand_atlas` 并保证缓冲区对齐到 4 字节和长期有效。只在渲染线程的帧间修改手型。舞蹈输入依旧来自 `fingers.bin` 与动作过渡轨。调用后覆盖单只手，传空指针交还给动作轨。

```c
const float peace[5] = {1, 0, 0, 1, 1};
demo_hand_input(0, peace);  // 右手；左手传 1
// 绘制所需帧后恢复
demo_hand_input(0, NULL);
```

每个值表示从拇指到小指的弯曲程度，0 为伸直，1 为完全弯曲。五个值共同选择手型，拇指与食指分别影响网格局部，其他三指分组变形，中指还用于区分指向和 V 字。没有逐指三节骨骼或掌背独立原画。
