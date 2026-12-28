# 舞台 Host 节拍回归

在仓库根目录运行以下命令。需要 CMake、C 编译器和仓库内的默认舞台 EMS1 包。

```sh
cmake -S projects/tianyi_stage/host -B /tmp/tianyi-host -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/tianyi-host -j 4
ctest --test-dir /tmp/tianyi-host -R '^stage_inject$' -V
TRACE=1 /tmp/tianyi-host/stage_inject projects/tianyi_stage/wardrobe/tianyi_live.ems1
```

测试注入 48 kHz 双声道合成底音和鼓点，每 10 ms 更新节拍，每 40 ms 调用舞台编舞与 EMS1 播放器。每档速度先播放 32 拍弱段，再播放 64 拍强段，最后静音 3 秒。跳过最初 16 拍的锁定期，按最近的预期拍点统计 80 拍的计数和平均绝对时间差。换动作时核对真实片段索引，并计算相对于最近四拍小节边界的最大偏差。额外测试连续变速、短暂休止、静音后重启及手动大招收尾。

测试默认第一拍为小节起点。能量阈值用于选择编排，无法识别歌词或真实歌曲的主副歌。测试不包含蓝牙传输、扬声器输出、屏幕绘制及动作内部关键姿态的时间误差。

## 角色巡台

巡台专项直接给定 80、120、145、160 BPM 的节拍时钟，分别以 20 和 40 ms 帧间隔推进并渲染真实 EMS1。8 拍编排每侧走 4 步，12 拍编排每侧走 3 步。测试检查每个支撑区间内鞋网格中心的横向和竖向极差、另一脚是否抬起，以及进入该区间的首帧与目标拍点之间的偏差。这里的拍点偏差不包含蓝牙、节拍识别和屏幕刷新延迟。

巡台时段和位移取自 `looks/tianyi-live/dance/choreograph.py` 的 `build_side_stage_cruise`。改动该片段时同步核对 `main/stage_cruise.h`。手动拖转保持作者原轨迹。

### 本机互动舞台

从 projects/tianyi_stage 目录运行，需要 Python 3、CMake、libpng 和 libjpeg 开发库。

```sh
cmake -S host -B /tmp/tianyi-studio -DCMAKE_BUILD_TYPE=Release -DTIANYI_STUDIO=ON
cmake --build /tmp/tianyi-studio -j6
python3 host/studio.py
```

打开 http://127.0.0.1:18967/ ，点击开节拍播放 120 BPM 程序化合成节拍。多个页面共享同一个角色，建议只开一页。横拖转身、上滑抛麦、下滑谢幕。连续点同一动作可触发变奏。等待动作结束时只保留最后一次点演和最后一次选麦。网页交互和新增背景仅用于本机预览。
