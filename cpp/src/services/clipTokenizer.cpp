#include "services/clipTokenizer.hpp"

#include <nlohmann/json.hpp>

#include "core/unicode.hpp"

namespace sakuya {
namespace {

std::string utf8(char32_t c) {
  // Only ever below U+10000.
  if (c < 0x80) return std::string(1, char(c));
  if (c < 0x800) return {char(0xC0 | c >> 6), char(0x80 | (c & 0x3F))};
  return {char(0xE0 | c >> 12), char(0x80 | (c >> 6 & 0x3F)), char(0x80 | (c & 0x3F))};
}

/** GPT-2's reversible map from bytes to printable characters, so BPE never sees white space or controls. */
std::array<std::string, 256> byteEncoder() {
  std::array<std::string, 256> out;
  char32_t extra = 256;
  for (char32_t b = 0; b < 256; b++) {
    const bool printable = (b >= 33 && b <= 126) || (b >= 161 && b <= 172) || b >= 174;
    out[b] = utf8(printable ? b : extra++);
  }
  return out;
}

/**
 * The length of the piece at the start of `text`, or 0 on a space:
 * <\|startoftext\|>|<\|endoftext\|>|'s|'t|'re|'ve|'m|'ll|'d|\p{L}+|\p{N}|[^\s\p{L}\p{N}]+
 */
std::size_t pieceAt(std::string_view text) {
  for (const std::string_view fixed : {"<|startoftext|>", "<|endoftext|>", "'s", "'t", "'re", "'ve", "'m", "'ll", "'d"})
    if (text.starts_with(fixed)) return fixed.size();
  enum Kind { Space, Letter, Number, Other };
  Kind first = Space;
  std::size_t length = 0;
  bool over = false;
  eachChar(text, [&](char32_t c, std::string_view bytes) {
    if (over) return;
    const Kind kind = c == ' ' ? Space : isLetter(c) ? Letter : isNumber(c) ? Number : Other;
    if (!length) first = kind;
    else if (kind != first || first == Number) over = true;
    if (first == Space) over = true;
    if (!over) length += bytes.size();
  });
  return length;
}

}  // namespace

ClipTokenizer::ClipTokenizer(Vocab vocab, std::string_view merges) : bytes_(byteEncoder()), vocab_(std::move(vocab)) {
  for (auto& line : split(merges, '\n'))
    if (!line.empty() && !startsWith(line, "#version")) ranks_.emplace(std::move(line), int(ranks_.size()));
}

ClipTokenizer ClipTokenizer::fromFiles(const std::string& vocabJson, std::string_view merges) {
  // Not Json: that one keeps the order of its keys by looking through all of them for each, and these are 49,408.
  return {nlohmann::json::parse(vocabJson).get<Vocab>(), merges};
}

void ClipTokenizer::bpe(std::string_view piece, std::vector<i64>& out) const {
  std::vector<std::string> symbols;
  for (const char c : piece) symbols.push_back(bytes_[static_cast<unsigned char>(c)]);
  symbols.back() += "</w>";
  while (symbols.size() > 1) {
    int best = INT_MAX;
    std::string first, second;
    for (std::size_t i = 0; i + 1 < symbols.size(); i++)
      if (const auto it = ranks_.find(symbols[i] + " " + symbols[i + 1]); it != ranks_.end() && it->second < best) {
        best = it->second;
        first = symbols[i];
        second = symbols[i + 1];
      }
    if (best == INT_MAX) break;
    // Every place the pair is in merges in the same pass, as in the reference.
    std::vector<std::string> next;
    for (std::size_t i = 0; i < symbols.size(); i++) {
      const bool merges = i + 1 < symbols.size() && symbols[i] == first && symbols[i + 1] == second;
      next.push_back(merges ? first + second : symbols[i]);
      if (merges) i++;
    }
    symbols = std::move(next);
  }
  for (const auto& s : symbols) {
    const auto it = vocab_.find(s);
    out.push_back(it == vocab_.end() ? END : it->second);
  }
}

std::vector<i64> ClipTokenizer::encodeText(std::string_view text) const {
  const std::string clean = toLower(trim(collapseSpace(composed(text), " ")));
  std::vector<i64> ids;
  for (std::string_view rest = clean; !rest.empty();) {
    const std::size_t length = pieceAt(rest);
    if (length) bpe(rest.substr(0, length), ids);
    rest.remove_prefix(length ? length : 1);
  }
  return ids;
}

std::vector<i64> ClipTokenizer::encode(std::string_view text) const {
  std::vector<i64> ids = encodeText(text);
  if (ids.size() > CONTEXT_LENGTH - 2) ids.resize(CONTEXT_LENGTH - 2);
  ids.insert(ids.begin(), START);
  ids.push_back(END);
  return ids;
}

}  // namespace sakuya
