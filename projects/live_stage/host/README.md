# 舞台 Host 回归与渲染工具

在仓库根目录运行以下命令。需要 CMake、C/C++ 编译器、zlib 开发包与 Python 3（已安装 `tools/rig2/requirements.txt`）。

```sh
python3 -m pip install -r tools/rig2/requirements.txt
cmake -S projects/live_stage/host -B build/stage-check -DCMAKE_BUILD_TYPE=Release
cmake --build build/stage-check --target stage_vmd_test stage_concert lcd_frame_test showcase_playback_test -j 4
ctest --test-dir build/stage-check --output-on-failure
```

- **`stage_vmd_test`**：编译并加载默认主角色 `examples/rig2/xiaoyou/manifest.json`，验证 48 kHz 节拍/人声共振峰检测、六套舞库切换、360° 转身、口型/眨眼像素回归以及可选双 RIG2 角色实时切换。同时被 `pack_assets.py` 与 `tools/k2d.py` 用作原生加载探针。
- **`stage_concert`**：逐帧读取镜头、朝向、手型与 SNG1 表情控制轨并输出 480 × 480 RGB565 帧，供 `examples/rig2/ningxiaoyou/concert.py` 渲染离线演唱会样片。
## 轮播、失败回退与统计口径

Quick Face 和 Roster 将自动换模请求留到下一帧开始，在帧缓冲锁外准备模型。候选模型的必需道具也必须能由候选播放器加载；失败时保留当前角色，从其首个动作重新播放，下次自动切换会尝试后续角色。连续三次动作渲染失败会跳过该动作。单次瞬时失败保留当前动作以供重试。

- 日志中的 LCD DMA FPS 用该次日志区间的完成数和实际时长计算；屏幕 HUD 仍可用更短的窗口更新。
- `lock_timeout` 统计渲染线程获取帧缓冲锁的超时，`iris_timeout` 单独统计截图读锁超时。`iris_frames` 是成功复制的源帧数，`iris_during_load` 是完成复制时模型仍在加载的子集。它们不代表 USB 客户端成功保存的文件数。
- `view_err`、`model_err`、`action_skip` 分别记录视角准备失败、角色替换失败和持续动作错误触发的跳过。LCD 仍可能成功提交旧视角，视角错误与 LCD 传输错误分别记录。
- Live Stage 的 `screen_off_frames` 统计面板已关闭而渲染就绪的正常不提交；异常未提交计入 `skipped`，各原因计数见对应字段。

主机 CTest 覆盖连续错误重试、自动候选失败后的轮转、手动请求优先级和息屏计数。两套 Showcase 可通过 `idf.py --preview -C projects/<工程名> -DK2D_SHOWCASE_FAULT_TEST=ON build` 构建诊断固件；它会在 0 号模型的 1 号动作上制造持续绘制错误，并给 1 号候选指定不存在的必需道具。诊断代码可在提交候选模型前最多等待 4 秒，以验证 Iris 在这一窗口仍可复制上一帧；普通构建不含这段等待。使用连续 Iris 抓帧并至少运行到 2 号模型加载，以 `python3 projects/common/tests/check_showcase_recovery.py QuickFaceShowcase 日志文件` 验收；Roster 的 tag 为 `RosterApp`。诊断结束后，用 `-DK2D_SHOWCASE_FAULT_TEST=OFF` 显式清除缓存设置再生成普通固件。

动作启动失败时，视差模式可独立准备中性姿势并重置失败重试计数；同包换肤会重新启动未就绪或已有绘制错误的动作。只有自动选模失败会更新轮播重试游标。诊断模式同时注入一次越序的手动选模失败，并在动作启动失败后检查视差出帧和同包换肤。验收要求 Iris 读锁和渲染帧锁的超时计数均为零。
