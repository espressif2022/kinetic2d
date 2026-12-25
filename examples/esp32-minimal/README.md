# 从 EMS1 到 RGB565 · Minimal ESP32 player

[English](#english) · [主程序](main/main.c) · [播放与绘制](main/portrait.c)

<img src="../../docs/images/minimal.png" alt="栗禾的主机 RGB565 输出" align="right" width="200">

这个例子从 Flash 读取[栗禾胸像](../../projects/quick_face_showcase/assets/bust02.ems1)，播放 `speak` 动作，使用模拟音量驱动口型。只依赖 ESP-IDF 与仓库里的 `emote_motion`。不需要 Python 制作工具、LVGL、Mosaico BSP、外部资源分区或小智子模块。

**默认没有接屏，也没有声音。** 板端每 30 帧输出一次像素采样值。右图为同一份绘制代码在电脑上生成的画面。若要直接运行带触摸和屏幕的 Mosaico 应用，请用 [Quick Face Showcase](../../projects/quick_face_showcase/README.md)。

<br clear="right">

## 在电脑上查看

在仓库根目录使用 CMake 和 C11 编译器运行以下命令。

```sh
cmake -S examples/esp32-minimal/host -B build/mini
cmake --build build/mini -j
ctest --test-dir build/mini --output-on-failure
```

打开 `build/mini/portrait.ppm`。测试用相同的时间步分别绘制音量 0 和 1，检查 RGB565 输出发生变化，保存张嘴帧。也可以把自己的 Quick Face 模型传给 `build/mini/preview my.ems1 build/mini/my.ppm`。

## 交叉编译

使用 ESP-IDF 6.2，在已加载 IDF 环境的 shell 中执行。示例默认使用 ESP32-S3 八线 PSRAM 配置，按实际模组选用正确的 PSRAM 模式。

```sh
P=examples/esp32-minimal
idf.py -C "$P" set-target esp32s3
idf.py -C "$P" build
```

ESP32-S31 预览目标使用 `idf.py --preview -C "$P" set-target esp32s31` 和 `idf.py --preview -C "$P" build`。切换目标会重新生成 sdkconfig。该示例使用 ESP-IDF 默认分区布局，**不能当作 Mosaico 的 Iris 更新包**。

## 接入自己的屏幕

1. `portrait_open` 打开模型并创建画布、播放器。字节存储需保持有效直到 `portrait_close`。播放器使用静态存储，避免占用任务栈。
2. `portrait_draw` 接受正的时间步长（秒）和 0 到 1 的音量，推进动作、提交姿态、绘制一帧。整帧缓冲占用 480 × 480 × 2 = 460,800 字节，另需解码纹理和引擎工作区。
3. 替换 `present_rgb565`，传输主机字节序的 RGB565 数据。按面板要求处理字节序。单缓冲模式下，DMA 完成前不要复用这块内存；若控制器无法直接从 PSRAM 读数据，使用支持 DMA 的行缓冲。
4. 更换模型时，使用 `idf.py -C "$P" -DKINETIC2D_AVATAR="$PWD/my.ems1" build`。模型必须有正面视图与 `speak` 动作。普通 SVG 场景可以在 `portrait.c` 改为选择它实际包含的动作。

<a id="english"></a>
## English

The example embeds Lihe in flash and plays the `speak` clip with a simulated audio level. The ESP-IDF app logs a pixel sample every 30 frames. It does not initialize a display or play sound. For a ready-to-run Mosaico UI, use [Quick Face Showcase](../../projects/quick_face_showcase/README.md).

Run the three CMake commands above from the repo root to generate `build/mini/portrait.ppm` on a desktop. The test renders the same instant twice and checks that changing the talk level changes the pixels.

For hardware, use the ESP-IDF 6.2 commands above with a PSRAM-equipped board. The S3 defaults assume octal PSRAM. For S31 use `--preview` and target `esp32s31`. This is a generic IDF partition layout, not an Iris update for a Mosaico device.

- [main.c](main/main.c) owns time, a 450 KiB PSRAM buffer and the display callback. Replace `present_rgb565` with your panel driver. Check byte order and wait for DMA completion before reusing the buffer.
- [portrait.c](main/portrait.c) opens the front view, selects a clip and draws to native-endian RGB565. Keep the model bytes alive until the player is closed. Budget additional RAM for decoded textures and the player.
- Override `KINETIC2D_AVATAR` with the absolute path of another portrait containing a front view and a `speak` clip. The model is embedded at build time.

## 构建记录 / Build measurements

ESP-IDF `7b9cc1ac79f865983f59bb8ff3ff43eb74ff1dbe`，默认栗禾模型，ESP-IDF 的 `esp_idf_size` 链接映射统计。

| Target | App .bin | DIRAM | .bss | .data |
| --- | ---: | ---: | ---: | ---: |
| ESP32-S3 | 456,816 B | 134,119 B | 73,400 B | 12,692 B |
| ESP32-S31 | 471,040 B | 154,055 B | 77,360 B | 12,177 B |

DIRAM 包括链接到该区域的代码和数据，表中的 .bss 和 .data 已包含在 DIRAM 内。链接报告不计算运行时的堆、纹理解码或 460,800 字节帧缓冲。以上是交叉编译结果，未测最小可用内存或目标板帧率。

These are cross-build results. DIRAM includes code and data placed in that region, including the listed .bss and .data. Runtime heap use, decoded textures and the 460,800-byte framebuffer are additional. The table does not establish minimum RAM or on-device FPS.
