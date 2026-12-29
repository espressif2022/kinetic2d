# 舞台 Host 回归与渲染工具

在仓库根目录运行以下命令。需要 CMake、C/C++ 编译器、zlib 开发包与 Python 3（已安装 `tools/rig2/requirements.txt`）。

```sh
python3 -m pip install -r tools/rig2/requirements.txt
cmake -S projects/tianyi_stage/host -B build/stage-check -DCMAKE_BUILD_TYPE=Release
cmake --build build/stage-check --target stage_vmd_test stage_concert -j 4
ctest --test-dir build/stage-check --output-on-failure
```

- **`stage_vmd_test`**：编译并加载默认主角色 `examples/rig2/xiaoyou/manifest.json`，验证 48 kHz 节拍/人声共振峰检测、四套舞库切换、360° 转身、口型/眨眼像素回归以及可选双 RIG2 角色实时切换。同时被 `pack_assets.py` 与 `tools/k2d.py` 用作原生加载探针。
- **`stage_concert`**：逐帧读取镜头、朝向、手型与 SNG1 表情控制轨并输出 480 × 480 RGB565 帧，供 `examples/rig2/ningxiaoyou/concert.py` 渲染离线演唱会样片。
