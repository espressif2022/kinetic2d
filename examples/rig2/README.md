# RIG2 本地示例

用 `make editor` 启动上位机，在「素材工具 → RIG2 角色导入」中选择项目。需要 Python 的 NumPy、OpenCV 以及带 libvpx-vp9 的 FFmpeg。每个目录的 `manifest.json` 和图集可单独复制，导入后保存会生成新快照。

| 角色 | 输入 | 已验证范围 |
| --- | --- | --- |
| 柠小柚 | 按用户参考图生成的分层图集，8 个朝向映射到 16 槽 | 独立发束、颈领、折肘、转头校正、正面和左右斜面五官 |
| 晴芽 | 从仓库 `characters/qingya` 的原始分层和支点转换 | 单向素材、固定表情，适合检验异体型正面动作，不能还原背面 |

## 命令行回归

在仓库根目录执行，使用新的播放器读取规范化 RIG2。下面的命令不依赖本地歌曲或 `output/` 测试目录。

```sh
cmake -S projects/tianyi_stage/host -B build/stage-check -DCMAKE_BUILD_TYPE=Release
cmake --build build/stage-check --target stage_vmd_test stage_inject
ctest --test-dir build/stage-check --output-on-failure
for role in ningxiaoyou qingya; do
    python3 tools/rig2/registered_art.py "examples/rig2/$role/manifest.json" "build/stage-check/$role.rig2"
done
build/stage-check/stage_vmd_test projects/tianyi_stage/wardrobe/tianyi_live.ems1 projects/tianyi_vmd/main build/stage-check/ningxiaoyou.rig2 --expect-mouth
build/stage-check/stage_vmd_test projects/tianyi_stage/wardrobe/tianyi_live.ems1 projects/tianyi_vmd/main build/stage-check/qingya.rig2
```

固定姿势测试先确认两次静音渲染完整画面一致，再切换开口信号。只有要求口型的样例传 `--expect-mouth`。测试通过不代表完成了硬件帧率、蓝牙和多角度美术验收。

## 洛天依对齐情况

默认舞台加载洛天依的 `tianyi_live.ems1`。在已配置 Mosaico BSP 和 ESP-IDF 的环境中，从仓库根目录执行以下命令可以同时打包柠小柚和[共享手型](../rig2-hands/README.md)。启动后在左上角音乐菜单中切换角色。

```sh
mkdir -p build/stage-roles
python3 tools/rig2/registered_art.py examples/rig2/ningxiaoyou/manifest.json build/stage-roles/ning.rig2
python3 tools/rig2/hand_atlas.py examples/rig2-hands/hand.json build/stage-roles/hands.bin
idf.py -C projects/tianyi_stage -DTIANYI_SECOND_ROLE="$PWD/build/stage-roles/ning.rig2" -DTIANYI_HAND_ATLAS="$PWD/build/stage-roles/hands.bin" build
```

两个选项都会写入 CMake 缓存。恢复默认构建时传入 `-DTIANYI_SECOND_ROLE= -DTIANYI_HAND_ATLAS=`。直接使用打包脚本时，`--role-rig` 单独使用会替换洛天依，加上 `--with-native` 可保留双角色。

| 能力 | 洛天依原生 EMS1 | 规范化 RIG2 |
| --- | --- | --- |
| 播放 | 共享四套舞蹈、待机、触摸、实时人声输入 | 相同 |
| 表情 | 正脸贴片和五元音，保留原生视线、眨眼和触摸 | 按视角标注，柠小柚使用原画局部形变，也支持独立五官图层 |
| 离线歌唱轨 | `update_face` 未消费 SNG1 | 有五官绑定的角色由 `step_mimic` 消费，Host 可选。设备没有自动选歌或匹配控制轨 |
| 肢体 | 原生四向肢体路径及手指动作 | 离线合成上下肢条带，可选折肘和透视保护；可选共享五姿态手型图集 |
| 转头与发束 | 原生头部切片、双马尾物理和舞台修正表 | 视角标称值、相邻图对齐表和可选独立发束 |
| 编辑 | 保留原生工程和 EMS1 构建 | 本页支持清单、调参、试播、导出，不直接转换 EMS1 |

优先让原生嘴型接受歌曲时钟和开口控制，保留洛天依既有五元音和手指资产。映射用同一音频和动作做开关对照，同时验证无轨时与基线逐帧一致。之后再分别评估折肘、前臂透视与侧脸表情，避免直接替换整套角色。
