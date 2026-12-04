# ROS bag 转换工具（bag_gui）

把 ROS 1 bag 文件里的任意 topic 导出成 CSV 的桌面工具。C++17 + Qt5 实现，直接读取 bag 内嵌的消息定义，**不需要安装 ROS、不需要 `.msg` 文件、不需要提前知道 topic 类型**。

- 核心解析层（[src/core](file:///c:/Users/zhoulixia/Desktop/anlysisi_rosbag/src/core)）只依赖标准库 + bzip2 + lz4，可单独复用；
- 界面层（[src/gui](file:///c:/Users/zhoulixia/Desktop/anlysisi_rosbag/src/gui)）只负责选文件、勾字段、展示进度；
- 已支持 Windows（MinGW/UCRT64）与 Linux 构建。

## 功能

- 打开 bag 后自动扫描连接记录，列出所有 topic 及消息类型（相机图像 topic 自动跳过）；
- 按消息定义生成字段树，三态勾选决定导出哪些列，支持全选 / 全不选；
- 可限制最多读取条数（0 = 全部），方便先小批量试转；
- 可选「不输出全为 0 / 空 的属性」，自动丢掉整列为空或无意义的列；
- 输出路径按 `<bag 名>_<topic 末段>.csv` 自动生成，也可手动另存；
- 解析在后台线程执行，界面有进度、日志，转换结束给出条数 / 列数 / 对齐状态；
- 支持 chunk 的 `none` / `bz2` / `lz4` 三种压缩。

## 使用步骤

界面对应五个分组：

1. **bag 文件**：点「浏览...」选择 `.bag`，或直接粘贴路径；
2. **选择 topic**：点「读取 Topic」，列表显示 `topic (消息类型)`，选中一个；
3. **输出字段**：字段树默认全选，按需取消；父节点勾选状态会联动子节点；
4. **输出**：设置「最多条数」（0 = 全部）、输出文件路径、是否丢弃全 0 列；
5. **转换 / 日志**：点「开始转换」，下方日志会输出类型、条数、列数、过滤列数和对齐结果。

## 输出 CSV 说明

嵌套结构会被「拍平」成宽表，一行一条消息：

| 情况 | 列名 / 值 |
| --- | --- |
| 普通标量字段 | `field` |
| 嵌套消息 | `header.stamp.secs` 这种点分路径 |
| 定长 / 变长数组 | 每个元素一列，如 `position[0]`、`position[1]` |
| `time` / `duration` | 展开成 `xxx.secs` 和 `xxx.nsecs` |
| `string` | UTF-8 文本，非法字节替换为 `�` |
| `uint8[]` / `int8[]` | 整段按小写十六进制输出（点云、图像等二进制负载） |
| 消息在 bag 中的时间 | 最后一列 `_bag_time`，单位秒（浮点） |

浮点数格式与旧 Python 版 `repr()` 对齐。未被勾选或某条消息里不存在的列会留空。

> 已知限制：字符串单元格里的逗号、换行不做 CSV 转义；`uint8[]` 变十六进制后体积翻倍，点云类大数组建议不勾选。

## 构建

依赖：CMake ≥ 3.16、支持 C++17 的编译器、Qt5（仅 Widgets）、bzip2、lz4。

### Windows（MSYS2 UCRT64）

1. 安装 [MSYS2](https://www.msys2.org/) 到 `C:\msys64`（装在别处则设置 `set MSYS2_ROOT=...`）；
2. 装依赖：

```bash
pacman -S --needed mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-qt5-base \
    mingw-w64-ucrt-x86_64-qt5-tools mingw-w64-ucrt-x86_64-bzip2 \
    mingw-w64-ucrt-x86_64-lz4 mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja
```

3. 直接运行 [build.bat](file:///c:/Users/zhoulixia/Desktop/anlysisi_rosbag/build.bat)：

```bat
build.bat
```

脚本会清掉旧的生成器缓存、用 Ninja 编译，并调用 `windeployqt` 加显式拷贝，把 Qt / MinGW / bzip2 / lz4 / harfbuzz / ICU 等运行库全部部署到 `build\`，产物 `build\bag_gui.exe` 可直接双击运行。

### Linux

```bash
sudo apt install build-essential cmake qtbase5-dev libbz2-dev liblz4-dev
./build.sh
```

产物为 `build/bag_gui`。`MappedFile` 在两个平台各有一套实现（Windows 用 `CreateFileMapping`，其他平台用 `mmap`），互不影响。

### 制作分发包

编译完成后运行 [package.bat](file:///c:/Users/zhoulixia/Desktop/anlysisi_rosbag/build/go/package.bat)：

```bat
build\go\package.bat
```

生成 `build\go\bag_parser\`（约 68 MB），包含 `bag_gui.exe`、全部运行时 DLL，以及 `platforms\`、`styles\`、`imageformats\` 三个 Qt 插件目录（**插件必须保留子目录结构**，不能平铺）。整个目录打包即可分发；目标机器无需安装 Qt、MSYS2 或 VC++ 运行库（UCRT 是 Win10/11 自带）。

> DLL 文件名带 MSYS2 包版本号（如 `libicudt78.dll`），换机器或升级 MSYS2 后要整批重新打包。

## 目录结构

```text
.
├── CMakeLists.txt          # 构建定义：bagcore 静态库 + bag_gui 可执行文件
├── build.bat / build.sh    # Windows / Linux 构建脚本
├── build/go/package.bat    # 制作分发包
├── src
│   ├── core                # 与界面无关的解析核心
│   │   ├── bag_reader.*    # bag 记录扫描、chunk 解压、文件映射
│   │   ├── message.*       # .msg 定义解析、字段树、二进制反序列化
│   │   └── bag2csv.*       # 列收集与 CSV 写出
│   └── gui                 # Qt Widgets 界面
│       ├── main.cpp
│       └── main_window.*
└── build/                  # 构建产物（不提交）
```

## 工作原理

### 文件结构

```text
[13 字节魔数 "#ROSBAG V2.0\n"]
[记录] BAG_HEADER  (op=0x03)   ← 4096 字节，跳过
[记录] CHUNK       (op=0x05)   ← 一批消息 + 连接记录，整体压缩
[记录] INDEX_DATA  (op=0x04)   ← 随机访问索引，离线转换用不到
[记录] CONNECTION  (op=0x07)   ← topic、类型、完整 .msg 定义
[记录] CHUNK_INFO  (op=0x06)   ← 每块 chunk 的统计信息
```

每条记录的布局一致，所有整数都是小端：

```text
[uint32 headerLen][header 字段区][uint32 dataLen][data]
header 字段区 = 若干个 [uint32 fieldLen]["key=value"]
```

解析时顺序扫描，只处理 `0x05 / 0x07 / 0x02` 三种 op。

### 两种关键记录

- **CHUNK**：header 里的 `compression` 为 `none` / `bz2` / `lz4`，`data` 是整段压缩后的记录流，解压后按同样格式递归读取。同一连接会在多个 chunk 里重复出现，按 `conn` 去重。
- **CONNECTION**：`data` 是 key=value 序列，其中 `message_definition` 是主类型加依赖类型的完整 `.msg` 文本（用 80 个 `=` 分隔 `MSG: 类型名`）。拿到它就等于拿到了反序列化所需的全部类型信息。

### 反序列化

按 `.msg` 字段表顺序累加偏移，规则如下（无对齐、无标签）：

| 类型 | 编码 |
| --- | --- |
| `bool` | 1 字节（0/1） |
| `int8` / `uint8` / `byte` / `char` | 1 字节 |
| `int16` / `uint16` | 2 字节 |
| `int32` / `uint32` | 4 字节 |
| `int64` / `uint64` | 8 字节 |
| `float32` / `float64` | 4 / 8 字节 |
| `string` | uint32 长度 + UTF-8 字节（无 `\0`） |
| `time` / `duration` | 2 × uint32 / 2 × int32 |
| 定长数组 `T[N]` | 连续 N 个元素，无长度前缀 |
| 变长数组 `T[]` | 先 uint32 元素个数，再连续元素 |
| 嵌套消息 | 按字段声明顺序递归 |

读完所有字段后若偏移量恰好等于消息长度，说明定义与数据完全对齐；否则计入 `misaligned` 并在日志里提示。这是一条免费的强校验。

### 两步扫描

CSV 的表头要扫完第一条消息才知道，而「全 0 列」判定需要看完全部消息，所以转换分两遍：第一遍只收集列名与「是否出现过非空值」，第二遍才按确定的列顺序逐行写出。内存里始终只保留一行单元格，上万列的宽消息也不会把整张表攒在内存里。

## 常见问题

- **CMake 报 `nmake` 找不到**：说明 CMake 没检测到编译器，不要用系统里的裸 `cmake` 配置本工程，直接跑 `build.bat`（它会切换到 MSYS2 的 g++ / Ninja）。
- **exe 换个目录就起不来**：缺少 Qt 插件或运行库。用 `package.bat` 产出完整目录，不要只拷 `bag_gui.exe`。
- **中文路径打不开 bag**：Windows 侧路径按 UTF-8 → UTF-16 转换后交给 `CreateFileW`，正常支持；若自行调用核心库，请保证传入 UTF-8 字符串。
- **CSV 列特别多**：消息里有大数组时，每行可能有上千列。先用字段树只勾需要的字段，或用「最多条数」试转几条确认列名。
