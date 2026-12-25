# 选择项目与部署

| 目标 | 注册参数 | 输出 |
| --- | --- | --- |
| 独立胸像轮播 | `--target quick_face_showcase` | `projects/quick_face_showcase/assets` |
| 全身角色展示工程中的单视角角色 | `--target roster_showcase` | `projects/roster_showcase/assets` |
| 小智已有角色的衣柜 | `--target xiaozhi_dafeiyu --parent-role dafeiyu` | `projects/xiaozhi_dafeiyu/assets/wardrobe` |

用户只说胸像 Showcase 时优先选独立胸像项目。不要把轮播写成小智默认角色替换。先查看目标 catalog.json，选择唯一 ID，默认避免 --force。例：

```sh
python3 tools/quick_face/register_avatar.py build/portrait.ems1 \
  --target quick_face_showcase --id my_avatar --name "新角色"
```

核对文件名、登记顺序、默认缩放、单视角空皮肤名以及待机、说话是否出现在轮播列表。保留已有造型和其他角色。按对应工程 README 构建并检查应用和资源分区余量。

若用户已要求烧录，定位目标设备和待写入项目，检查 Iris 当前身份、布局和构建产物。资源变更或跨布局更新用完整 system-update。USB 中断且结果不明时先执行只读状态核对和 operation-reconcile，确认没有仍在运行的写入后再决定是否重试。启动后核对项目名和固件哈希，截屏检查实际角色，轮播需观察末位回到首位。报告仿真帧率与实机测量的区别。
