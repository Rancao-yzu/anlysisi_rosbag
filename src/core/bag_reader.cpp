// bag 文件读取层：只负责把 bag 文件拆成“连接记录”和“消息记录”，不关心消息内容。
//
//   [4 字节 headerLen][header 字段区][4 字节 dataLen][data]
//
// header 字段区是若干个 [4 字节 len]["key=value"] 串，其中 "op" 决定记录类型：
//   0x03 BAG_HEADER  文件元信息（本题无用，直接跳过）
//   0x05 CHUNK       一块数据，里面又是若干条记录；可能被 bz2 / lz4 压缩
//   0x07 CONNECTION  一条连接：topic 名、消息类型、完整的 .msg 定义文本
//   0x02 MESSAGE     一条消息：conn（连接 id）、time（戳）、data（待反序列化的字节）
//
// 相机图像 topic 会被跳过，避免把大量图像字节当成普通消息解析。

#include "core/bag_reader.h"

#include <bzlib.h>
#include <lz4frame.h>

#ifdef _WIN32
// Windows 用 CreateFileMapping 做等效的文件映射；NOMINMAX 防止 windows.h 的 min/max 宏污染标准库。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <cstring>
#include <set>
#include <stdexcept>
#include <vector>

namespace bag {
namespace {

constexpr char kMagic[] = "#ROSBAG V2.0\n";
constexpr size_t kMagicLen = sizeof(kMagic) - 1;
constexpr uint8_t kOpMsgData = 0x02;
constexpr uint8_t kOpChunk = 0x05;
constexpr uint8_t kOpConnection = 0x07;

/// 读 4 字节小端整数（bag 里所有长度、op、conn、time 都是这个格式）。
uint32_t readU32(const char* p) {
  uint32_t value;
  std::memcpy(&value, p, sizeof(value));
  return value;
}

/// 记录 header 里我们关心的字段，其余字段（seq、md5sum 等）直接忽略。
struct Header {
  uint8_t op = 0;           // 记录类型
  bool hasConn = false;     // 是否带 conn 字段（CONNECTION / MESSAGE 记录才有）
  uint32_t conn = 0;        // 连接 id，用来把消息对应回它的 topic
  bool hasTime = false;     // 是否带 time 字段（只有 MESSAGE 记录有）
  uint32_t secs = 0;        // 消息时间戳（秒）
  uint32_t nsecs = 0;       // 消息时间戳（纳秒）
  std::string compression;  // 仅 CHUNK 记录有："none" / "bz2" / "lz4"
};

/// 在内存块上顺序读取的游标。
struct Cursor {
  const char* p;
  const char* end;

  size_t left() const { return static_cast<size_t>(end - p); }
};

/// 比较 header 里的 key 是否是 name（key 没有结尾 '\0'，不能用 strcmp）。
bool keyIs(const char* key, size_t keyLen, const char* name) {
  return keyLen == std::strlen(name) && std::memcmp(key, name, keyLen) == 0;
}

/// 读一条记录；到文件尾或数据不完整返回 false。
/// 成功时 header 为解析出的字段，data/dataLen 指向记录数据区（指向原缓冲区，不拷贝）。
bool readRecord(Cursor& cursor, Header& header, const char*& data, size_t& dataLen) {
  if (cursor.left() < 4) {
    return false;
  }
  uint32_t headerLen = readU32(cursor.p);
  cursor.p += 4;
  if (cursor.left() < headerLen) {
    return false;
  }

  header = Header();
  const char* hp = cursor.p;
  const char* hend = cursor.p + headerLen;
  cursor.p = hend;
  // 逐条扫描 header 字段区：每条都是 [4 字节长度]["key=value"]，不认识的 key 直接跳过
  while (hp + 4 <= hend) {
    uint32_t fieldLen = readU32(hp);
    hp += 4;
    if (fieldLen == 0 || hp + fieldLen > hend) {
      break;
    }
    const char* eq = static_cast<const char*>(std::memchr(hp, '=', fieldLen));
    if (eq != nullptr) {
      size_t keyLen = static_cast<size_t>(eq - hp);
      const char* value = eq + 1;
      size_t valueLen = fieldLen - keyLen - 1;
      if (keyIs(hp, keyLen, "op") && valueLen >= 1) {
        header.op = static_cast<uint8_t>(value[0]);
      } else if (keyIs(hp, keyLen, "conn") && valueLen >= 4) {
        header.hasConn = true;
        header.conn = readU32(value);
      } else if (keyIs(hp, keyLen, "time") && valueLen >= 8) {
        // time 字段是 8 字节：前 4 字节秒，后 4 字节纳秒
        header.hasTime = true;
        header.secs = readU32(value);
        header.nsecs = readU32(value + 4);
      } else if (keyIs(hp, keyLen, "compression")) {
        header.compression.assign(value, valueLen);
      }
    }
    hp += fieldLen;
  }

  // header 之后是 data 区：同样是 [4 字节长度][数据]
  if (cursor.left() < 4) {
    return false;
  }
  uint32_t size = readU32(cursor.p);
  cursor.p += 4;
  if (cursor.left() < size) {
    return false;
  }
  data = cursor.p;
  dataLen = size;
  cursor.p += size;
  return true;
}

/// CONNECTION 的 data 本身就是 key=value 序列，包含 topic / type / message_definition。
void parseConnectionData(const char* data, size_t size, Connection& conn) {
  size_t off = 0;
  while (off + 4 <= size) {
    uint32_t fieldLen = readU32(data + off);
    off += 4;
    if (fieldLen == 0 || off + fieldLen > size) {
      break;
    }
    const char* field = data + off;
    off += fieldLen;
    const char* eq = static_cast<const char*>(std::memchr(field, '=', fieldLen));
    if (eq == nullptr) {
      continue;
    }
    size_t keyLen = static_cast<size_t>(eq - field);
    const char* value = eq + 1;
    size_t valueLen = fieldLen - keyLen - 1;
    if (keyIs(field, keyLen, "topic")) {
      conn.topic.assign(value, valueLen);
    } else if (keyIs(field, keyLen, "type")) {
      conn.type.assign(value, valueLen);
    } else if (keyIs(field, keyLen, "message_definition")) {
      conn.definition.assign(value, valueLen);
    }
  }
}

/// 相机图像数据量极大且几乎没人会转 CSV，直接整条连接跳过。
bool isCameraType(const std::string& type) {
  return type == "sensor_msgs/Image" || type == "sensor_msgs/CompressedImage";
}

/// bz2 解压：流式解压到内存字符串，每轮输出 128KB。
std::string bunzip(const char* data, size_t size) {
  bz_stream stream{};
  int rc = BZ2_bzDecompressInit(&stream, 0, 0);
  if (rc != BZ_OK) {
    throw std::runtime_error("bz2 解压初始化失败");
  }
  stream.next_in = const_cast<char*>(data);
  stream.avail_in = static_cast<unsigned>(size);

  std::string out;
  std::vector<char> buffer(1 << 17);
  try {
    for (;;) {
      stream.next_out = buffer.data();
      stream.avail_out = static_cast<unsigned>(buffer.size());
      rc = BZ2_bzDecompress(&stream);
      out.append(buffer.data(), buffer.size() - stream.avail_out);
      if (rc == BZ_STREAM_END) {
        break;
      }
      if (rc != BZ_OK) {
        throw std::runtime_error("bz2 解压失败");
      }
      if (stream.avail_in == 0 && stream.avail_out != 0) {
        throw std::runtime_error("bz2 数据不完整");
      }
    }
  } catch (...) {
    BZ2_bzDecompressEnd(&stream);
    throw;
  }
  BZ2_bzDecompressEnd(&stream);
  return out;
}

/// lz4 解压：同样是流式喂数据。返回值 0 表示整个帧解完。
std::string unlz4(const char* data, size_t size) {
  LZ4F_dctx* ctx = nullptr;
  if (LZ4F_isError(LZ4F_createDecompressionContext(&ctx, LZ4F_VERSION))) {
    throw std::runtime_error("lz4 解压初始化失败");
  }

  std::string out;
  std::vector<char> buffer(1 << 17);
  size_t srcPos = 0;
  try {
    for (;;) {
      size_t dstSize = buffer.size();
      size_t srcSize = size - srcPos;
      size_t rc = LZ4F_decompress(ctx, buffer.data(), &dstSize, data + srcPos, &srcSize, nullptr);
      if (LZ4F_isError(rc)) {
        throw std::runtime_error(std::string("lz4 解压失败: ") + LZ4F_getErrorName(rc));
      }
      out.append(buffer.data(), dstSize);
      srcPos += srcSize;
      if (rc == 0) {
        break;
      }
      if (srcSize == 0 && dstSize == 0) {
        throw std::runtime_error("lz4 数据不完整");
      }
    }
  } catch (...) {
    LZ4F_freeDecompressionContext(ctx);
    throw;
  }
  LZ4F_freeDecompressionContext(ctx);
  return out;
}

/// 按 CHUNK header 声明的 compression 选择解压方式，返回解压后的整块数据。
std::string decompressChunk(const Header& header, const char* data, size_t size) {
  if (header.compression.empty() || header.compression == "none") {
    return std::string(data, size);
  }
  if (header.compression == "bz2") {
    return bunzip(data, size);
  }
  if (header.compression == "lz4") {
    return unlz4(data, size);
  }
  throw std::runtime_error("不支持的压缩格式: " + header.compression);
}

#ifdef _WIN32
/// 界面传来的路径是 UTF-8（QString::toStdString），CreateFileW 需要 UTF-16。
std::wstring utf8ToWide(const std::string& text) {
  if (text.empty()) {
    return std::wstring();
  }
  int len = ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                  nullptr, 0);
  if (len <= 0) {
    return std::wstring();
  }
  std::wstring wide(static_cast<size_t>(len), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &wide[0], len);
  return wide;
}
#endif

/// 把整个 bag 映射进地址空间：读大文件时不用 read() 拷贝，也不占额外内存。
/// Windows 用 CreateFileMapping/MapViewOfFile，其他平台用 mmap。
class MappedFile {
 public:
  explicit MappedFile(const std::string& path) {
#ifdef _WIN32
    file_ = ::CreateFileW(utf8ToWide(path).c_str(), GENERIC_READ, FILE_SHARE_READ,
                          nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file_ == INVALID_HANDLE_VALUE) {
      throw std::runtime_error("无法打开 bag 文件: " + path);
    }
    LARGE_INTEGER fileSize{};
    if (!::GetFileSizeEx(file_, &fileSize)) {
      ::CloseHandle(file_);
      file_ = INVALID_HANDLE_VALUE;
      throw std::runtime_error("无法读取 bag 文件: " + path);
    }
    size_ = static_cast<size_t>(fileSize.QuadPart);
    if (size_ > 0) {
      mapping_ = ::CreateFileMappingW(file_, nullptr, PAGE_READONLY, 0, 0, nullptr);
      if (mapping_ == nullptr) {
        ::CloseHandle(file_);
        file_ = INVALID_HANDLE_VALUE;
        throw std::runtime_error("无法映射 bag 文件: " + path);
      }
      void* ptr = ::MapViewOfFile(mapping_, FILE_MAP_READ, 0, 0, 0);
      if (ptr == nullptr) {
        ::CloseHandle(mapping_);
        ::CloseHandle(file_);
        mapping_ = nullptr;
        file_ = INVALID_HANDLE_VALUE;
        throw std::runtime_error("无法映射 bag 文件: " + path);
      }
      data_ = static_cast<const char*>(ptr);
    }
#else
    fd_ = ::open(path.c_str(), O_RDONLY);
    if (fd_ < 0) {
      throw std::runtime_error("无法打开 bag 文件: " + path);
    }
    struct stat info;
    if (::fstat(fd_, &info) != 0) {
      ::close(fd_);
      fd_ = -1;
      throw std::runtime_error("无法读取 bag 文件: " + path);
    }
    size_ = static_cast<size_t>(info.st_size);
    if (size_ > 0) {
      void* ptr = ::mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd_, 0);
      if (ptr == MAP_FAILED) {
        ::close(fd_);
        fd_ = -1;
        throw std::runtime_error("无法映射 bag 文件: " + path);
      }
      data_ = static_cast<const char*>(ptr);
    }
#endif
  }

  ~MappedFile() {
#ifdef _WIN32
    if (data_ != nullptr) {
      ::UnmapViewOfFile(data_);
    }
    if (mapping_ != nullptr) {
      ::CloseHandle(mapping_);
    }
    if (file_ != INVALID_HANDLE_VALUE) {
      ::CloseHandle(file_);
    }
#else
    if (data_ != nullptr) {
      ::munmap(const_cast<char*>(data_), size_);
    }
    if (fd_ >= 0) {
      ::close(fd_);
    }
#endif
  }

  MappedFile(const MappedFile&) = delete;
  MappedFile& operator=(const MappedFile&) = delete;

  const char* data() const { return data_; }
  size_t size() const { return size_; }

 private:
#ifdef _WIN32
  HANDLE file_ = INVALID_HANDLE_VALUE;
  HANDLE mapping_ = nullptr;
#else
  int fd_ = -1;
#endif
  const char* data_ = nullptr;
  size_t size_ = 0;
};

}  // namespace

/// 顺序扫描整个 bag：每遇到 CONNECTION 回调 onConnection，每遇到 MESSAGE 回调 onMessage。
/// onMessage 返回 false 可提前结束扫描（例如已读够 max_msgs）。
void scanBag(const std::string& path, const ConnectionCallback& onConnection,
             const MessageCallback& onMessage) {
  MappedFile file(path);
  if (file.size() < kMagicLen || std::memcmp(file.data(), kMagic, kMagicLen) != 0) {
    throw std::runtime_error("不是 ROS bag v2.0 文件: " + path);
  }

  Cursor cursor{file.data() + kMagicLen, file.data() + file.size()};
  Header header;
  const char* data = nullptr;
  size_t dataLen = 0;
  readRecord(cursor, header, data, dataLen);  // 丢弃 BAG_HEADER

  // 记录被跳过的连接 id（相机）。CONNECTION 记录可能出现在第一条消息之后，
  // 所以用集合记下来，后续消息按 id 过滤。
  std::set<uint32_t> ignored;
  bool stopped = false;
  while (!stopped && readRecord(cursor, header, data, dataLen)) {
    if (header.op == kOpChunk) {
      // CHUNK 内部还是完整的记录流，先解压再递归读一遍
      std::string chunk = decompressChunk(header, data, dataLen);
      Cursor inner{chunk.data(), chunk.data() + chunk.size()};
      Header innerHeader;
      const char* innerData = nullptr;
      size_t innerLen = 0;
      while (readRecord(inner, innerHeader, innerData, innerLen)) {
        if (innerHeader.op == kOpConnection) {
          if (!innerHeader.hasConn) {
            continue;
          }
          Connection conn;
          parseConnectionData(innerData, innerLen, conn);
          if (isCameraType(conn.type)) {
            ignored.insert(innerHeader.conn);
            continue;
          }
          onConnection(innerHeader.conn, conn);
        } else if (innerHeader.op == kOpMsgData) {
          if (!innerHeader.hasConn || ignored.count(innerHeader.conn) != 0) {
            continue;
          }
          if (!onMessage(innerHeader.conn, innerHeader.secs, innerHeader.nsecs, innerData, innerLen)) {
            stopped = true;
            break;
          }
        }
      }
    } else if (header.op == kOpConnection) {
      // 未压缩的小 bag 里，CONNECTION 也可能直接出现在顶层
      if (!header.hasConn) {
        continue;
      }
      Connection conn;
      parseConnectionData(data, dataLen, conn);
      if (isCameraType(conn.type)) {
        ignored.insert(header.conn);
        continue;
      }
      onConnection(header.conn, conn);
    }
  }
}

}  // namespace bag
