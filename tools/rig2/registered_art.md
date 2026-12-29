# 已分层角色接入统一 2.5D 舞台链路（Host & ESP32-S31）

旧清单可省略 `schema`，显式版本使用 `rig2.registered_art/1`。顶层未知字段、错误类型及无效方向引用会在读取纹理前报错。`head_density` 和 `body_density` 只能填整数 1 或 2。导出旧 RIG1 时注意检查功能丢失警告。

从仓库根目录执行。需要 CMake、C/C++ 编译器、zlib 和 Python 3。以下命令编译小悠和柠小柚的分层图集，并用主机播放器检查双 RIG2 角色切换、口型和眨眼。

```sh
python3 -m pip install -r tools/rig2/requirements.txt
B="$PWD/build/stage-check"
cmake -S projects/tianyi_stage/host -B "$B" -DCMAKE_BUILD_TYPE=Release
cmake --build "$B" --target stage_vmd_test -j
python3 tools/rig2/registered_art.py examples/rig2/xiaoyou/manifest.json "$B/xiaoyou.rig2"
python3 tools/rig2/registered_art.py examples/rig2/ningxiaoyou/concert.json "$B/ning.rig2"
"$B/stage_vmd_test" "$B/xiaoyou.rig2" \
  projects/tianyi_vmd/main "$B/ning.rig2" --expect-mouth --expect-blink
```

- 复制示例配置到新素材目录。`profile` 按 480 像素画布声明目标骨架，字段对应 `PortraitProfile`。
- `parts` 中的 `sheet` 与配置同目录。透明 PNG 用直通 alpha，RGB 仅适合蓝幕。`rect` 为左上和右下坐标，右下不含在内。`anchor`、`end`、`keep` 多边形和 `seed` 前景点均使用图集绝对坐标。`scale` 为水平与垂直缩放。`mirror` 同时翻转纹理、支点和骨向量。
- `directions` 从正面起每 22.5° 引用一个 `views` 键，第四个间隔为右向侧面，第八个为背面。
- `defaults` 设置共有部件，`views` 中的 `slots` 覆盖它们。`head`、`body` 与左右各六段必填；`skirt`、`hair`、`collar` 以及多槽位发束 `hair_l`、`hair_c`、`hair_r` 可空；顶层 `expressions` 可选声明 `blink`、`smile`、`talk` 正脸覆盖层（自动配准到正脸 `head` 局部坐标）。`upper`、`forearm`、`thigh`、`shin` 要给 `end`。
- **规范化模型约束与离线预烘焙（`RIG2` 标志位 `0x80`，默认强制开启）**：
  1. **严禁背发粘连头壳**：`covers_arms: true` 的视角必须提供独立的 `hair` 或 `hair_l/c/r` 背发层，且 `head` 在颈部支点以下不得拖带未拆分长发（`<= 26px`），违例在编译期直接报错拦截（仅传 `--allow-legacy` 允许旧原型调试）。
  2. **腰线自动/显式分裙**：未单独提供 `skirt` 的连衣裙 `body` 会在编译期沿腰部支点自动切分为上衣 `body` 与下装 `skirt`（保留双线性无缝重叠边），各自独立绑定胸腔与骨盆扭转及离心裙摆。
  3. **离线预烘焙双骨连续带与视角元数据**：上下臂与大小腿在打包期直接拉直合成连续条带并合入共享纹理池（不再重复存储原始断肢贴图），同时预计算 16 视角标称偏航角、头部防穿模包络与发束 `6×6` 有效网格掩码。ESP32-S31 板端加载 `RIG2` 零像素扫描、零重采样、零额外 `LimbChain` 堆分配。
- `registered_art.py` 默认输出规范化 **RIG2**。板端构建方法见[小悠与柠小柚共用舞台](../../examples/rig2/README.md)。`--format rig1` 仅供需要旧版中间流的工具使用。

### RIG2 颈领和折肘

参考工作区的 `examples/rig2/ningxiaoyou/concert.json`。这两个布尔开关默认关闭，旧包沿用原先的绘制方式。需要支持这两个标志的播放器。

- `neck_mesh` 使用标志位 0x02。每个头图的 `anchor` 是旋转中心，`end` 是耳根下方、藏在下颌内的颈部上端。斜脸要沿下颌分离后发。衣领图的 `anchor` 沿用衣身的腰部支点，`end` 是领口中心。裁片要含上方一小段颈部皮肤和下方领缘。裁片宽度决定颈宽。上方皮肤供 2×3 网格采样，领缘分别投影为后领与前领。背发完全覆盖领口的视角可省略裁片。
- `fold_elbows` 使用标志位 0x04。大角度折返时保留前臂投影方向，关节外弧复用肘部截面的纹理。只用于手臂，普通姿势和膝部保留原算法。
- 解压后的 RIG2 纹理共用 `RegisteredArt.rig2_storage`，生命周期与播放器一致，不能单独释放各个图层的像素。

### RIG2 转头与透视

两个选项都在角色清单顶层启用，默认关闭。P0 包保留原来的布局和渲染。带对齐表的新包需要更新播放器，旧播放器会拒绝附加数据。

- `align_turns`（标志 0x08）根据相邻槽位实际引用的头图和支点，在出包时用 OpenCV 估计双向位移。表放在视图记录之后，16 条边 × 两个方向 × 4×4 顶点 × XY，按有符号字节存储，每单位 1/16 像素。未压缩为 1024 字节。第 15 条边连接槽 15 和 0。重复头图之间不做校正。开启对齐后每次只绘制一张脸，底行锁定在颈部。左右视图都提供独立中央发束时，可按背发遮挡关系错开脸和发束的切换角度。
  - 启用 `face_palette` 并标注 `face_regions` 后，编译器将相邻视角都能看见的眼睛和嘴部中心向共同位置对齐，再根据头图的灰度差细调轮廓，限制局部拉伸。从双眼转向侧脸时只配对近侧眼，镜像图按镜像后的横坐标排序。没有共同标注的视角沿用光流估计。
  - 重新编译原清单即可生效，播放器和包格式不变。验收时可固定姿势，对比切换角前后各 0.25° 的画面。重点看眼嘴位置、脸型和发饰。小悠和柠小柚的双眼与单眼切换位于 ±56.25° 附近。
- `perspective_guard`（标志 0x10）只修正朝向镜头且投影小于参考长度 68% 的前臂。参考长度取自角色骨长和透视比例。沿原方向平滑放大，最多 1.55 倍，保留深度。投影为零时没有可靠的平面方向，不强行伸出。手腕屏幕坐标会变，接触类动作需另验。

换角色只需按其原画标注支点、朝向与分层，选择以上选项后用现有编译命令出包。对齐表不能恢复原画未提供的角度或被遮住的五官。

### RIG2 局部五官与音频预览

示例清单为 `examples/rig2/ningxiaoyou/concert.json`，沿用 P1 的头部网格、发束、颈领和手臂。顶层 `face_palette` 开启标志 0x20。下列两段分别属于清单根和单个头图部件，坐标是本例的原图像素。

```json
{"head_density":2,"face_palette":{"skin":"#ffe9e2","lash":"#48232a","lip":"#b45248"}}
```

```json
{
  "sheet": "vocal.png",
  "rest_sheet": "rest.png",
  "smile_sheet": "delight.png",
  "face_regions": {
    "eyes": [[213,326,360,456],[412,319,563,451]],
    "mouth": [324,466,463,580]
  }
}
```

1. 在头图的原始图集上标出可见的眼睛和嘴，使用左、上、右、下边界。与头图共用裁切、缩放和镜像。每个视图可有零至两只眼、一张嘴。未标注的角度沿用原画。若另有旧版正脸表情贴片，会在没有局部标注的正脸上使用。
2. 当前实现适合睁眼、张嘴、脸部肤色较平整的插画。框内要包含睫毛和唇角，尽量避开刘海和下颌轮廓。嘴部的开合、圆和宽复用原画纹理。未提供表情图时，闭唇和眼线按配色绘制。闭嘴原画缺少口腔纹理，需要先补对应的张嘴素材。
3. 解包时只为相邻两个视角最大的局部区域分配像素缓存。一次动画步只更新一次视线、眨眼、触摸和唇形状态。渲染队列为两张头图分别保留贴片索引，沿用各自的纹理坐标和深度。旧版包不需要重编。
4. 可选的 `head_density` 默认为 1。设为 2 时，编译器以双倍分辨率采样头部和五官，保持头部尺寸、颈部连接和转头位移不变。此选项不能与旧式正脸整图贴片 `expressions` 同用。
5. 可选的 `rest_sheet` 提供普通闭眼和闭唇轮廓，`smile_sheet` 提供笑眼和微笑嘴型。图集必须和睁眼张嘴图使用相同布局，编译器只收录五官区域。单眼侧面请把嘴唇外侧透明区域纳入嘴框。每个方向可选择这套画稿或 `layered_face`。柠小柚的 `reverse.png` 用于发饰被遮住的一侧。
6. 柠小柚「星光花园」要求播放器同时支持 0x100 和 0x200。0x100 在转头校正表之前增加 16 组小端 uint16 纹理索引，按普通和微笑排序，0xffff 表示缺省。0x200 表示头部 UV 与旋转中心采用双倍纹理坐标，颈部连接向量仍使用模型单位。升级时须同步更新固件和模型。
7. 上方的 `stage_vmd_test` 使用固定姿势和模拟信号检查像素变化。换成自己的角色后，只在具备对应表情时传 `--expect-mouth` 和 `--expect-blink`。仍需人工复核闭眼残留和口型位置。

### 演唱会服装与发束

参见 [星光花园](../../examples/rig2/ningxiaoyou/concert.json)。各项可独立启用，默认关闭。更换新格式的模型须同时更新播放器。

- 顶层 `body_density` 取 1 或 2。取 2 时，0x400 表示上衣、裙摆、手、鞋、四肢连续条带和前发束使用两倍纹理坐标。模型单位仍由原始 `scale` 和骨架决定。领口和后发保持单倍，头部由 `head_density` 控制。两倍采样后的部件仍须符合编译器尺寸上限。
- 每个视图的 `front_hair: true` 将 `hair` 槽用于垂至胸前的发束。必须另有 `hair_c` 作为背发，且不能同时启用 `covers_arms`。标志 0x800 在表情索引之后、转头校正前添加一个小端 uint16 视图掩码。
- `wing_pair` 引用右侧薄翼部件 `part`，`mount` 按模型单位给出相对腰部的横向、向下偏移，`opacity` 范围为 (0, 1]。0x1000 在前发掩码之后、转头表之前记录纹理索引、支点和挂点。左右两翼共享纹理，按双臂抬升程度和朝向开合。
- `demo_camera(zoom, focus_y)` 把原画布的指定高度移到画面中心，缩放范围为 0.5 到 3。背景单独绘制。调用 `demo_camera(1, 240)` 恢复默认全身构图。

### 设计参考与适用边界

| 实现 | 可以复用的经验 |
| --- | --- |
| [PuruPuruPNGTuber](https://github.com/rotejin/PuruPuruPNGTuber) | 两种眼态和三种嘴态的组合可作为验收清单。独立前后发层与脸部要共同标定。 |
| [Stack-chan 的 M5Stack Avatar](https://github.com/stack-chan/m5stack-avatar/blob/master/src/Avatar.cpp) | 分开维护注视、自动眨眼和嘴部开合，MCU 只需更新小量控制参数。 |
| [Cubism Native Framework](https://github.com/Live2D/CubismNativeFramework/blob/develop/src/Effect/CubismEyeBlink.cpp) | 闭合、保持、睁开分别控制时长，并对眨眼间隔做变化。 |
| [VRM 1.0 表情规范](https://github.com/vrm-c/vrm-specification/blob/master/specification/VRMC_vrm-1.0/expressions.md) | 闭眼时衰减视线位移，笑眼与开口共存。这里没有实现完整 VRM 表情标准。 |
| [uLipSync](https://github.com/hecomi/uLipSync) 与 [Rhubarb Lip Sync](https://github.com/DanielSWolf/rhubarb-lip-sync) | 已知音轨可以离线生成带时间戳的嘴型轨道。当前仅使用舞台已有的实时频带估计，不做音素识别。 |

本例未引入这些项目的运行库或角色资产。用同一骨架帧分别注入静音、圆唇、宽嘴、闭眼同时张嘴和触摸，检查五官是否互相覆盖。对音乐混音还要检查非人声段误触发。

### 可选的独立五官图集

可沿用上一节的 `face_regions` 和 `face_palette`。在需要替换的视图声明 `"layered_face": true`，其余视图继续使用原来的标注或原画。图层按角色共享，眼睛按各自标注框缩放和镜像。默认提供画面左眼的图层，虹膜高光不镜像。

顶层 `face_layers` 把以下九个键映射到 `parts` 中的独立裁片。每个部件使用透明 RGBA，按现有图集方式填写 `sheet`、`rect`、`scale` 和 `anchor`。绑定以整个裁片的可见范围为准，每个方向至少保留 2 个纹素。出包复用 RIG2 纹理池，标志 0x40 在五官区域表后增加一个 16 位视角掩码和九个 16 位纹理索引，需要对应版本的播放器。

| 部件 | 用法 |
|---|---|
| sclera、iris、lash | 眼白的透明度裁剪虹膜，睫毛覆盖上缘，眼睑闭合时减小注视位移 |
| brow、blink、happy | 眉毛、自然闭眼和触摸笑眼。眉毛仅对原画接近肤色的区域叠画，深色刘海下可能看不到 |
| smile、open、round | 闭唇、开口和圆口。使用连续的开口、宽嘴和圆唇信号组合，仍由原有舞台音频分析驱动 |

建议以同一姿势验证左右注视、闭眼张嘴、触摸恢复、圆口和宽口。对新角色需重新核对眼框位置、肤色和被刘海遮挡的眉部。不要将眼框跨过发饰或脸部边界。未标注纯侧脸时不渲染新五官。

### 星光花园的表情轨道

按[星光花园示例](../../examples/rig2/README.md#concert)构建 `stage_concert` 并运行 [concert.py](../../examples/rig2/ningxiaoyou/concert.py)。脚本用预设动作和表情曲线生成 `motion.bin` 和 `voice.bin`，再输出两个 12 秒的无声视频。当前仓库未提供将任意歌曲或干声转为表情轨的工具。板端蓝牙音箱仍使用实时音频分析。

`voice.bin` 以四字节 ASCII 标识 `SNG1` 开头，后接 30 Hz 的五字节记录。各通道范围为 0 至 255，依次为开口、圆唇、宽口、持续音强调和句末收口。播放器每帧先调用 `demo_controls`，再按当前播放位置调用 `demo_singing_at`，最后调用 `demo_step`。缺轨或越过末尾时 `demo_singing_at` 返回 false，继续使用实时控制。
