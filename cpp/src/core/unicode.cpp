#include "core/unicode.hpp"

#include <glib.h>

#include "core/util.hpp"

namespace sakuya {

static std::string take(gchar* text) {
  std::string out(text);
  g_free(text);
  return out;
}

static bool isAscii(std::string_view s) {
  for (unsigned char c : s)
    if (c >= 0x80) return false;
  return true;
}

std::string validUtf8(std::string_view s) {
  if (isAscii(s)) return std::string(s);
  std::string out;
  while (!s.empty()) {
    const gchar* end = nullptr;
    // Stops at a NUL as well; that one is valid and passes through.
    if (g_utf8_validate(s.data(), static_cast<gssize>(s.size()), &end)) return out.append(s);
    const auto good = static_cast<std::size_t>(end - s.data());
    out.append(s.substr(0, good));
    out += s[good] == '\0' ? std::string(1, '\0') : "\xEF\xBF\xBD";
    s.remove_prefix(good + 1);
  }
  return out;
}

std::string toLower(std::string_view s) {
  if (isAscii(s)) return asciiLower(s);
  const std::string valid = validUtf8(s);
  return take(g_utf8_strdown(valid.data(), static_cast<gssize>(valid.size())));
}

std::string toUpper(std::string_view s) {
  const std::string valid = validUtf8(s);
  return take(g_utf8_strup(valid.data(), static_cast<gssize>(valid.size())));
}

static bool isSpace(char32_t c) {
  return c == ' ' || (c >= 9 && c <= 13) || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 ||
         c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000 || c == 0xFEFF;
}

std::string collapseSpace(std::string_view s, std::string_view with) {
  std::string out;
  bool inSpace = false;
  eachChar(s, [&](char32_t c, std::string_view bytes) {
    if (isSpace(c)) {
      if (!inSpace) out += with;
      inSpace = true;
    } else {
      out += bytes;
      inSpace = false;
    }
  });
  return out;
}

bool isWordChar(char32_t c) {
  switch (g_unichar_type(c)) {
    case G_UNICODE_LOWERCASE_LETTER:
    case G_UNICODE_MODIFIER_LETTER:
    case G_UNICODE_OTHER_LETTER:
    case G_UNICODE_TITLECASE_LETTER:
    case G_UNICODE_UPPERCASE_LETTER:
    case G_UNICODE_SPACING_MARK:
    case G_UNICODE_ENCLOSING_MARK:
    case G_UNICODE_NON_SPACING_MARK:
    case G_UNICODE_DECIMAL_NUMBER:
    case G_UNICODE_LETTER_NUMBER:
    case G_UNICODE_OTHER_NUMBER: return true;
    default: return false;
  }
}

std::size_t jsLength(std::string_view s) {
  std::size_t n = 0;
  eachChar(s, [&](char32_t c, std::string_view) { n += c > 0xFFFF ? 2 : 1; });
  return n;
}

std::string normalizeTagName(std::string_view raw) { return collapseSpace(toLower(trim(raw)), "_"); }

std::string likeContains(std::string_view text) {
  std::string out = "%";
  for (char c : text) {
    if (c == '\\' || c == '%' || c == '_') out += '\\';
    out += c;
  }
  return out + "%";
}

}  // namespace sakuya
