# Quick Face Showcase

ESP32-S31 Mosaico 的独立胸像轮播工程。使用本目录的十个 EMS1 和内置字体，在 480 × 480 圆屏展示呼吸、侧摆、眨眼与说话。板端直接加载已编译的资源，无需下载 MediaPipe、小智子模块或其他演示工程的素材。

![十个角色的实机画面](preview.png)

## 播放与操作

- 按 [catalog.json](assets/catalog.json) 顺序从 01 莓桃播放到 10 珊瑚，再回到 01。每人依次展示待机、说话（两轮模拟口型，无音频和语音服务）、开心、星星眼、害羞、惊讶、生气与委屈 8 种表情动作。
- 点顶部角色名可选人。左上角锁定当前角色，再点一次解除。右上角隐藏界面，底部箭头切换动作。放大或打开菜单会暂停自动换人。
- 点底部动作名称选择 2.5D 视差。返回动作列表选择待机或说话即可恢复轮播。
- 07 榛果在屏幕上显示为 Hazel，以适配板载字库。

## 构建

从 kinetic2d 根目录执行。先加载 ESP-IDF 6.2 环境，实测提交为 7b9cc1ac79f865983f59bb8ff3ff43eb74ff1dbe。板级依赖位于 esp-mosaico-vibe 的 submodule 目录。

```sh
export MOSAICO_VIBE_ROOT=/path/to/esp-mosaico-vibe
P="$PWD/projects/quick_face_showcase"
idf.py --preview -C "$P" build
```

要通过 ESP-Iris 安装，请先将 DEVICE_ID 设为目标设备 ID，再在已配置的 Mosaico 工作区使用以下命令。它会构建并更新应用、分区表及资源，替换当前应用。设备项目名为 quick_face_showcase。若原应用为小智，切换项目时尤其需要完整更新包，因为资源的起始地址不同。

```sh
cd "$MOSAICO_VIBE_ROOT"
python3 mosaico.py iris system-update --project "$P" --device-id "$DEVICE_ID"
```

## 替换角色

原图为本次生成的十张原创胸像。每张图的眼框、嘴线和律动参数都经过人工校准。把新 EMS1 放进 assets，复制一个角色条目并更新 avatar_id、name 和 scene_file。单视角无皮肤模型的 scene_skin 使用空字符串。默认轮播使用 idle 和 speak 两个动作，编译时只打包目录清单中列出的模型。标准验证命令在仓库根目录运行。

```sh
python3 tools/avatar_ems1_gate.py --mode portrait projects/quick_face_showcase/assets/*.ems1
```

此工程从 Roster Showcase 的板级显示、触摸与选角实现派生，独立维护入口、资源和构建配置。只与其他项目共用仓库的 emote_motion 引擎和外部板级依赖。
