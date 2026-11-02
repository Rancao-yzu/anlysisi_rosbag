#!/usr/bin/env python3
"""ROS bag v2.0 解析为 CSV，纯标准库、无 ROS 依赖。"""

import bz2
import io
import os
import struct

MAGIC = b"#ROSBAG V2.0\n"
OP_MSG_DATA = 0x02
OP_CHUNK = 0x05
OP_CONNECTION = 0x07

# 相机图像 topic 一律跳过，不解析、不显示
CAMERA_TYPES = (b"sensor_msgs/Image", b"sensor_msgs/CompressedImage")

BUILTIN = {
    "bool": ("?", 1),
    "int8": ("b", 1),
    "uint8": ("B", 1),
    "int16": ("h", 2),
    "uint16": ("H", 2),
    "int32": ("i", 4),
    "uint32": ("I", 4),
    "int64": ("q", 8),
    "uint64": ("Q", 8),
    "float32": ("f", 4),
    "float64": ("d", 8),
}


def parse_kv(buf):
    """解析 key=value 字段序列。"""
    fields = {}
    off = 0
    while off + 4 <= len(buf):
        size = struct.unpack_from("<I", buf, off)[0]
        off += 4
        if size == 0 or off + size > len(buf):
            break
        key, sep, value = buf[off:off + size].partition(b"=")
        off += size
        if sep:
            fields[key.decode("ascii", "replace")] = value
    return fields


def read_record(stream):
    """读一条记录，返回 (header, data)；到文件尾返回 None。"""
    raw = stream.read(4)
    if len(raw) != 4:
        return None
    header = parse_kv(stream.read(struct.unpack("<I", raw)[0]))
    raw = stream.read(4)
    if len(raw) != 4:
        return None
    data = stream.read(struct.unpack("<I", raw)[0])
    return (header, data) if len(data) == struct.unpack("<I", raw)[0] else None


def decompress_chunk(header, data):
    """按 chunk 头部声明的 compression 解压 chunk 数据。"""
    compression = header.get("compression", b"none").decode("ascii", "replace")
    if compression == "none":
        return data
    if compression == "bz2":
        return bz2.decompress(data)
    if compression == "lz4":
        import lz4.frame
        return lz4.frame.decompress(data)
    raise ValueError("不支持的压缩格式: %s" % compression)


def conn_id(header):
    """取记录 header 中的连接 id。"""
    return struct.unpack("<I", header["conn"])[0]


def is_camera_conn(conn):
    """判断连接是否为相机图像。"""
    return conn.get("type", b"") in CAMERA_TYPES


def scan_bag(bag_path):
    """顺序遍历 bag，产出 ("conn", id, 字段) 或 ("msg", id, (secs, nsecs, 数据))。"""
    ignored = set()
    with open(bag_path, "rb") as f:
        if f.read(len(MAGIC)) != MAGIC:
            raise ValueError("不是 ROS bag v2.0 文件: %s" % bag_path)
        read_record(f)
        while True:
            rec = read_record(f)
            if rec is None:
                break
            header, data = rec
            op = header.get("op", b"\x00")[0]
            if op == OP_CHUNK:
                inner = io.BytesIO(decompress_chunk(header, data))
                while True:
                    irec = read_record(inner)
                    if irec is None:
                        break
                    iheader, idata = irec
                    iop = iheader.get("op", b"\x00")[0]
                    if iop == OP_CONNECTION:
                        fields = parse_kv(idata)
                        cid = conn_id(iheader)
                        if is_camera_conn(fields):
                            ignored.add(cid)
                            continue
                        yield "conn", cid, fields
                    elif iop == OP_MSG_DATA:
                        cid = conn_id(iheader)
                        if cid in ignored:
                            continue
                        yield "msg", cid, struct.unpack("<II", iheader["time"]) + (idata,)
            elif op == OP_CONNECTION:
                fields = parse_kv(data)
                cid = conn_id(header)
                if is_camera_conn(fields):
                    ignored.add(cid)
                    continue
                yield "conn", cid, fields


def iter_connections(bag_path):
    """产出 (连接 id, 连接字段)。"""
    for kind, cid, payload in scan_bag(bag_path):
        if kind == "conn":
            yield cid, payload


def iter_messages(bag_path):
    """产出 (连接 id, (secs, nsecs, 消息字节))。"""
    for kind, cid, payload in scan_bag(bag_path):
        if kind == "msg":
            yield cid, payload


def parse_field_line(line):
    """解析一行 .msg，返回 (类型, 数组长度, 字段名)；常量行或空行返回 None。"""
    line = line.split("#", 1)[0].strip()
    tokens = line.split()
    if len(tokens) < 2 or "=" in tokens[1]:
        return None
    type_str, name = tokens[0], tokens[1]
    arr_len = None
    if type_str.endswith("]"):
        type_str, _, count = type_str[:-1].partition("[")
        arr_len = int(count) if count.strip() else -1
    return type_str, arr_len, name


def parse_fields(lines):
    """把多行 .msg 转成字段列表。"""
    fields = []
    for line in lines:
        field = parse_field_line(line)
        if field:
            fields.append(field)
    return fields


def parse_message_definition(main_type, text):
    """把 message_definition 文本拆成 {类型名: 字段列表}。"""
    sections = [[]]
    for line in text.replace("\r\n", "\n").split("\n"):
        if line.startswith("=" * 10):
            sections.append([])
        else:
            sections[-1].append(line)

    defs = {main_type: parse_fields(sections[0])}
    for sec in sections[1:]:
        lines = [line for line in sec if line.strip()]
        if lines and lines[0].strip().startswith("MSG:"):
            defs[lines[0].strip()[4:].strip()] = parse_fields(lines[1:])
    return defs


def resolve(defs, type_str):
    """按全名或末段名找到类型定义。"""
    if type_str in defs:
        return defs[type_str]
    for name, fields in defs.items():
        if name.split("/")[-1] == type_str:
            return fields
    raise ValueError("找不到消息定义: %s" % type_str)


def read_string(buf, off):
    """读一个 string，返回 (字符串, 新偏移)。"""
    size = struct.unpack_from("<I", buf, off)[0]
    off += 4
    return buf[off:off + size].decode("utf-8", "replace"), off + size


def read_count(arr_len, buf, off):
    """读数组元素个数，返回 (个数, 新偏移)。"""
    if arr_len == -1:
        return struct.unpack_from("<I", buf, off)[0], off + 4
    return arr_len, off


def deserialize(defs, fields, buf, off=0):
    """按字段表反序列化，返回 (dict, 结束偏移)。"""
    obj = {}
    for type_str, arr_len, name in fields:
        if type_str in ("time", "duration"):
            fmt = "<II" if type_str == "time" else "<ii"
            secs, nsecs = struct.unpack_from(fmt, buf, off)
            off += 8
            obj[name] = {"secs": secs, "nsecs": nsecs}
        elif type_str in BUILTIN:
            code, size = BUILTIN[type_str]
            if arr_len is None:
                obj[name] = struct.unpack_from("<" + code, buf, off)[0]
                off += size
            else:
                count, off = read_count(arr_len, buf, off)
                values = struct.unpack_from("<%d%s" % (count, code), buf, off) if count else ()
                if type_str in ("uint8", "int8"):
                    obj[name] = bytes(value & 0xFF for value in values)
                else:
                    obj[name] = list(values)
                off += count * size
        elif type_str == "string":
            if arr_len is None:
                obj[name], off = read_string(buf, off)
            else:
                count, off = read_count(arr_len, buf, off)
                obj[name] = []
                for _ in range(count):
                    value, off = read_string(buf, off)
                    obj[name].append(value)
        else:
            sub = resolve(defs, type_str)
            if arr_len is None:
                obj[name], off = deserialize(defs, sub, buf, off)
            else:
                count, off = read_count(arr_len, buf, off)
                obj[name] = []
                for _ in range(count):
                    value, off = deserialize(defs, sub, buf, off)
                    obj[name].append(value)
    return obj, off


def flatten(prefix, value, out):
    """把嵌套结构摊平成 a.b、a[i] 形式的列。"""
    if isinstance(value, dict):
        for key, item in value.items():
            flatten("%s.%s" % (prefix, key) if prefix else key, item, out)
    elif isinstance(value, (list, tuple)):
        for i, item in enumerate(value):
            flatten("%s[%d]" % (prefix, i), item, out)
    else:
        out[prefix] = value


def fmt_value(value):
    """把值转成 CSV 单元格文本。"""
    if isinstance(value, bytes):
        return value.hex()
    if isinstance(value, bool):
        return "1" if value else "0"
    return repr(value) if isinstance(value, float) else str(value)


def decode_text(raw):
    """bytes 转文本。"""
    return raw.decode("utf-8", "replace")


def is_blank(value):
    """判断值是否为 0 或空。"""
    return value is None or value == "" or value == b"" or value == 0


def list_topics(bag_path):
    """返回 [(topic, 消息类型)]。"""
    topics = {}
    for _, conn in iter_connections(bag_path):
        topics[decode_text(conn.get("topic", b""))] = decode_text(conn.get("type", b""))
    return sorted(topics.items())


def dump_topic(bag_path, topic, out_path, max_msgs=0, drop_blank=False, on_progress=None):
    """解析 topic 并写成 CSV，返回统计信息 dict。"""
    conns = set()
    definitions = {}
    main_type = None
    for cid, conn in iter_connections(bag_path):
        if decode_text(conn.get("topic", b"")) != topic:
            continue
        conns.add(cid)
        if main_type is None:
            main_type = decode_text(conn.get("type", b""))
            definitions = parse_message_definition(
                main_type, decode_text(conn.get("message_definition", b"")))

    if not conns:
        raise ValueError("找不到 topic: %s" % topic)
    if not definitions:
        raise ValueError("connection 中缺少 message_definition")

    rows = []
    misaligned = 0
    for cid, (secs, nsecs, raw) in iter_messages(bag_path):
        if cid not in conns:
            continue
        msg, off = deserialize(definitions, definitions[main_type], raw)
        misaligned += off != len(raw)
        row = {}
        flatten("", msg, row)
        row["_bag_time"] = secs + nsecs * 1e-9
        rows.append(row)
        if on_progress and len(rows) % 200 == 0:
            on_progress(len(rows))
        if max_msgs and len(rows) >= max_msgs:
            break

    if not rows:
        raise ValueError("没有解析到消息")
    if on_progress:
        on_progress(len(rows))

    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    cols = []
    seen = set()
    for row in rows:
        for col in row:
            if col not in seen:
                seen.add(col)
                cols.append(col)
    total_cols = len(cols)
    if drop_blank:
        head = rows[:200]
        cols = [c for c in cols if any(not is_blank(row.get(c)) for row in head)]
    with open(out_path, "w", encoding="utf-8", newline="") as f:
        f.write(",".join(cols) + "\n")
        for row in rows:
            f.write(",".join(fmt_value(row.get(c, "")) for c in cols) + "\n")

    return {
        "topic": topic,
        "type": main_type,
        "messages": len(rows),
        "columns": len(cols),
        "dropped": total_cols - len(cols),
        "misaligned": misaligned,
        "out_path": out_path,
        "first_time": rows[0]["_bag_time"],
        "last_time": rows[-1]["_bag_time"],
    }
