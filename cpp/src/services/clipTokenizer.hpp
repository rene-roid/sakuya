#pragma once
#include <array>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "core/util.hpp"

namespace sakuya {

/**
 * OpenAI CLIP's byte-level BPE tokenizer (clip/simple_tokenizer.py), as the Hugging Face fast tokenizer for
 * openai/clip-vit-base-patch32 runs it: NFC, white space collapsed, lowercased, split by CLIP's pattern, each
 * piece byte-encoded and merged with `</w>` marking a word's end.
 */
class ClipTokenizer {
 public:
  static constexpr int START = 49406;
  static constexpr int END = 49407;
  static constexpr std::size_t CONTEXT_LENGTH = 77;
  using Vocab = std::unordered_map<std::string, int>;

  /** `merges` is the text of merges.txt: a version line, then one "a b" merge per line, best first. */
  ClipTokenizer(Vocab vocab, std::string_view merges);
  /** From the text of vocab.json. */
  static ClipTokenizer fromFiles(const std::string& vocabJson, std::string_view merges);

  /** Token ids without the start and end markers. */
  std::vector<i64> encodeText(std::string_view text) const;
  /** The model's input: start, the text's tokens cut to fit, end. Not padded. */
  std::vector<i64> encode(std::string_view text) const;

 private:
  void bpe(std::string_view piece, std::vector<i64>& out) const;
  std::array<std::string, 256> bytes_;
  Vocab vocab_;
  std::unordered_map<std::string, int> ranks_;
};

}  // namespace sakuya
