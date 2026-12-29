# Roster Showcase

`projects/roster_showcase` 是 ESP32-S31 Mosaico 的多角色 EMS1 演示工程，默认以大肥鱼「鲸尾女仆」开场，包含大肥鱼、铃芽、莉莉、Mochi 共 4 个角色。

| 大肥鱼（2.5D 视差 / 换装） | 莉莉（多视角换装与动作） | Mochi（走跑与转身） |
| :---: | :---: | :---: |
| <img src="../../docs/images/motion-dafeiyu.gif" width="210" alt="大肥鱼 2.5D 视差与动作演示"> | <img src="../../docs/images/motion-lili.gif" width="210" alt="莉莉多视角换装与动作演示"> | <img src="../../docs/images/motion-mochi_inspector.gif" width="210" alt="Mochi 走跑与转身演示"> |

## 交互说明

<img src="../../docs/images/roster_showcase_live.png" width="210" align="right" alt="Roster Showcase 实机界面：顶部角色切换与锁定，底部动作卡">

- **切换角色与造型**：点顶部角色栏选人物，多造型角色在同面板进入造型列表；右侧「锁定」循环当前造型；底部动作卡手动切动作。
- **2.5D 视差（触控拖拽 + BMI270 IMU）**：大肥鱼底部动作列表选择「2.5D 视差」进入交互模式。进入时以当前设备姿态为中心，按在脸旁吸引视线，拖向一侧转头、侧倾并抬同侧手臂，拖到额头上方抬起双手；松手后随设备倾斜产生头肩视差。参考实现位于 `main/parallax_follow.h` 与 `main/roster_app.cc`。
- **转身与缩放**：未放大时单指横滑随手转身，松手平滑回正；双指捏合缩放（75%–300%），放大后单指平移，双击恢复默认视角。

<br clear="right">

## 主机验证

在仓库根目录执行：

```sh
cmake -S components/emote_motion -B /tmp/showcase-ems1-host -DEMOTE_MOTION_SANITIZE=ON
cmake --build /tmp/showcase-ems1-host -j
ctest --test-dir /tmp/showcase-ems1-host --output-on-failure

for scene in projects/roster_showcase/assets/*_native.ems1; do
  /tmp/showcase-ems1-host/emote_scene_loader_tests "$scene" || exit 1
done

c++ -std=c++17 -fsanitize=address,undefined -g \
  -Icomponents/emote_motion/include -Icomponents/emote_motion/port/host/include \
  projects/roster_showcase/host/test_turn.cc /tmp/showcase-ems1-host/libemote_motion.a \
  -lm -o /tmp/showcase-ems1-host/test_turn
/tmp/showcase-ems1-host/test_turn projects/roster_showcase/assets/*_native.ems1
```

## 构建与更新

使用 ESP-IDF `7b9cc1ac79f865983f59bb8ff3ff43eb74ff1dbe`（ESP32-S31 preview，`emote_motion` 要求 `idf >= 6.2`）和 `esp-mosaico-vibe` 工作区：

```sh
export MOSAICO_VIBE_ROOT=/path/to/esp-mosaico-vibe
idf.py --preview -C projects/roster_showcase -DMOSAICO_VIBE_ROOT="$MOSAICO_VIBE_ROOT" -B /tmp/roster-build build
```

或使用 `mosaico.py iris system-update --project /path/to/kinetic2d/projects/roster_showcase --device-id <device-id>` 打包更新。

## 资产声明

`assets/` 中的 `dafeiyu_native.ems1`（CC BY-NC-SA 4.0）、`lingya_native.ems1`、`lili_native.ems1` 仅供非商业性技术演示使用，详见根目录 [THIRD_PARTY_NOTICES.md](../../THIRD_PARTY_NOTICES.md)。`mochi_inspector_native.ems1` 为原创示例资产。
