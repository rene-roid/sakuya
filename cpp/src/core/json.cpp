#include "core/json.hpp"

#include <charconv>
#include <cmath>

namespace sakuya {

void writeNumber(std::string& out, double v) {
  if (!std::isfinite(v)) {
    out += "null";
    return;
  }
  if (v == 0) {  // -0 too
    out += '0';
    return;
  }
  char buf[64];
  const double abs = std::fabs(v);
  // JavaScript writes plain digits from 1e-6 up to 1e21 and an exponent outside of that.
  if (abs >= 1e-6 && abs < 1e21) {
    const auto [end, ec] = std::to_chars(buf, buf + sizeof buf, v, std::chars_format::fixed);
    out.append(buf, end);
    return;
  }
  const auto [end, ec] = std::to_chars(buf, buf + sizeof buf, v, std::chars_format::scientific);
  std::string_view text(buf, end - buf);
  const auto e = text.find('e');
  out.append(text.substr(0, e + 2));
  // "1e-07" is "1e-7" in JavaScript.
  auto digits = text.substr(e + 2);
  while (digits.size() > 1 && digits[0] == '0') digits.remove_prefix(1);
  out.append(digits);
}

std::string numberText(double value) {
  std::string out;
  writeNumber(out, value);
  return out;
}

/** Length of the valid UTF-8 character at `p`, or 0. */
static std::size_t utf8Length(const unsigned char* p, std::size_t left) {
  const unsigned char c = p[0];
  auto tail = [&](std::size_t i) { return i < left && (p[i] & 0xC0) == 0x80; };
  if (c < 0x80) return 1;
  if (c >= 0xC2 && c <= 0xDF) return tail(1) ? 2 : 0;
  if (c >= 0xE0 && c <= 0xEF) {
    if (!tail(1) || !tail(2)) return 0;
    if ((c == 0xE0 && p[1] < 0xA0) || (c == 0xED && p[1] > 0x9F)) return 0;
    return 3;
  }
  if (c >= 0xF0 && c <= 0xF4) {
    if (!tail(1) || !tail(2) || !tail(3)) return 0;
    if ((c == 0xF0 && p[1] < 0x90) || (c == 0xF4 && p[1] > 0x8F)) return 0;
    return 4;
  }
  return 0;
}

void writeText(std::string& out, std::string_view s) {
  static constexpr char HEX[] = "0123456789abcdef";
  out += '"';
  const auto* p = reinterpret_cast<const unsigned char*>(s.data());
  const std::size_t n = s.size();
  std::size_t from = 0;
  std::size_t i = 0;
  auto flush = [&] { out.append(s.substr(from, i - from)); };
  while (i < n) {
    const unsigned char c = p[i];
    if (c >= 0x20 && c < 0x80 && c != '"' && c != '\\') {
      i++;
      continue;
    }
    if (c >= 0x80) {
      if (const auto len = utf8Length(p + i, n - i)) {
        i += len;
        continue;
      }
      flush();
      out += "\xEF\xBF\xBD";
      from = ++i;
      continue;
    }
    flush();
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      default:
        out += "\\u00";
        out += HEX[c >> 4];
        out += HEX[c & 15];
    }
    from = ++i;
  }
  flush();
  out += '"';
}

void writeInteger(std::string& out, std::int64_t value) {
  char buf[24];
  out.append(buf, std::to_chars(buf, buf + sizeof buf, value).ptr);
}

Json written(std::string_view text) { return Json::binary({text.begin(), text.end()}); }

static void write(std::string& out, const Json& value, int indent, int depth) {
  auto newline = [&](int d) {
    if (!indent) return;
    out += '\n';
    out.append(static_cast<std::size_t>(indent * d), ' ');
  };
  switch (value.type()) {
    case Json::value_t::object: {
      out += '{';
      bool first = true;
      for (auto it = value.begin(); it != value.end(); ++it) {
        if (!first) out += ',';
        first = false;
        newline(depth + 1);
        writeText(out, it.key());
        out += indent ? ": " : ":";
        write(out, it.value(), indent, depth + 1);
      }
      if (!first) newline(depth);
      out += '}';
      return;
    }
    case Json::value_t::array: {
      out += '[';
      bool first = true;
      for (const auto& item : value) {
        if (!first) out += ',';
        first = false;
        newline(depth + 1);
        write(out, item, indent, depth + 1);
      }
      if (!first) newline(depth);
      out += ']';
      return;
    }
    case Json::value_t::string: return writeText(out, value.get_ref<const std::string&>());
    case Json::value_t::boolean: out += value.get<bool>() ? "true" : "false"; return;
    case Json::value_t::number_integer: return writeInteger(out, value.get<std::int64_t>());
    case Json::value_t::number_unsigned: {
      char buf[24];
      out.append(buf, std::to_chars(buf, buf + sizeof buf, value.get<std::uint64_t>()).ptr);
      return;
    }
    case Json::value_t::binary: {
      const auto& text = value.get_binary();
      out.append(reinterpret_cast<const char*>(text.data()), text.size());
      return;
    }
    case Json::value_t::number_float: return writeNumber(out, value.get<double>());
    default: out += "null";
  }
}

void dumpTo(std::string& out, const Json& value) { write(out, value, 0, 0); }

std::string dump(const Json& value, int indent) {
  std::string out;
  write(out, value, indent, 0);
  return out;
}

}  // namespace sakuya
