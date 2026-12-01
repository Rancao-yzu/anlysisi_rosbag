#pragma once

#include <functional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace bag {

struct TopicInfo {
  std::string type;
  std::string definition;
};

/// 返回按 topic 名排序的 [(topic, (消息类型, message_definition))]。
std::vector<std::pair<std::string, TopicInfo>> scanTopics(const std::string& bagPath);

struct ConvertStats {
  std::string topic;
  std::string type;
  std::string outPath;
  long long messages = 0;
  long long columns = 0;
  long long dropped = 0;
  long long misaligned = 0;
  double firstTime = 0.0;
  double lastTime = 0.0;
};

/// 解析 topic 并写成 CSV；selected 为选中的字段路径集合，nullptr 表示全部输出。
ConvertStats dumpTopic(const std::string& bagPath, const std::string& topic,
                       const std::string& outPath, long long maxMsgs = 0,
                       bool dropBlank = false,
                       const std::set<std::string>* selected = nullptr,
                       const std::function<void(long long)>& onProgress = nullptr);

}  // namespace bag
