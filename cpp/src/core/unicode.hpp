#pragma once
#include <string>
#include <string_view>

namespace sakuya {

/** JavaScript's toLowerCase / toUpperCase, for any script. Broken UTF-8 is repaired first. */
std::string toLower(std::string_view s);
std::string toUpper(std::string_view s);

/** `s` with invalid bytes replaced by U+FFFD. */
std::string validUtf8(std::string_view s);

/** Every run of white space (any Unicode one) replaced by `with`. */
std::string collapseSpace(std::string_view s, std::string_view with);

/** A letter, digit or combining mark of any script: \p{L}\p{N}\p{M}. */
bool isWordChar(char32_t c);
/** \p{L} */
bool isLetter(char32_t c);
/** \p{N} */
bool isNumber(char32_t c);

/** Unicode's composed form (NFC): an e and an accent become the one letter. Broken UTF-8 is repaired first. */
std::string composed(std::string_view s);

/** White space in JavaScript's sense: \s. */
bool isSpace(char32_t c);
/** A letter or digit of any script: \p{L}\p{N}. */
bool isLetterOrDigit(char32_t c);
/** Han, Hiragana or Katakana: scripts written without spaces between words. */
bool isUnspacedScript(char32_t c);

/** Calls `fn(codePoint, bytes)` for each character of valid UTF-8. */
template <class Fn>
void eachChar(std::string_view s, Fn fn) {
  for (std::size_t i = 0; i < s.size();) {
    const auto c = static_cast<unsigned char>(s[i]);
    const std::size_t len = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
    char32_t code = len == 1 ? c : c & (0x7F >> len);
    for (std::size_t j = 1; j < len && i + j < s.size(); j++) code = code << 6 | (static_cast<unsigned char>(s[i + j]) & 0x3F);
    fn(code, s.substr(i, len));
    i += len;
  }
}

/** Length as JavaScript counts it, in UTF-16 units. */
std::size_t jsLength(std::string_view s);

/** Lowercase with underscores for spaces: how every tag name is stored. */
std::string normalizeTagName(std::string_view raw);

/** SQLite LIKE pattern matching `text` as a literal substring, with ESCAPE '\'. */
std::string likeContains(std::string_view text);

}  // namespace sakuya
