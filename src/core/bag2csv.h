#pragma once

#include <functional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace bag {

struct TopicInfo {
  std::string type;        // 消息类型，如 sensor_msgs/PointCloud2
  std::string definition;  // 完整 .msg 定义文本（含依赖类型）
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

/// 解析 topic 并写成 CSV。
///   maxMsgs      最多读取多少条消息，0 表示全部
///   dropBlank    是否丢掉“所有消息里都为 0 / 空”的列
///   selected     勾选的字段路径集合，nullptr 表示全部输出
///   onProgress   每 200 条回调一次已处理条数（在调用线程执行）
ConvertStats dumpTopic(const std::string& bagPath, const std::string& topic,
                       const std::string& outPath, long long maxMsgs = 0,
                       bool dropBlank = false,
                       const std::set<std::string>* selected = nullptr,
                       const std::function<void(long long)>& onProgress = nullptr);

}  // namespace bag
