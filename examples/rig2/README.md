# RIG2 本地示例

本目录提供可直接编译、预览并打包进 ESP32-S31 蓝牙双歌姬舞台的规范化 **RIG2** 示例角色。编译前请安装依赖：`python3 -m pip install -r tools/rig2/requirements.txt`。

| 角色 | 输入 | 已验证范围 |
| --- | --- | --- |
| 柠小柚 | 分层 PNG 图集，8 个朝向映射到 16 槽 | 独立发束、颈领、折肘、转头校正、正面和左右斜面五官 |

## 命令行回归

在仓库根目录执行，使用统一播放器读取规范化 RIG2：

```sh
python3 -m pip install -r tools/rig2/requirements.txt
cmake -S projects/tianyi_stage/host -B build/stage-check -DCMAKE_BUILD_TYPE=Release
cmake --build build/stage-check --target stage_vmd_test stage_inject -j
ctest --test-dir build/stage-check --output-on-failure
python3 tools/rig2/registered_art.py examples/rig2/ningxiaoyou/manifest.json build/stage-check/ningxiaoyou.rig2
build/stage-check/stage_vmd_test projects/tianyi_stage/wardrobe/tianyi_live.ems1 projects/tianyi_vmd/main build/stage-check/ningxiaoyou.rig2 --expect-mouth
```

固定姿势测试先确认两次静音渲染完整画面一致，再切换开口信号。只有要求口型的样例传 `--expect-mouth`。测试通过不代表完成了硬件帧率、蓝牙和多角度美术验收。

## 与原生 EMS1（星歌）的对齐情况

默认舞台加载原生 16 视角示例角色「星歌」的 `tianyi_live.ems1`。在已配置 Mosaico BSP 和 ESP-IDF 的环境中，从仓库根目录执行以下命令可以同时打包柠小柚和[共享手型](../rig2-hands/README.md)。启动后在左上角音乐菜单中切换角色。

```sh
mkdir -p build/stage-roles
python3 tools/rig2/registered_art.py examples/rig2/ningxiaoyou/manifest.json build/stage-roles/ning.rig2
python3 tools/rig2/hand_atlas.py examples/rig2-hands/hand.json build/stage-roles/hands.bin
idf.py --preview -C projects/tianyi_stage -DTIANYI_SECOND_ROLE="$PWD/build/stage-roles/ning.rig2" -DTIANYI_HAND_ATLAS="$PWD/build/stage-roles/hands.bin" build
```

两个选项都会写入 CMake 缓存。恢复默认构建时传入 `-DTIANYI_SECOND_ROLE= -DTIANYI_HAND_ATLAS=`。直接使用打包脚本时，`--role-rig` 单独使用会替换星歌，加上 `--with-native` 可保留双角色。

| 能力 | 星歌原生 EMS1 | 规范化 RIG2 |
| --- | --- | --- |
| 播放 | 共享四套舞蹈、待机、触摸、实时人声输入 | 相同 |
| 表情 | 正脸贴片和五元音，保留原生视线、眨眼和触摸 | 按视角标注，柠小柚使用原画局部形变，也支持独立五官图层 |
| 离线歌唱轨 | `update_face` 未消费 SNG1 | 有五官绑定的角色由 `step_mimic` 消费，Host 可选。设备没有自动选歌或匹配控制轨 |
| 肢体 | 原生四向肢体路径及手指动作 | 离线合成上下肢条带，可选折肘和透视保护；可选共享五姿态手型图集 |
| 转头与发束 | 原生头部切片、双马尾物理和舞台修正表 | 视角标称值、相邻图对齐表和可选独立发束 |
| 编辑 | 保留原生工程和 EMS1 构建 | 数据驱动清单 `manifest.json` 离线编译为 `.rig2`，不直接转换 EMS1 |

后续新增角色统一走 `RIG2` 链路；原生 EMS1 路径仅用于保持既有舞台画质兼容，计划后续替换为原创角色。
