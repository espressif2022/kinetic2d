# 小智语音数字人 · 大肥鱼 (Xiaozhi Dafeiyu)

运行在 **ESP-Mosaico（ESP32-S31）** 上的桌面语音助手。三位数字人支持语音问答、实时口型和触控互动。

## 首次使用

1. 打开主屏右上角的齿轮，进入 **Wi-Fi 网络**，选择热点并按提示输入密码。如果开机已显示配网提示，也可跟随该提示操作。
2. 如果设备显示「激活设备」，在小智账号里添加设备，输入板上显示的激活码。等设备回到「待命」后即可开始对话。 [小智 AI](https://xiaozhi.me/)
3. **点按顶部实体 AI 键**，等屏幕显示「聆听中」再说话。也可以说「你好小智」或长按主屏约一秒开启聆听。语音问答需要设备联网。

## 操作指南

- **角色互动**　轻点角色回正并播放动作；左右拖动或点选左右地面可让角色转身并跟手走动，松手停驻后回正，静置 5 秒自动转身走回居中位置。
- **画面缩放**　双指捏合或张开调整大小。缩放后双击主屏可恢复默认大小。
- **切换角色**　打开右上角齿轮，进入 **切换角色**，点选角色并等待加载完成。
- **切换 Wi-Fi**　打开右上角齿轮，进入 **Wi-Fi 网络**，点选要连接的热点，等连接成功。
- **板上查阅**　右上角齿轮 → **操作指南**。指南末尾可直达角色和 Wi-Fi 菜单。

## 角色展示

默认使用大肥鱼。设备记住上次选中的角色，并分别保存铃芽和莉莉的装束。

- **大肥鱼** · 鲸尾女仆
- **铃芽** · 在主屏点 **换装**，可以切换 00「铃兰庭院」和 01「花房背带裙」。两套共用头部和正面动作，各自提供转身与左右走跑素材。
- **莉莉** · 晨光少女

---

## 核心特性

- **动作与表情**　共享 18 项动作和表情，包括挥手、鞠躬、踏步和欢呼。切换角色后回到正面待机。
- **实时渲染**　480×480 圆角方屏，支持 360° 转身过渡与分件关节侧走。使用 PSRAM 双缓冲和 QSPI DMA。
- **语音联动**　支持「你好小智 / Hi,莉莉」离线唤醒。播报时音频带动正面口型，会话情绪可触发表情，MCP 可控制角色动作、缩放和局部姿态。
- **设备设置**　支持音量和亮度调节。可通过 ESP-Iris 返回 Vibe Mode 或更新固件。

---

## 硬件与运行说明

- **目标硬件**：ESP-Mosaico (ESP32-S31, 16 MB Flash, PSRAM, 480×480 CO5300 QSPI LCD, CST9220 Touch, ES8311 Audio Codec)

---

## 开源协议与素材版权署名

- **代码集成与引擎部分**：基于 `xiaozhi-esp32`（MIT）与 `kinetic2d` / `emote_motion`（Apache-2.0）构建。
- **角色形象与绑定资产（「大肥鱼 / 溟月」）**：
  - 原创角色「溟月」版权归 B 站 UP 主 **「上善无形」** 所有，矢量部件与社区二创绑定参考 **ZipZipPipe** 公开作品。
  - 角色美术及二创资产遵循 **CC BY-NC-SA 4.0（署名-非商业性使用-相同方式共享 4.0 国际）** 协议。
- **铃芽**：角色素材随本演示工程分发，仅作非商业性技术演示使用。
- 本 Mosaico Idea 工程仅作为非商业性开源技术演示与交流使用；任何二次分发或衍生作品须保留上述原作者署名并继续以相同方式共享，不得用于商业用途。

## S31 动画资源与帧开销

当前产品衣柜从 [catalog.json](assets/wardrobe/catalog.json) 读取 EMS1 包及各造型号：

- `dafeiyu_native.ems1`（鲸尾女仆，22 视角）
- `lingya_native.ems1`（铃兰庭院 / 花房背带裙，22 视角）
- `lili_native.ems1`（白衫牛仔裙及多套换装，16 视角；为适配 `0x970000` 的 `assets` 分区容量，请勿直接用 `projects/roster_showcase/assets/lili_native.ems1` 覆盖）

`assets/wardrobe/` 下的所有非隐藏文件都会在构建时自动打入 `generated_assets.bin`，请勿在其中存放未启用的实验文件。旧布局设备首次升级时须一起更新分区表、应用和资源镜像，写入地址以本次构建的 `flash_args` 为准。

> 如需将自定义单张正面立绘快速制作并接入小智衣柜，请使用根目录 [`tools/quick_face/`](../../tools/quick_face/README.md) 与 `tools/quick_face/register_avatar.py --target xiaozhi_dafeiyu`；如需从矢量 SVG 自制多视角场景并编译为 `.ems1`，请参考根目录 `examples/host-avatar-scene/` 与 `tools/compile_scene.py`。

## 构建说明

- **依赖环境**：ESP-IDF `7b9cc1ac79f865983f59bb8ff3ff43eb74ff1dbe`（ESP32-S31 preview，`emote_motion` 声明 `idf >= 6.2`）及 `esp-mosaico-vibe` 工作区。

在 Kinetic2D 仓库根目录执行以下命令。请使用 Git 克隆，GitHub 源码压缩包不包含子模块版本信息。

```sh
export MOSAICO_VIBE_ROOT=/path/to/esp-mosaico-vibe
./projects/xiaozhi_dafeiyu/build.sh
```

首次构建会自动初始化 `third_party/xiaozhi-esp32`。也可以提前执行
`git submodule update --init -- third_party/xiaozhi-esp32`。
构建脚本调用 ESP-IDF，默认目标为 ESP32-S31，语言为中文。固件、资源和
`flash_args` 位于 `projects/xiaozhi_dafeiyu/build/`。

### 维护上游与本地改动

- 上游固定在 [78/xiaozhi-esp32 的 9f0dafb](https://github.com/78/xiaozhi-esp32/commit/9f0dafb2b802bcefcda95ade15c1da41d1f91e27)。该主线提交与首次导入前的 `4452bb5` 拥有相同的源码树。实际构建以主仓库 Git 索引中的子模块提交为准。
- `patches/` 保存对上游已有文件的改动。四组补丁分别覆盖构建、角色接入、音频与协议、资源打包。每组直接基于同一上游提交生成，修改的文件互不重叠。
- `overlay/` 仅保存新增文件。原 Wi-Fi 组件补丁位于 `overlay/patches/`，由 CMake 在配置阶段应用到组件副本。角色资源保留在 `assets/wardrobe/`。
- 升级时先检出并暂存新的子模块提交，重新生成受影响的补丁，然后运行下列检查和完整构建。若 IDF 重新解析依赖，请核对生成目录内的 `dependencies.lock` 并将所需变更同步回来。

```sh
python3 projects/xiaozhi_dafeiyu/prepare.py
python3 -m unittest discover -s projects/.xiaozhi_dafeiyu/scripts/tests -p test_build_default_assets.py
```

`prepare.py` 在临时目录导出上游提交，运行 `git apply --check`、应用补丁并复制新增文件。
生成目录 `projects/.xiaozhi_dafeiyu/` 每次重建，仅保留依赖缓存与本地 `sdkconfig`。
请在补丁和 overlay 中维护代码，直接编辑生成目录会丢失改动。子模块中的未提交修改不参与构建。

`MOTION_RIG_DIRTY_ROWS` 默认关闭。设为 `ON` 后，用 460,800 字节 PSRAM 保存上一张成功提交的 480×480 RGB565 图像，仅向 presenter 复制变化行覆盖的矩形，静止帧跳过提交。TE 面板传输仍按整帧进行。动作时钟按实际经过的时间推进，包括低功耗刷新间隔。

如需给角色增加 **拖动 + BMI270 IMU 2.5D 视差**，请参考 `projects/roster_showcase/main/parallax_follow.h` 与 `projects/roster_showcase/main/roster_app.cc` 中的实现，直接驱动 `Ems1Avatar` 所封装的 `em_scene_player_set_tilt()`、`look_x`/`look_y` 与 `parallax_x`/`parallax_y`。
