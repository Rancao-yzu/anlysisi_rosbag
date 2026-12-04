#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace bag {

/// CONNECTION 记录里解出的字段（相机图像连接不会回调）。
struct Connection {
  std::string topic;
  std::string type;
  std::string definition;
};

using ConnectionCallback = std::function<void(uint32_t id, const Connection& conn)>;
/// 返回 false 表示停止扫描；data/size 指向已解压的消息字节（不要保存指针）。
using MessageCallback =
    std::function<bool(uint32_t id, uint32_t secs, uint32_t nsecs, const char* data, size_t size)>;

/// 顺序扫描 ROS bag v2.0；只处理 CHUNK / CONNECTION / MESSAGE DATA 记录。
void scanBag(const std::string& path, const ConnectionCallback& onConnection,
             const MessageCallback& onMessage);

}  // namespace bag
