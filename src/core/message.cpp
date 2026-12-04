// 消息定义与反序列化层。
//
// 一个 topic 的 message_definition 文本长这样：
//
//   int32 seq
//   Header header
//   float64[3] position
//   ================================================================================
//   MSG: std_msgs/Header
//   uint32 seq
//   time stamp
//   string frame_id
//
// 第一段是主类型自身的字段，之后每个 "MSG: 类型名" 段是依赖类型的定义。
// 本文件把这段文本解析成字段表，再按字段表把消息字节流反序列化、
// 并把嵌套结构“摊平”成一列一个值的扁平形式（a.b、a[0].c 这种路径）。
//
// 生成的列名和单元格文本与原来的 Python 版逐字节一致，因此浮点格式
// 必须复刻 Python 的 repr()（见 reprDouble）。

#include "core/message.h"

#include <QByteArray>
#include <QLocale>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

namespace bag {
namespace {

constexpr const char* kWhitespace = " \t\r\f\v";

/// 去掉首尾空白。
std::string trim(const std::string& text) {
  size_t begin = text.find_first_not_of(kWhitespace);
  if (begin == std::string::npos) {
    return std::string();
  }
  size_t end = text.find_last_not_of(kWhitespace);
  return text.substr(begin, end - begin + 1);
}

/// 类型名 → 基础类型枚举；不是基础类型就当作自定义消息（TypeCode::Message）。
TypeCode codeOf(const std::string& type) {
  if (type == "bool") return TypeCode::Bool;
  if (type == "int8") return TypeCode::Int8;
  if (type == "uint8") return TypeCode::UInt8;
  if (type == "int16") return TypeCode::Int16;
  if (type == "uint16") return TypeCode::UInt16;
  if (type == "int32") return TypeCode::Int32;
  if (type == "uint32") return TypeCode::UInt32;
  if (type == "int64") return TypeCode::Int64;
  if (type == "uint64") return TypeCode::UInt64;
  if (type == "float32") return TypeCode::Float32;
  if (type == "float64") return TypeCode::Float64;
  if (type == "string") return TypeCode::String;
  if (type == "time") return TypeCode::Time;
  if (type == "duration") return TypeCode::Duration;
  return TypeCode::Message;
}

/// 解析一行 .msg（如 "float64[3] position  # 注释"）；
/// 空行、注释行、常量行（NAME=value）返回 false。
bool parseFieldLine(const std::string& raw, FieldSpec& out) {
  std::string line = raw.substr(0, raw.find('#'));
  line = trim(line);
  // 按空白切成 tokens：tokens[0] 是类型，tokens[1] 是字段名
  std::vector<std::string> tokens;
  size_t pos = 0;
  while (pos < line.size()) {
    size_t begin = line.find_first_not_of(" \t", pos);
    if (begin == std::string::npos) {
      break;
    }
    size_t end = line.find_first_of(" \t", begin);
    tokens.push_back(line.substr(begin, end == std::string::npos ? std::string::npos : end - begin));
    if (end == std::string::npos) {
      break;
    }
    pos = end;
  }
  if (tokens.size() < 2 || tokens[1].find('=') != std::string::npos) {
    return false;
  }
  // 类型可能是 "float64[3]"（定长数组）或 "float64[]"（变长数组）
  std::string type = tokens[0];
  int arrayLen = kNotArray;
  if (!type.empty() && type.back() == ']') {
    type.pop_back();
    size_t bracket = type.find('[');
    if (bracket != std::string::npos) {
      std::string count = trim(type.substr(bracket + 1));
      type = trim(type.substr(0, bracket));
      arrayLen = count.empty() ? -1 : std::atoi(count.c_str());
    }
  }
  out.type = type;
  out.name = tokens[1];
  out.arrayLen = arrayLen;
  out.code = codeOf(type);
  return true;
}

std::vector<FieldSpec> parseFields(const std::vector<std::string>& lines) {
  std::vector<FieldSpec> fields;
  for (const auto& line : lines) {
    FieldSpec spec;
    if (parseFieldLine(line, spec)) {
      fields.push_back(std::move(spec));
    }
  }
  return fields;
}

/// 在消息字节流上顺序读取的游标。越界访问会抛异常，
/// 这样“定义与数据不匹配”的 bag 会直接报错而不是读到脏数据。
struct Cursor {
  const char* base;
  size_t size;
  size_t off = 0;

  size_t left() const { return off < size ? size - off : 0; }

  void need(size_t count) const {
    if (left() < count) {
      throw std::runtime_error("消息数据长度不足，无法按定义解析");
    }
  }

  template <class T>
  T read() {
    need(sizeof(T));
    T value;
    std::memcpy(&value, base + off, sizeof(T));
    off += sizeof(T);
    return value;
  }

  const char* at() const { return base + (off < size ? off : size); }
};

std::string hexEncode(const char* data, size_t size) {
  static const char kHex[] = "0123456789abcdef";
  std::string out(size * 2, '\0');
  for (size_t i = 0; i < size; ++i) {
    unsigned char c = static_cast<unsigned char>(data[i]);
    out[2 * i] = kHex[c >> 4];
    out[2 * i + 1] = kHex[c & 0x0F];
  }
  return out;
}

/// 与 Python bytes.decode("utf-8", "replace") 近似的文本转换。
std::string decodeText(const char* data, size_t size) {
  static const char kReplacement[] = "\xEF\xBF\xBD";
  std::string out;
  out.reserve(size);
  size_t i = 0;
  while (i < size) {
    unsigned char c = static_cast<unsigned char>(data[i]);
    if (c < 0x80) {
      out.push_back(static_cast<char>(c));
      ++i;
      continue;
    }
    int len = 0;
    unsigned cp = 0;
    if ((c & 0xE0) == 0xC0) {
      len = 2;
      cp = c & 0x1F;
    } else if ((c & 0xF0) == 0xE0) {
      len = 3;
      cp = c & 0x0F;
    } else if ((c & 0xF8) == 0xF0) {
      len = 4;
      cp = c & 0x07;
    }
    bool valid = len > 0 && i + static_cast<size_t>(len) <= size;
    if (valid) {
      for (int k = 1; k < len; ++k) {
        unsigned char cc = static_cast<unsigned char>(data[i + k]);
        if ((cc & 0xC0) != 0x80) {
          valid = false;
          break;
        }
        cp = (cp << 6) | (cc & 0x3F);
      }
    }
    static const unsigned kMin[5] = {0, 0, 0x80, 0x800, 0x10000};
    if (valid &&
        (cp < kMin[len] || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))) {
      valid = false;
    }
    if (!valid) {
      out.append(kReplacement);
      ++i;
      continue;
    }
    out.append(data + i, len);
    i += len;
  }
  return out;
}

/// 读数组元素个数：定长数组直接用定义里的长度，变长数组从数据流读 4 字节。
int readCount(Cursor& cur, int arrayLen) {
  if (arrayLen >= 0) {
    return arrayLen;
  }
  return static_cast<int>(cur.read<uint32_t>());
}

void decodeFields(const std::vector<DecodeField>& fields, Cursor& cur, const std::string& prefix,
                  bool withText, const EmitFn& sink);

/// 读一个标量，转成 CSV 单元格文本并回调 sink。
/// blank 表示“这个值是否为 0 / 空”，用于“不输出全 0 列”的过滤。
void emitScalar(Cursor& cur, TypeCode code, const std::string& path, bool withText,
                const EmitFn& sink) {
  bool blank = false;
  std::string text;
  switch (code) {
    case TypeCode::Bool: {
      uint8_t v = cur.read<uint8_t>();
      blank = v == 0;
      if (withText) text = v ? "1" : "0";
      break;
    }
    case TypeCode::Int8: {
      int8_t v = cur.read<int8_t>();
      blank = v == 0;
      if (withText) text = std::to_string(static_cast<int>(v));
      break;
    }
    case TypeCode::UInt8: {
      uint8_t v = cur.read<uint8_t>();
      blank = v == 0;
      if (withText) text = std::to_string(static_cast<int>(v));
      break;
    }
    case TypeCode::Int16: {
      int16_t v = cur.read<int16_t>();
      blank = v == 0;
      if (withText) text = std::to_string(v);
      break;
    }
    case TypeCode::UInt16: {
      uint16_t v = cur.read<uint16_t>();
      blank = v == 0;
      if (withText) text = std::to_string(v);
      break;
    }
    case TypeCode::Int32: {
      int32_t v = cur.read<int32_t>();
      blank = v == 0;
      if (withText) text = std::to_string(v);
      break;
    }
    case TypeCode::UInt32: {
      uint32_t v = cur.read<uint32_t>();
      blank = v == 0;
      if (withText) text = std::to_string(v);
      break;
    }
    case TypeCode::Int64: {
      int64_t v = cur.read<int64_t>();
      blank = v == 0;
      if (withText) text = std::to_string(v);
      break;
    }
    case TypeCode::UInt64: {
      uint64_t v = cur.read<uint64_t>();
      blank = v == 0;
      if (withText) text = std::to_string(v);
      break;
    }
    case TypeCode::Float32: {
      float v = cur.read<float>();
      blank = v == 0.0f;
      if (withText) text = reprDouble(static_cast<double>(v));
      break;
    }
    case TypeCode::Float64: {
      double v = cur.read<double>();
      blank = v == 0.0;
      if (withText) text = reprDouble(v);
      break;
    }
    default:
      break;
  }
  sink(path, text, blank);
}

/// 按编译好的字段树递归读取一条消息，每个叶子字段调用一次 sink。
/// path 是扁平化后的列名；withText 为 false 时只统计非空标记（第一遍扫描用）。
void decodeFields(const std::vector<DecodeField>& fields, Cursor& cur, const std::string& prefix,
                  bool withText, const EmitFn& sink) {
  for (const auto& field : fields) {
    std::string path = prefix.empty() ? field.name : prefix + "." + field.name;
    switch (field.code) {
      // time / duration 不论是否数组都按单个值读取，与原 Python 实现一致
      case TypeCode::Time: {
        uint32_t secs = cur.read<uint32_t>();
        uint32_t nsecs = cur.read<uint32_t>();
        sink(path + ".secs", withText ? std::to_string(secs) : std::string(), secs == 0);
        sink(path + ".nsecs", withText ? std::to_string(nsecs) : std::string(), nsecs == 0);
        break;
      }
      case TypeCode::Duration: {
        int32_t secs = cur.read<int32_t>();
        int32_t nsecs = cur.read<int32_t>();
        sink(path + ".secs", withText ? std::to_string(secs) : std::string(), secs == 0);
        sink(path + ".nsecs", withText ? std::to_string(nsecs) : std::string(), nsecs == 0);
        break;
      }
      case TypeCode::String:
        // 字符串在数据里是 [4 字节长度][UTF-8 字节]，没有结尾 '\0'
        if (field.arrayLen == kNotArray) {
          uint32_t length = cur.read<uint32_t>();
          size_t take = std::min<size_t>(length, cur.left());
          std::string text = withText ? decodeText(cur.at(), take) : std::string();
          cur.off += length;
          sink(path, text, length == 0);
        } else {
          int count = readCount(cur, field.arrayLen);
          for (int i = 0; i < count; ++i) {
            uint32_t length = cur.read<uint32_t>();
            size_t take = std::min<size_t>(length, cur.left());
            std::string text = withText ? decodeText(cur.at(), take) : std::string();
            cur.off += length;
            sink(path + "[" + std::to_string(i) + "]", text, length == 0);
          }
        }
        break;
      case TypeCode::Message:
        // 嵌套消息：普通字段递归展开成 a.b；数组则展开成 a[0].b、a[1].b ...（定长和变长都展开）
        if (field.arrayLen == kNotArray) {
          decodeFields(field.children, cur, path, withText, sink);
        } else {
          int count = readCount(cur, field.arrayLen);
          for (int i = 0; i < count; ++i) {
            decodeFields(field.children, cur, path + "[" + std::to_string(i) + "]", withText, sink);
          }
        }
        break;
      default:
        if (field.arrayLen == kNotArray) {
          emitScalar(cur, field.code, path, withText, sink);
        } else if (field.code == TypeCode::UInt8 || field.code == TypeCode::Int8) {
          // uint8[] / int8[] 通常是二进制负载（点云、图像、原始包），
          // 展开成上千列没有意义，整段输出成一列十六进制字符串。
          int count = readCount(cur, field.arrayLen);
          size_t byteCount = static_cast<size_t>(count);
          cur.need(byteCount);
          std::string text = withText ? hexEncode(cur.at(), byteCount) : std::string();
          cur.off += byteCount;
          sink(path, text, count == 0);
        } else {
          int count = readCount(cur, field.arrayLen);
          for (int i = 0; i < count; ++i) {
            emitScalar(cur, field.code, path + "[" + std::to_string(i) + "]", withText, sink);
          }
        }
        break;
    }
  }
}

}  // namespace

/// 把 message_definition 文本拆成 [{类型名, 字段列表}]，第一项是主类型。
DefinitionMap parseMessageDefinition(const std::string& mainType, const std::string& text) {
  // 先统一换行，后面按 '\n' 切分行就不会出现空行差异
  std::string normalized;
  normalized.reserve(text.size());
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n') {
      continue;
    }
    normalized.push_back(text[i]);
  }

  // 用 10 个及以上的 '=' 把文本切成若干段，每段对应一个类型
  std::vector<std::vector<std::string>> sections(1);
  size_t pos = 0;
  while (pos <= normalized.size()) {
    size_t newline = normalized.find('\n', pos);
    size_t length = newline == std::string::npos ? std::string::npos : newline - pos;
    std::string line = normalized.substr(pos, length);
    if (line.size() >= 10 && line.compare(0, 10, "==========") == 0) {
      sections.emplace_back();
    } else {
      sections.back().push_back(std::move(line));
    }
    if (newline == std::string::npos) {
      break;
    }
    pos = newline + 1;
  }

  DefinitionMap defs;
  defs.push_back({mainType, parseFields(sections[0])});
  // 后续每段第一行是 "MSG: 包名/类型名"，剩下的是它的字段
  for (size_t s = 1; s < sections.size(); ++s) {
    std::vector<std::string> lines;
    for (const auto& line : sections[s]) {
      if (!trim(line).empty()) {
        lines.push_back(line);
      }
    }
    if (lines.empty()) {
      continue;
    }
    std::string first = trim(lines[0]);
    if (first.compare(0, 4, "MSG:") != 0) {
      continue;
    }
    std::string name = trim(first.substr(4));
    std::vector<std::string> fieldLines(lines.begin() + 1, lines.end());
    std::vector<FieldSpec> parsed = parseFields(fieldLines);
    bool replaced = false;
    for (auto& def : defs) {
      if (def.name == name) {
        def.fields = parsed;
        replaced = true;
        break;
      }
    }
    if (!replaced) {
      defs.push_back({name, std::move(parsed)});
    }
  }
  return defs;
}

/// 按全名找类型定义；找不到再按末段名匹配（"Header" 能匹配 "std_msgs/Header"）。
const std::vector<FieldSpec>& resolve(const DefinitionMap& defs, const std::string& type) {
  for (const auto& def : defs) {
    if (def.name == type) {
      return def.fields;
    }
  }
  for (const auto& def : defs) {
    size_t slash = def.name.rfind('/');
    const std::string last =
        slash == std::string::npos ? def.name : def.name.substr(slash + 1);
    if (last == type) {
      return def.fields;
    }
  }
  throw std::runtime_error("找不到消息定义: " + type);
}

/// 与 resolve 相同，但返回类型全名；找不到返回空串。
std::string resolveName(const DefinitionMap& defs, const std::string& type) {
  for (const auto& def : defs) {
    if (def.name == type) {
      return def.name;
    }
  }
  for (const auto& def : defs) {
    size_t slash = def.name.rfind('/');
    const std::string last =
        slash == std::string::npos ? def.name : def.name.substr(slash + 1);
    if (last == type) {
      return def.name;
    }
  }
  return std::string();
}

bool isBuiltinType(const std::string& type) {
  return codeOf(type) != TypeCode::Message;
}

/// 展开成界面用的字段树。数组不展开（下标无法预知），作为整体参与勾选；
/// seen 记录当前递归路径上已展开的类型，避免自引用消息无限递归。
std::vector<FieldNode> buildFieldTree(const DefinitionMap& defs, const std::string& typeName,
                                      std::vector<std::string> seen) {
  std::vector<FieldNode> nodes;
  for (const auto& field : resolve(defs, typeName)) {
    FieldNode node;
    node.name = field.name;
    if (field.arrayLen == kNotArray) {
      node.decl = field.type;
    } else {
      node.decl = field.type + "[" +
                  (field.arrayLen == -1 ? std::string() : std::to_string(field.arrayLen)) + "]";
    }
    if (field.arrayLen == kNotArray && field.code == TypeCode::Message) {
      std::string full = resolveName(defs, field.type);
      if (!full.empty() && std::find(seen.begin(), seen.end(), full) == seen.end()) {
        node.hasChildren = true;
        std::vector<std::string> nextSeen = seen;
        nextSeen.push_back(full);
        node.children = buildFieldTree(defs, full, std::move(nextSeen));
      }
    }
    nodes.push_back(std::move(node));
  }
  return nodes;
}

/// 把定义编译成“解码树”，类型名的查找只在这里做一次。
/// 之后每条消息都直接按树读取，避免逐条消息重复做字符串比较。
std::vector<DecodeField> compileFields(const DefinitionMap& defs, const std::string& typeName) {
  std::vector<DecodeField> out;
  for (const auto& field : resolve(defs, typeName)) {
    DecodeField node;
    node.name = field.name;
    node.arrayLen = field.arrayLen;
    node.code = field.code;
    if (field.code == TypeCode::Message) {
      node.children = compileFields(defs, field.type);
    }
    out.push_back(std::move(node));
  }
  return out;
}

/// 解析一条消息。返回值表示读取的字节数是否正好等于数据长度
/// （false 说明消息定义和实际数据对不上，调用方据此统计“不匹配”条数）。
bool decodeMessage(const std::vector<DecodeField>& fields, const char* data, size_t size,
                   const EmitFn& sink, bool withText) {
  Cursor cur{data, size};
  decodeFields(fields, cur, std::string(), withText, sink);
  return cur.off == cur.size;
}

/// 把 double 格式化成与 Python repr() 完全一致的文本。
///
/// 规则（Python 3 的 float_repr_style='short'）：
///   - 取能精确回转成同一个 double 的最短十进制数字；
///   - 十进制指数在 [-4, 16) 范围内写成定点，如 0.1、1234.0、1e15；
///   - 超出范围写科学计数法，指数至少两位，如 1e+16、1e-05；
///   - 整数一定带 ".0"，负零写 "-0.0"。
std::string reprDouble(double value) {
  if (std::isnan(value)) {
    return "nan";
  }
  if (std::isinf(value)) {
    return value < 0 ? "-inf" : "inf";
  }
  if (value == 0.0) {
    return std::signbit(value) ? "-0.0" : "0.0";
  }

  // Qt 的最短表示比 snprintf 逐个精度试探快一个量级；这里只借它取数字，
  // 排版仍按 Python repr 的规则（-4 <= 指数 < 16 用定点，否则科学计数法）。
  const QByteArray shortest = QByteArray::number(value, 'g', QLocale::FloatingPointShortest);
  const char* text = shortest.constData();
  bool negative = *text == '-';
  if (negative) {
    ++text;
  }

  const char* expMark = std::strchr(text, 'e');
  std::string mantissa =
      expMark ? std::string(text, static_cast<size_t>(expMark - text)) : std::string(text);
  int exponent10 = expMark ? std::atoi(expMark + 1) : 0;

  // 先拆成“纯数字串 digits” + “小数点位置 decpt”的形式，后面排版就不用再管 '.' 和 'e'。
  // 例如 "1.234e-05" → digits="1234", pointPos=1, exponent10=-5, decpt=-4。
  std::string digits;
  digits.reserve(mantissa.size());
  int pointPos = static_cast<int>(mantissa.size());
  for (size_t i = 0; i < mantissa.size(); ++i) {
    if (mantissa[i] == '.') {
      pointPos = static_cast<int>(digits.size());
    } else {
      digits.push_back(mantissa[i]);
    }
  }
  int decpt = pointPos + exponent10;

  // 去掉前导 0（如 "0.001" 的 0），decpt 同步左移
  size_t lead = digits.find_first_not_of('0');
  if (lead == std::string::npos) {
    return negative ? "-0.0" : "0.0";
  }
  digits.erase(0, lead);
  decpt -= static_cast<int>(lead);
  // 去掉尾随 0（如 "100.000" 的 .000）
  while (digits.size() > 1 && digits.back() == '0') {
    digits.pop_back();
  }
  // exponent 是科学计数法里的指数：digits[0] 对应 10^exponent
  const int exponent = decpt - 1;

  std::string out;
  if (exponent < -4 || exponent >= 16) {
    // 科学计数法：d.ddde+XX
    out.push_back(digits[0]);
    if (digits.size() > 1) {
      out.push_back('.');
      out.append(digits.substr(1));
    }
    out.push_back('e');
    out.push_back(exponent < 0 ? '-' : '+');
    int expAbs = exponent < 0 ? -exponent : exponent;
    std::string expText = std::to_string(expAbs);
    if (expText.size() < 2) {
      expText.insert(expText.begin(), '0');
    }
    out.append(expText);
  } else if (exponent >= 0) {
    // 定点且整数部分至少一位：必要时补 0，整数后面补 ".0"
    size_t intDigits = static_cast<size_t>(exponent) + 1;
    if (digits.size() <= intDigits) {
      out = digits + std::string(intDigits - digits.size(), '0') + ".0";
    } else {
      out = digits.substr(0, intDigits) + "." + digits.substr(intDigits);
    }
  } else {
    // 定点小数：0.00ddd
    out = "0." + std::string(static_cast<size_t>(-exponent - 1), '0') + digits;
  }
  return negative ? "-" + out : out;
}

}  // namespace bag
