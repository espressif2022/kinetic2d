# RIG2 本地示例

本目录提供可直接编译、预览并打包进 ESP32-S31 蓝牙双歌姬舞台的规范化 **RIG2** 示例角色。编译前请安装依赖：`python3 -m pip install -r tools/rig2/requirements.txt`。

<a id="concert"></a>
## 柠小柚 · 星光花园

[演唱会模型](ningxiaoyou/concert.json)和[专用手型](ningxiaoyou/palms.json)使用标准 RIG2 和 HND1。双臂抬起时，腰侧薄翼展开，裙摆外沿随之抬起。转到侧面或放下手臂时薄翼收回。下图由舞台播放器在 480 × 480 画布上渲染。

![柠小柚闭眼轻唱、张开双臂和挥手的舞台实帧](../../docs/images/ningxiaoyou-concert.png)

从仓库根目录执行。需要 CMake、C/C++ 编译器、zlib、Python 3 和带 libx264 的 FFmpeg。

```sh
B="$PWD/build/stage-garden"
python3 -m pip install -r tools/rig2/requirements.txt
cmake -S projects/tianyi_stage/host -B "$B" -DCMAKE_BUILD_TYPE=Release
cmake --build "$B" --target stage_concert stage_vmd_test -j
python3 examples/rig2/ningxiaoyou/concert.py "$B/show" --player "$B/stage_concert"
```

[编排脚本](ningxiaoyou/concert.py)生成 12 秒的骨骼动作、独立的 SNG1 表情轨和镜头控制。播放器直接输出 RGB565 帧。两个视频都无声，每秒 30 帧。`concert.mp4` 包含推近和拉远，`full.mp4` 使用同一段动作和固定全身镜头。

不传 `--player` 时只生成资源。下列命令将柠小柚作为主角色，小悠作为副角色，使用彩虹背景和共享手型。设备保留蓝牙实时编舞和全身镜头。主机样片的动作、口型轨和镜头不写进设备。

```sh
python3 tools/rig2/registered_art.py examples/rig2/xiaoyou/manifest.json "$B/xiaoyou.rig2"
"$B/stage_vmd_test" "$B/xiaoyou.rig2" projects/tianyi_vmd/main "$B/show/concert.rig2" \
  --hand-atlas "$B/show/palms.bin" --expect-mouth --expect-blink
# 已加载 ESP-IDF 6.2 和 Mosaico 环境
idf.py --preview -C projects/tianyi_stage -B "$B/device" \
  -DTIANYI_PRIMARY_ROLE="$B/show/concert.rig2" \
  -DTIANYI_SECOND_ROLE="$B/xiaoyou.rig2" \
  -DTIANYI_HAND_ATLAS="$B/show/palms.bin" \
  -DTIANYI_STAGE_BACKGROUND="$B/show/garden.bg" build
```

## 双 RIG2 舞台

两套角色共用舞台、四组舞蹈、待机动作和 HND1 手型。左侧是小悠，右侧是柠小柚「星光花园」。下图为主机端渲染，设备一次显示一位，可在菜单切换。

![小悠和柠小柚的标准模型](standard-pair.png)

| 角色 | 可编辑输入 | 视角与素材 |
| --- | --- | --- |
| 小悠 | [xiaoyou/manifest.json](xiaoyou/manifest.json) | 16 个头部朝向和 4 组身体、四肢，分离双马尾与裙摆。雾紫双马尾、琥珀色瞳孔、银色星扣与蓝白水手服 |
| 柠小柚 · 星光花园 | [ningxiaoyou/concert.json](ningxiaoyou/concert.json) | 8 个朝向映射到 16 槽，双倍分辨率头图与服装图集、分视角表情、独立前后发束与腰侧薄翼 |

柠小柚的新版模型需配套更新播放器和资源分区。头图标注和兼容性见[五官与音频预览](../../tools/rig2/registered_art.md#rig2-局部五官与音频预览)。

从仓库根目录运行。编译器默认启用严格检查。角色包只保存角色数据，动作文件和手型由舞台统一加载。

```sh
python3 -m pip install -r tools/rig2/requirements.txt
B="$PWD/build/stage-pair"
cmake -S projects/tianyi_stage/host -B "$B" -DCMAKE_BUILD_TYPE=Release
cmake --build "$B" --target stage_vmd_test stage_concert -j
ctest --test-dir "$B" --output-on-failure
python3 tools/rig2/registered_art.py examples/rig2/xiaoyou/manifest.json "$B/xiaoyou.rig2"
python3 tools/rig2/registered_art.py examples/rig2/ningxiaoyou/concert.json "$B/concert.rig2"
python3 tools/rig2/hand_atlas.py examples/rig2/ningxiaoyou/palms.json "$B/palms.bin"
"$B/stage_vmd_test" "$B/xiaoyou.rig2" projects/tianyi_vmd/main "$B/concert.rig2" --expect-mouth --expect-blink --hand-atlas "$B/palms.bin"
```

加载 ESP-IDF 6.2，设置 MOSAICO_VIBE_ROOT，保持上面的 B 变量不变。以下命令仅构建固件（未指定 `TIANYI_PRIMARY_ROLE` 时默认编译打包小悠 `examples/rig2/xiaoyou/manifest.json`）：

```sh
idf.py --preview -C projects/tianyi_stage -B "$B/device" \
  -DTIANYI_PRIMARY_ROLE="$B/xiaoyou.rig2" \
  -DTIANYI_SECOND_ROLE="$B/concert.rig2" \
  -DTIANYI_HAND_ATLAS="$B/palms.bin" build
```

打包器的对应参数是 `--primary-rig`、`--role-rig` 与 `--hand-atlas`。主副模型统一使用预烘焙的 **RIG2**。两个模型在切换时复用已解压的贴图和各自的表情缓冲。更换模型后要重新生成并更新资源分区。

恢复默认单角色构建（仅小悠 RIG2）时清空 CMake 缓存项即可：`-DTIANYI_PRIMARY_ROLE= -DTIANYI_SECOND_ROLE= -DTIANYI_HAND_ATLAS= -DTIANYI_STAGE_BACKGROUND=`。固定姿势测试先确认两次静音渲染完整画面一致，再切换开口或闭眼信号；测试通过不代表完成了硬件帧率、蓝牙和多角度美术验收。

小悠当前的侧背发束有部分来自合成层拆分，斜角仍可能有细微接缝。只有标注了局部五官的朝向才驱动对应区域。可编辑源以本目录图集和清单为准，所有舞台角色统一走 `RIG2` 链路。
