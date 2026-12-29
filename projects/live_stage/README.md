# 蓝牙双歌姬舞台（Live Stage · 2.5D 骨骼）

ESP32-S31 Mosaico 的 2.5D 音乐舞蹈舞台工程。内置经典蓝牙 A2DP 音箱链路与实时节拍/人声共振峰分析，由 `projects/tianyi_vmd/main/demo.c` 播放离线 VMD/VRMA 舞蹈与待机动作，在 480 × 480 圆屏上统一以规范化 **RIG2** 角色包驱动小悠与柠小柚实时切换。

蓝牙跟拍模式按拍速、音频能量和能量变化选舞，每 8 或 16 拍选择下一段。两位角色共用六段舞，低强度以 sway 和 starlight 为主，中高强度可以选到 Salsa，高强度还会加入 Shuffle。切换时会比较前后姿势并降低最近用过的舞段权重。

![小悠与柠小柚的 RIG2 舞姿，主机渲染](../../docs/images/live-stage-roles.webp)

[柠小柚「星光花园」](../../examples/rig2/README.md#concert)提供主机演唱会样片和板端组合构建命令。可用 `TIANYI_STAGE_BACKGROUND` 指定 480 × 480 RGB565 的 ZBG1 背景，清空该选项即可恢复默认背景。

## 两个标准角色

[双 RIG2 示例](../../examples/rig2/README.md#双-rig2-舞台)提供小悠和柠小柚「星光花园」的分层图集、重编及切换验证命令。默认主角色由 `examples/rig2/xiaoyou/manifest.json` 编译打包，配置 `TIANYI_PRIMARY_ROLE` 可替换主角色，配置 `TIANYI_SECOND_ROLE` 增加第二位角色。

## 主机回归验证

从 `kinetic2d` 根目录执行。编译 `RIG2` 与共享手型 `HND1` 需要安装 `tools/rig2/requirements.txt`（NumPy 与 OpenCV）：

```sh
python3 -m pip install -r tools/rig2/requirements.txt
cmake -S projects/live_stage/host -B build/stage-check -DCMAKE_BUILD_TYPE=Release
cmake --build build/stage-check --target stage_vmd_test stage_concert lcd_frame_test showcase_playback_test -j
ctest --test-dir build/stage-check --output-on-failure
python3 tools/rig2/registered_art.py examples/rig2/xiaoyou/manifest.json build/stage-check/xiaoyou.rig2
python3 tools/rig2/registered_art.py examples/rig2/ningxiaoyou/concert.json build/stage-check/ning.rig2
python3 tools/rig2/hand_atlas.py examples/rig2-hands/hand.json build/stage-check/hands.bin
build/stage-check/stage_vmd_test \
  build/stage-check/xiaoyou.rig2 \
  projects/tianyi_vmd/main \
  build/stage-check/ning.rig2 --expect-mouth --expect-blink \
  --hand-atlas build/stage-check/hands.bin
```

## 构建 ESP32-S31 固件

打包需要 Linux 主机的 CMake、C/C++ 编译器和 zlib 开发包。脚本自动构建当前源码的原生加载探针，检查主角、可选副角、手型及动作数据后再替换资源包。默认角色输入为规范化 RIG2 或清单（未指定 `TIANYI_PRIMARY_ROLE` 时默认编译打包小悠 `examples/rig2/xiaoyou/manifest.json`）。旧 RIG1 仅可通过脚本显式传入 `--allow-rig1 --role-rig` 单独打包，不能用于双 RIG2。此检查针对本次构建的播放器，不证明旧固件或设备内存可用。

先加载 ESP-IDF 6.2 环境（实测提交 `7b9cc1ac79f865983f59bb8ff3ff43eb74ff1dbe`）并设置 `MOSAICO_VIBE_ROOT`：

```sh
export MOSAICO_VIBE_ROOT=/path/to/esp-mosaico-vibe

python -m pip install -r tools/rig2/requirements.txt

# 仅打包默认主角色（小悠 RIG2）
idf.py --preview -C projects/live_stage build

# 同时打包柠小柚（RIG2）与共享五姿态手型（HND1），上板后在左上角菜单切换角色
idf.py --preview -C projects/live_stage \
  -DTIANYI_SECOND_ROLE="$PWD/build/stage-check/ning.rig2" \
  -DTIANYI_HAND_ATLAS="$PWD/build/stage-check/hands.bin" \
  build
```

恢复默认单角色构建时清空 CMake 缓存项即可：`-DTIANYI_PRIMARY_ROLE= -DTIANYI_SECOND_ROLE= -DTIANYI_HAND_ATLAS=`。

通过 ESP-Iris 更新整包（含应用、分区表与 `assets.bin`）：

```sh
cd "$MOSAICO_VIBE_ROOT"
python3 mosaico.py iris system-update \
  --project /path/to/kinetic2d/projects/live_stage \
  --device-id "$DEVICE_ID"
```

更多 RIG2 分层规范与示例请参考 [examples/rig2/README.md](../../examples/rig2/README.md)、[examples/rig2-hands/README.md](../../examples/rig2-hands/README.md) 与 [tools/rig2/registered_art.md](../../tools/rig2/registered_art.md)。角色与舞台演示资产仅用于非商业技术演示，详见 [THIRD_PARTY_NOTICES.md](../../THIRD_PARTY_NOTICES.md)。

### 主机资源验证

设备构建在写入 assets.bin 前会用本机 CMake、原生 C/C++ 编译器和 zlib 开发库构建并运行加载探针。请在构建机上安装这些依赖（Debian 或 Ubuntu 可安装 build-essential、cmake、zlib1g-dev）。探针使用独立的 build/stage-pack-check-native 目录，清理交叉工具链变量后运行。验证失败时保留已有资源包。

### 蓝牙自动选舞

蓝牙播放时根据估计 BPM、近一拍的能量和约十二拍的能量基线选择舞段。轻缓时在 sway 和 starlight 间选取，常规段加入 groove，快节奏或能量上升时优先使用 groove 和 spark。每段为 8 或 16 拍，长段在第 8 拍检查强度变化，切换时考虑动作衔接，避免连续重复同一舞库。

点击切舞会立即选择下一舞库，8 拍后自动选舞继续。曲名更新不打断动作。蓝牙持续传输静音约 1.5 秒后回到待机，有声后重新起舞。桌面陪伴模式仍保持待机。该逻辑基于音频特征，不识别歌曲流派或歌词。
