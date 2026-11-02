# ROS bag 二进制解析原理


---

## 1. 核心

普通 ROS 话题解析必须依赖"消息类型定义"（`.msg` + 编译出的 Python/C++ 类）。但 bag 文件把这件事**内嵌**了：

* 每条消息记录只携带 `连接 id` + 字节流；
* 每个 `连接 id` 对应一条 **CONNECTION 记录**，里面用明文字段写着 `topic`、`type`、`md5sum`，以及**完整的 `.msg` 定义文本**（连 `std_msgs/Header` 等依赖类型也一并拼进来）。

因此解析一条消息只需要两步：**从连接记录里取定义 → 照着定义把字节流反序列化**。整个过程不需要 ROS 运行时、不需要类型注册表、不需要额外的 `.msg` 文件，纯标准库即可。

---

## 2. 文件结构

```
[13 字节魔数]  "#ROSBAG V2.0\n"
[记录]  BAG_HEADER (op=0x03)   ← 固定占 4096 字节（data 用空格填充）
[记录]  CHUNK       (op=0x05)   ← 一批消息 + 连接记录（整体压缩存放）
[记录]  INDEX_DATA  (op=0x04)   ← 该 chunk 内每条消息的 (时间, 偏移)，可能多条
[记录]  CHUNK       (op=0x05)
[记录]  INDEX_DATA  (op=0x04)
...                       （CHUNK 与紧随其后的 INDEX_DATA 反复出现）
[记录]  CONNECTION  (op=0x07)   ← 关闭文件时，末尾统一写一遍所有连接
[记录]  CHUNK_INFO  (op=0x06)   ← 每个 chunk 的起止时间、消息计数
```

解析只需**顺序读一遍**，跳过 `0x03 / 0x04 / 0x06`，只处理 `0x05 / 0x07 / 0x02`。索引类记录是给 `rosbag play --start` 之类的随机访问用的，离线转换用不到。

> 注：索引记录存在的前提是 bag 正常关闭。未建索引的 bag 也能被本方法解析，因为我们是顺序扫描，不依赖索引。

---

## 3. 字节布局

所有整数都是**小端**（`struct` 用 `<`）。

```
+----------------+-------------------------------------+----------------+----------------+
| uint32 header  |  header 内容（若干 key=value 字段）  | uint32 data    |  data          |
|      len       |                                     |      len       |                |
+----------------+-------------------------------------+----------------+----------------+
```

`header` 的编码规则：

```
每个字段 = uint32 field_len + b"key=value"
           ^^^^^^^^^^   ^^^^^^^^^^^^^^^^
           field_len 包含了 "key=" 这 4 个字符
```

所以 `header` 是"不带类型信息"的纯文本键值对，值可以是字符串，也可以是**打包好的二进制**（如 `conn` 是 4 字节小端 uint32，`time` 是 2×uint32）。这就是为什么不能简单把 header 当成 `str: str` 字典——取值后还要按字段语义再 `unpack` 一次。

`op` 字段的值只有 1 字节，直接 `header["op"][0]` 取记录类型。


---

## 4. CHUNK

### 4.1 头部字段

| 字段 | 含义 |
| --- | --- |
| `op` | `0x05` |
| `compression` | `none` / `bz2` / `lz4` |
| `size` | **解压后**的字节数 |

记录的 `data_len` 等于**压缩后**的字节数（`none` 时两者相等）。

### 4.2 data

`data` 是**整段记录流**（CONNECTION + MESSAGE DATA 记录交替出现）按 `compression` **整体压缩**的结果。

关键点：**`data` 开头没有"压缩头"**。压缩方式写在 chunk 自己的 header 里，所以解压时直接对整块 `data` 做 `bz2.decompress()` / `lz4.frame.decompress()` 即可，不要试图在 `data` 前 4 字节找压缩名（那样会读出乱码）。

解压（或不压缩）后，把得到的字节当成一个新的记录流继续 `read_record()` 循环即可——**格式完全一致，天然递归**。

### 4.3 为什么每块 chunk 里都有 CONNECTION

chunk 是流式写入的：写第一块时就把当前所有连接写进去，后续 chunk 也会重复写连接记录（便于单独截断后仍可解析）。所以扫描时同一个连接 id 会被遇到多次，需要按 `conn` 去重（同 id 的定义是相同的）。

---

## 5. CONNECTION

记录 `header`：`op=0x07`、`conn`（4 字节 id）、`topic`（字符串）、`encryptor`（加密时才有）。

记录的 `data` **本身又是一个 key=value 结构**（格式同 header，但没有最外层长度字段）：

| 字段 | 示例 | 用途 |
| --- | --- | --- |
| `topic` | `/wf/car_id6/parsed2` | 话题名 |
| `type` | `arbe_msgs/VehStatusOutput` | 消息全名 |
| `md5sum` | `edd3138878c7ed1668eb4c485420f7dc` | 定义指纹（类型兼容性校验用，解析可忽略） |
| `message_definition` | 见下 | **完整 `.msg` 文本 + 依赖定义** |
| `callerid` | `/xxx` | 发布者节点名 |

`message_definition` 的结构：

```
uint64 ts                       ← 主类型字段
float32 actual_spd
...
================================================================================   ← 80 个 '='
MSG: std_msgs/Header
uint32 seq
time stamp
string frame_id
================================================================================
MSG: arbe_msgs/Doorst
uint8 reserved
uint8 door_state
================================================================================
MSG: arbe_msgs/Seatbelt
uint8 reserved
uint8 seat_belt
```

于是得到一个 `{类型全名: 字段列表}` 的字典，嵌套字段（`std_msgs/Header`、`Doorst[4]`）也能就地解析，不需要外挂 `.msg` 文件。

---

## 6. MESSAGE DATA：真正的一条消息

记录 `header`：

| 字段 | 含义 |
| --- | --- |
| `op` | `0x02` |
| `conn` | 连接 id → 查表得到 topic 与类型定义 |
| `time` | 2×uint32（`secs`, `nsecs`），**bag 收到该消息的时刻**，不是消息自己 header 里的 stamp |

记录 `data`：按该类型的字段表序列化出的字节流，从偏移 0 开始。

`time` 与消息内部 `header.stamp` 通常不同（一个是录制时刻，一个是传感器采集时刻），转换时建议两个都保留（本脚本额外输出 `_bag_time` 列）。

---

## 7. ROS 1 消息的序列化规则

| 类型 | 编码 |
| --- | --- |
| `bool` | 1 字节（0/1） |
| `int8` / `uint8` / `byte` / `char` | 1 字节 |
| `int16` / `uint16` | 2 字节 |
| `int32` / `uint32` | 4 字节 |
| `int64` / `uint64` | 8 字节 |
| `float32` / `float64` | 4 / 8 字节 |
| `string` | `uint32` 长度 + UTF-8 字节，**无 `\0` 结尾** |
| `time` | 2×`uint32`（secs, nsecs） |
| `duration` | 2×`int32` |
| 定长数组 `T[N]` | 连续 N 个元素，**无长度前缀** |
| 变长数组 `T[]` | 先 `uint32` 元素个数，再连续 N 个元素 |
| 嵌套消息 | 按字段声明顺序递归序列化 |

要点：

1. **没有对齐填充**，也没有类型标签、没有字段名——纯靠字段表推算布局。
2. `bool` 是 1 字节而不是 C 的 4 字节。
3. `uint8[]` 是**原始字节数组**（`image_raw/compressed` 的 `data` 就是它），不是字符串；反过来 `string` 也不是 `uint8[]`，虽然两者字节形态相似，但语义与长度处理一致、解析时可以同样处理。
4. 定长数组可以一次性 `struct.unpack_from("<%d%s" % (n, code))` 读出来，比循环快一个量级；变长数组必须先读个数。
5. 嵌套消息的数组（如 `Doorst[4]`）只能逐个递归。


---

## 8. 解析算法总览

```text
open(bag)
跳过 13 字节魔数；丢弃 BAG_HEADER 记录
while 还能读到记录:
    op = header["op"][0]
    if op == CHUNK:
        data = decompress(header["compression"], data)     # 整体解压
        while 还能从 data 里读到记录:
            if 内层 op == CONNECTION: 注册 conn_id -> {topic, type, 定义}
            if 内层 op == MESSAGE:    yield (conn_id, bag_time, 消息字节)
    elif op == CONNECTION:
        注册 conn_id -> {...}                              # 末尾那份重复的连接
    else: 跳过                                             # 索引 / 文件头 / chunk 信息

# 使用阶段
defs = 对目标 topic 的 message_definition 做文本解析 -> {类型名: 字段列表}
for (conn_id, t, raw) in 所有 MESSAGE:
    if conn_id 属于目标 topic:
        obj = deserialize(defs, 主类型, raw, off=0)
        输出 obj（可扁平化成 a.b / a[i] 列）
```

---

## 9. 自检

反序列化是"从 0 开始按字段表累加偏移"的过程，因此有一条免费的强校验：

```
读完所有字段后的 off  ==  len(data)
```

* 相等 → 字段顺序、类型、数组长度全部对齐，消息完整；
* 不相等 → 定义文本解析错了（跳了常量、数组长度判断错、类型名没匹配上）或消息被截断。

---

## 10. 任意 topic

bag v2.0 是自描述的，解析器里没有任何 `.msg` 路径和类型名硬编码，所以**拿到 bag 就能解析任意 topic**：结构从 connection 的 `message_definition` 现场发现，字节按第 7 节的规则还原。不需要 ROS 运行时，也不需要事先知道这个 topic 是什么类型。


---


