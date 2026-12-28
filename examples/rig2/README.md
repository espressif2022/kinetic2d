# RIG2 本地示例

本目录提供可直接编译、预览并打包进 ESP32-S31 蓝牙双歌姬舞台的规范化 **RIG2** 示例角色。编译前请安装依赖：`python3 -m pip install -r tools/rig2/requirements.txt`。

<a id="concert"></a>
## 柠小柚 · 星光花园

[演唱会模型](ningxiaoyou/concert.json)和[专用手型](ningxiaoyou/palms.json)使用标准 RIG2 和 HND1。双臂抬起时，腰侧薄翼展开，裙摆外沿随之抬起。转到侧面或放下手臂时薄翼收回。原版和柠檬花裙保留各自的清单。下图由舞台播放器在 480 × 480 画布上渲染。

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

两套角色共用舞台、四组舞蹈、待机动作和 HND1 手型。左侧是小悠，右侧是柠小柚的柠檬花裙。下图为主机端渲染，设备一次显示一位，可在菜单切换。

![小悠和柠小柚的标准模型](standard-pair.png)

| 角色 | 可编辑输入 | 视角与素材 |
| --- | --- | --- |
| 小悠 | [xiaoyou/manifest.json](xiaoyou/manifest.json) | 16 个头部朝向和 4 组身体、四肢，分离双马尾与裙摆。雾紫双马尾、琥珀色瞳孔和银色星扣，沿用原有骨架和蓝白水手服 |
| 柠小柚 · 柠檬花 | [ningxiaoyou/citrus.json](ningxiaoyou/citrus.json) | 原有 8 个朝向映射到 16 槽。两套造型共用双倍分辨率头图、分视角表情和独立发束 |
| 柠小柚 · 原版 | [ningxiaoyou/manifest.json](ningxiaoyou/manifest.json) | 保留原版衣裙和四肢，使用与柠檬花造型相同的新头图 |

柠小柚的新版模型需配套更新播放器和资源分区。头图标注和兼容性见[五官与音频预览](../../tools/rig2/registered_art.md#rig2-局部五官与音频预览)。

从仓库根目录运行。编译器默认启用严格检查。角色包只保存角色数据，动作文件和手型由舞台统一加载。

```sh
python3 -m pip install -r tools/rig2/requirements.txt
B="$PWD/build/stage-pair"
cmake -S projects/tianyi_stage/host -B "$B" -DCMAKE_BUILD_TYPE=Release
cmake --build "$B" --target stage_vmd_test stage_inject -j
ctest --test-dir "$B" --output-on-failure
python3 tools/rig2/registered_art.py examples/rig2/xiaoyou/manifest.json "$B/xiaoyou.rig2"
python3 tools/rig2/registered_art.py examples/rig2/ningxiaoyou/citrus.json "$B/citrus.rig2"
python3 tools/rig2/hand_atlas.py examples/rig2-hands/hand.json "$B/hands.bin"
"$B/stage_vmd_test" "$B/xiaoyou.rig2" projects/tianyi_vmd/main "$B/citrus.rig2" --expect-mouth --expect-blink --hand-atlas "$B/hands.bin"
```

加载 ESP-IDF 6.2，设置 MOSAICO_VIBE_ROOT，保持上面的 B 变量不变。以下命令仅构建固件。

```sh
idf.py --preview -C projects/tianyi_stage -B "$B/device" \
  -DTIANYI_PRIMARY_ROLE="$B/xiaoyou.rig2" \
  -DTIANYI_SECOND_ROLE="$B/citrus.rig2" \
  -DTIANYI_HAND_ATLAS="$B/hands.bin" build
```

打包器的对应参数是 `--primary-rig`、`--role-rig` 与 `--hand-atlas`。主副模型都要使用预烘焙的 RIG2。两个模型在切换时复用已解压的贴图和各自的表情缓冲。更换模型后要重新生成并更新资源分区。

小悠当前的侧背发束有部分来自合成层拆分，斜角仍可能有细微接缝。只有标注了局部五官的朝向才驱动对应区域。旧版 EMS1 的五元音贴片、独立麦克风及其动作校正逻辑保留在原生路径。可编辑源以本目录图集和清单为准，不需要从 EMS1 重新提取素材。

## 兼容模式 · EMS1 和原版柠小柚

在仓库根目录执行，使用统一播放器读取规范化 RIG2：

```sh
python3 -m pip install -r tools/rig2/requirements.txt
cmake -S projects/tianyi_stage/host -B build/stage-check -DCMAKE_BUILD_TYPE=Release
cmake --build build/stage-check --target stage_vmd_test stage_inject -j
ctest --test-dir build/stage-check --output-on-failure
python3 tools/rig2/registered_art.py examples/rig2/ningxiaoyou/manifest.json build/stage-check/ningxiaoyou.rig2
build/stage-check/stage_vmd_test projects/tianyi_stage/wardrobe/tianyi_live.ems1 projects/tianyi_vmd/main build/stage-check/ningxiaoyou.rig2 --expect-mouth --expect-blink
```

固定姿势测试先确认两次静音渲染完整画面一致，再切换开口信号。只有要求口型的样例传 `--expect-mouth --expect-blink`。测试通过不代表完成了硬件帧率、蓝牙和多角度美术验收。

## 与原生 EMS1（小悠）的对齐情况

默认舞台加载原生 16 视角示例角色「小悠」的 `tianyi_live.ems1`。在已配置 Mosaico BSP 和 ESP-IDF 的环境中，从仓库根目录执行以下命令可以同时打包柠小柚和[共享手型](../rig2-hands/README.md)。启动后在左上角音乐菜单中切换角色。

```sh
mkdir -p build/stage-roles
python3 tools/rig2/registered_art.py examples/rig2/ningxiaoyou/manifest.json build/stage-roles/ning.rig2
python3 tools/rig2/hand_atlas.py examples/rig2-hands/hand.json build/stage-roles/hands.bin
idf.py --preview -C projects/tianyi_stage -DTIANYI_SECOND_ROLE="$PWD/build/stage-roles/ning.rig2" -DTIANYI_HAND_ATLAS="$PWD/build/stage-roles/hands.bin" build
```

以上选项都会写入 CMake 缓存。恢复默认构建时传入 `-DTIANYI_PRIMARY_ROLE= -DTIANYI_SECOND_ROLE= -DTIANYI_HAND_ATLAS= -DTIANYI_STAGE_BACKGROUND=`。直接使用打包脚本时，`--role-rig` 单独使用会替换小悠，加上 `--with-native` 可保留双角色。

| 能力 | 小悠原生 EMS1 | 规范化 RIG2 |
| --- | --- | --- |
| 播放 | 共享四套舞蹈、待机、触摸、实时人声输入 | 相同 |
| 表情 | 正脸贴片和五元音，保留原生视线、眨眼和触摸 | 按视角驱动。柠小柚的闭眼和微笑使用独立原画，侧面闭嘴会同步改变嘴唇轮廓 |
| 离线歌唱轨 | `update_face` 未消费 SNG1 | 有五官绑定的角色由 `step_mimic` 消费，Host 可选。设备没有自动选歌或匹配控制轨 |
| 肢体 | 原生四向肢体路径及手指动作 | 离线合成上下肢条带，可选折肘和透视保护；可选共享五姿态手型图集 |
| 转头与发束 | 原生头部切片、双马尾物理和舞台修正表 | 视角标称值、相邻图对齐表和可选独立发束 |
| 编辑 | 保留原生工程和 EMS1 构建 | 数据驱动清单 `manifest.json` 离线编译为 `.rig2`，不直接转换 EMS1 |

后续新增角色统一走 `RIG2` 链路；原生 EMS1 路径仅用于保持既有舞台画质兼容，计划后续替换为原创角色。
