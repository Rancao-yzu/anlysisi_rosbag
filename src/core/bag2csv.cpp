// CSV 导出层：把某个 topic 的所有消息解析成一张宽表。
//
// 为什么要扫两遍 bag：
//   CSV 的表头（有哪些列）只有把“第一条消息”解析完才知道，而且不同消息的
//   字段可能不完全一样（变长数组长度不同、可选字段缺失），所以列集合要扫完
//   所有消息才能确定；同时“不输出全 0 列”也需要先知道每一列是否出现过非 0 值。
//   第一遍只收集列名和非空标记，第二遍才真正写行。
//
// 这样做的好处是内存里只保留“一行”的单元格，宽消息（上万列）也不会把整张
// 表攒在内存里。

#include "core/bag2csv.h"

#include "core/bag_reader.h"
#include "core/message.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <unordered_map>

namespace bag {
namespace {

/// 判断扁平化后的列 col 是否属于用户勾选的字段路径之一。
/// 勾选 "a" 应该同时命中 "a"、"a.b"、"a[0].b"，但不能误命中 "ab"。
bool isSelected(const std::string& col, const std::set<std::string>& selected) {
  for (const auto& path : selected) {
    if (col == path) {
      return true;
    }
    if (col.size() > path.size() && col.compare(0, path.size(), path) == 0) {
      char next = col[path.size()];
      if (next == '.' || next == '[') {
        return true;
      }
    }
  }
  return false;
}

}  // namespace

/// 扫描所有连接记录，列出 topic（同名 topic 只保留第一次见到的定义）。
std::vector<std::pair<std::string, TopicInfo>> scanTopics(const std::string& bagPath) {
  std::vector<std::pair<std::string, TopicInfo>> topics;
  std::unordered_map<std::string, size_t> index;
  scanBag(
      bagPath,
      [&](uint32_t, const Connection& conn) {
        if (index.count(conn.topic) != 0) {
          return;
        }
        index.emplace(conn.topic, topics.size());
        topics.push_back({conn.topic, TopicInfo{conn.type, conn.definition}});
      },
      [](uint32_t, uint32_t, uint32_t, const char*, size_t) { return true; });
  std::sort(topics.begin(), topics.end(),
            [](const std::pair<std::string, TopicInfo>& a,
               const std::pair<std::string, TopicInfo>& b) { return a.first < b.first; });
  return topics;
}

/// 第 0 遍：先只扫连接记录，拿到这个 topic 的所有连接 id 和消息定义。
/// 同一个 topic 可能因为 bag 分段/重录而对应多个连接 id，所以用集合收集。
ConvertStats dumpTopic(const std::string& bagPath, const std::string& topic,
                       const std::string& outPath, long long maxMsgs, bool dropBlank,
                       const std::set<std::string>* selected,
                       const std::function<void(long long)>& onProgress) {
  std::set<uint32_t> conns;
  bool firstConn = true;
  std::string mainType;
  DefinitionMap definitions;
  scanBag(
      bagPath,
      [&](uint32_t id, const Connection& conn) {
        if (conn.topic != topic) {
          return;
        }
        conns.insert(id);
        if (firstConn) {
          firstConn = false;
          mainType = conn.type;
          definitions = parseMessageDefinition(mainType, conn.definition);
        }
      },
      [](uint32_t, uint32_t, uint32_t, const char*, size_t) { return true; });

  if (conns.empty()) {
    throw std::runtime_error("找不到 topic: " + topic);
  }
  if (definitions.empty()) {
    throw std::runtime_error("connection 中缺少 message_definition");
  }

  // 编译成解码树，后面两遍扫描都复用它
  const std::vector<DecodeField> fields = compileFields(definitions, mainType);

  // 第一遍：只收集列名、非空标记和时间范围。
  // cols 按“第一次出现的顺序”排列，列顺序和 Python 版一致。
  std::vector<std::string> cols;
  std::vector<bool> nonblank;
  std::unordered_map<std::string, size_t> colIndex;
  long long count = 0;
  long long misaligned = 0;
  double firstTime = 0.0;
  double lastTime = 0.0;
  bool hasTime = false;

  // 第一遍的解码回调：withText=false 表示不需要生成文本，只要列名和 blank 标记。
  // nonblank 初始为“本条消息该列非空”，之后任意一条非空就锁定为 true。
  const EmitFn collect = [&](const std::string& path, const std::string&, bool blank) {
    auto it = colIndex.find(path);
    if (it == colIndex.end()) {
      colIndex.emplace(path, cols.size());
      cols.push_back(path);
      nonblank.push_back(!blank);
    } else if (!blank) {
      nonblank[it->second] = true;
    }
  };

  scanBag(
      bagPath, [](uint32_t, const Connection&) {},
      [&](uint32_t id, uint32_t secs, uint32_t nsecs, const char* data, size_t size) {
        if (conns.count(id) == 0) {
          return true;
        }
        if (!decodeMessage(fields, data, size, collect, false)) {
          ++misaligned;
        }
        ++count;
        double bagTime = secs + nsecs * 1e-9;
        if (!hasTime) {
          firstTime = bagTime;
          hasTime = true;
        }
        lastTime = bagTime;
        if (onProgress && count % 200 == 0) {
          onProgress(count);
        }
        return !(maxMsgs && count >= maxMsgs);
      });

  if (count == 0) {
    throw std::runtime_error("没有解析到消息");
  }
  if (onProgress) {
    onProgress(count);
  }

  if (selected != nullptr) {
    // 先按用户勾选的字段过滤，再按“全空列”过滤：
    // dropped 统计的是“因为全 0 被丢掉的列”，只算用户选中范围内的列。
    std::vector<std::string> filtered;
    for (const auto& col : cols) {
      if (isSelected(col, *selected)) {
        filtered.push_back(col);
      }
    }
    cols.swap(filtered);
    if (cols.empty()) {
      throw std::runtime_error("选中的字段没有解析到数据");
    }
  }
  const size_t totalCols = cols.size();
  if (dropBlank) {
    std::vector<std::string> kept;
    kept.reserve(cols.size());
    for (const auto& col : cols) {
      auto it = colIndex.find(col);
      if (it != colIndex.end() && nonblank[it->second]) {
        kept.push_back(col);
      }
    }
    cols.swap(kept);
  }
  const size_t keptCols = cols.size();
  cols.emplace_back("_bag_time");  // 最后追加一列：消息在 bag 里的时间戳

  // 第二遍：逐条写入，不保留历史行。
  // 路径变换由 STL 做（兼容相对路径），目录不存在则自动创建。
  std::filesystem::path absolute = std::filesystem::absolute(outPath);
  if (absolute.has_parent_path()) {
    std::filesystem::create_directories(absolute.parent_path());
  }
  FILE* file = std::fopen(outPath.c_str(), "wb");
  if (file == nullptr) {
    throw std::runtime_error("无法写入输出文件: " + outPath);
  }
  std::setvbuf(file, nullptr, _IOFBF, 1 << 20);

  // 自己维护一个 8MB 的内存缓冲，攒够再 fwrite，避免每条消息都触发一次系统调用
  std::string buffer;
  buffer.reserve(1 << 20);
  // 先写表头
  for (size_t i = 0; i < cols.size(); ++i) {
    if (i != 0) {
      buffer.push_back(',');
    }
    buffer += cols[i];
  }
  buffer.push_back('\n');

  // 列名 → 输出列下标（不含 _bag_time，它单独追加）
  std::unordered_map<std::string, size_t> outIndex;
  for (size_t i = 0; i + 1 < cols.size(); ++i) {
    outIndex.emplace(cols[i], i);
  }
  // row 复用同一个 vector：每条消息先清空再填，避免反复分配
  std::vector<std::string> row(keptCols);
  // 第二遍的解码回调：只把保留下来的列填进 row，丢弃的列直接忽略
  const EmitFn write = [&](const std::string& path, const std::string& text, bool) {
    auto it = outIndex.find(path);
    if (it != outIndex.end()) {
      row[it->second] = text;
    }
  };

  long long written = 0;
  bool writeFailed = false;
  scanBag(
      bagPath, [](uint32_t, const Connection&) {},
      [&](uint32_t id, uint32_t secs, uint32_t nsecs, const char* data, size_t size) {
        if (conns.count(id) == 0) {
          return true;
        }
        for (auto& cell : row) {
          cell.clear();
        }
        decodeMessage(fields, data, size, write, true);
        // 按列顺序拼接，未填的列保持空串
        for (const auto& cell : row) {
          buffer += cell;
          buffer.push_back(',');
        }
        buffer += reprDouble(secs + nsecs * 1e-9);
        buffer.push_back('\n');
        ++written;
        // 缓冲满了就落盘，并清空复用
        if (buffer.size() >= (8u << 20)) {
          if (std::fwrite(buffer.data(), 1, buffer.size(), file) != buffer.size()) {
            writeFailed = true;
            return false;
          }
          buffer.clear();
        }
        return !(maxMsgs && written >= maxMsgs);
      });

  if (!buffer.empty() && std::fwrite(buffer.data(), 1, buffer.size(), file) != buffer.size()) {
    writeFailed = true;
  }
  if (std::fclose(file) != 0) {
    writeFailed = true;
  }
  if (writeFailed) {
    throw std::runtime_error("写入输出文件失败: " + outPath);
  }

  ConvertStats stats;
  stats.topic = topic;
  stats.type = mainType;
  stats.outPath = outPath;
  stats.messages = count;
  stats.columns = static_cast<long long>(cols.size());
  stats.dropped = static_cast<long long>(totalCols - keptCols);
  stats.misaligned = misaligned;
  stats.firstTime = firstTime;
  stats.lastTime = lastTime;
  return stats;
}

}  // namespace bag
