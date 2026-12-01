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

std::string trim(const std::string& text) {
  size_t begin = text.find_first_not_of(kWhitespace);
  if (begin == std::string::npos) {
    return std::string();
  }
  size_t end = text.find_last_not_of(kWhitespace);
  return text.substr(begin, end - begin + 1);
}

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

/// 解析一行 .msg；常量行或空行返回 false。
bool parseFieldLine(const std::string& raw, FieldSpec& out) {
  std::string line = raw.substr(0, raw.find('#'));
  line = trim(line);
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

int readCount(Cursor& cur, int arrayLen) {
  if (arrayLen >= 0) {
    return arrayLen;
  }
  return static_cast<int>(cur.read<uint32_t>());
}

void decodeFields(const std::vector<DecodeField>& fields, Cursor& cur, const std::string& prefix,
                  bool withText, const EmitFn& sink);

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

DefinitionMap parseMessageDefinition(const std::string& mainType, const std::string& text) {
  std::string normalized;
  normalized.reserve(text.size());
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n') {
      continue;
    }
    normalized.push_back(text[i]);
  }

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

bool decodeMessage(const std::vector<DecodeField>& fields, const char* data, size_t size,
                   const EmitFn& sink, bool withText) {
  Cursor cur{data, size};
  decodeFields(fields, cur, std::string(), withText, sink);
  return cur.off == cur.size;
}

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

  size_t lead = digits.find_first_not_of('0');
  if (lead == std::string::npos) {
    return negative ? "-0.0" : "0.0";
  }
  digits.erase(0, lead);
  decpt -= static_cast<int>(lead);
  while (digits.size() > 1 && digits.back() == '0') {
    digits.pop_back();
  }
  const int exponent = decpt - 1;

  std::string out;
  if (exponent < -4 || exponent >= 16) {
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
    size_t intDigits = static_cast<size_t>(exponent) + 1;
    if (digits.size() <= intDigits) {
      out = digits + std::string(intDigits - digits.size(), '0') + ".0";
    } else {
      out = digits.substr(0, intDigits) + "." + digits.substr(intDigits);
    }
  } else {
    out = "0." + std::string(static_cast<size_t>(-exponent - 1), '0') + digits;
  }
  return negative ? "-" + out : out;
}

}  // namespace bag
