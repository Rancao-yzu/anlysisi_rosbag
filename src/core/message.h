#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace bag {

// 数组长度标记：kNotArray 非数组，-1 变长数组，>=0 定长数组
constexpr int kNotArray = -2;

enum class TypeCode {
  Bool, Int8, UInt8, Int16, UInt16, Int32, UInt32, Int64, UInt64,
  Float32, Float64, String, Time, Duration, Message,
};

struct FieldSpec {
  std::string type;             // 原始类型名，如 "float64"、"std_msgs/Header"
  std::string name;             // 字段名
  int arrayLen = kNotArray;     // kNotArray 非数组，-1 变长，>=0 定长
  TypeCode code = TypeCode::Message;  // 预处理后的类型，避免解码时反复比较字符串
};

struct Definition {
  std::string name;                 // 类型全名，如 std_msgs/Header
  std::vector<FieldSpec> fields;
};

using DefinitionMap = std::vector<Definition>;

/// 把 message_definition 文本拆成 {类型名: 字段列表}。
DefinitionMap parseMessageDefinition(const std::string& mainType, const std::string& text);

/// 按全名或末段名找到类型定义。
const std::vector<FieldSpec>& resolve(const DefinitionMap& defs, const std::string& type);

/// 按全名或末段名找到类型全名；找不到返回空串。
std::string resolveName(const DefinitionMap& defs, const std::string& type);

bool isBuiltinType(const std::string& type);

/// 界面用的字段树节点；有子节点的节点参与三态勾选。
struct FieldNode {
  std::string decl;   // 显示在“类型”列，如 "float64[3]"
  std::string name;   // 字段名
  bool hasChildren = false;
  std::vector<FieldNode> children;
};

std::vector<FieldNode> buildFieldTree(const DefinitionMap& defs, const std::string& typeName,
                                      std::vector<std::string> seen = {});

/// 预编译后的解码树，避免每条消息重复做类型名查找。
struct DecodeField {
  std::string name;             // 字段名
  int arrayLen = kNotArray;     // 数组信息，含义同 FieldSpec
  TypeCode code = TypeCode::Message;
  std::vector<DecodeField> children;  // 仅自定义消息类型有
};

std::vector<DecodeField> compileFields(const DefinitionMap& defs, const std::string& typeName);

/// 每读到一个叶子字段回调一次：扁平化路径、CSV 文本、是否为空值（0 / 空）。
using EmitFn = std::function<void(const std::string& path, const std::string& text, bool blank)>;

/// 按定义反序列化并扁平化输出；返回读取偏移是否正好等于数据长度。
bool decodeMessage(const std::vector<DecodeField>& fields, const char* data, size_t size,
                   const EmitFn& emit, bool withText = true);

/// 与 Python repr(float) 一致的文本（最短可回转表示）。
std::string reprDouble(double value);

}  // namespace bag
