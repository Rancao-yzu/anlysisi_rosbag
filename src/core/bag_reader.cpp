#include "core/bag_reader.h"

#include <bzlib.h>
#include <lz4frame.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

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

/// header / data 长度都是 4 字节小端
uint32_t readU32(const char* p) {
  uint32_t value;
  std::memcpy(&value, p, sizeof(value));
  return value;
}

struct Header {
  uint8_t op = 0;
  bool hasConn = false;
  uint32_t conn = 0;
  bool hasTime = false;
  uint32_t secs = 0;
  uint32_t nsecs = 0;
  std::string compression;
};

struct Cursor {
  const char* p;
  const char* end;

  size_t left() const { return static_cast<size_t>(end - p); }
};

bool keyIs(const char* key, size_t keyLen, const char* name) {
  return keyLen == std::strlen(name) && std::memcmp(key, name, keyLen) == 0;
}

/// 读一条记录；到文件尾或数据不完整返回 false。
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
        header.hasTime = true;
        header.secs = readU32(value);
        header.nsecs = readU32(value + 4);
      } else if (keyIs(hp, keyLen, "compression")) {
        header.compression.assign(value, valueLen);
      }
    }
    hp += fieldLen;
  }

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

/// CONNECTION 的 data 本身就是 key=value 序列。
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

bool isCameraType(const std::string& type) {
  return type == "sensor_msgs/Image" || type == "sensor_msgs/CompressedImage";
}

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

class MappedFile {
 public:
  explicit MappedFile(const std::string& path) {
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
  }

  ~MappedFile() {
    if (data_ != nullptr) {
      ::munmap(const_cast<char*>(data_), size_);
    }
    if (fd_ >= 0) {
      ::close(fd_);
    }
  }

  MappedFile(const MappedFile&) = delete;
  MappedFile& operator=(const MappedFile&) = delete;

  const char* data() const { return data_; }
  size_t size() const { return size_; }

 private:
  int fd_ = -1;
  const char* data_ = nullptr;
  size_t size_ = 0;
};

}  // namespace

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

  std::set<uint32_t> ignored;
  bool stopped = false;
  while (!stopped && readRecord(cursor, header, data, dataLen)) {
    if (header.op == kOpChunk) {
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
