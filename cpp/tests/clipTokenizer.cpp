#include "services/clipTokenizer.hpp"

#include "helpers.hpp"

using namespace sakuya;
using namespace sakuya::test;

static const NoApp noApp(__FILE__);

namespace {
/** A toy vocabulary: the merges build "cat</w>" and "ca" but not "dog", which stays in letters. */
const ClipTokenizer& tokenizer() {
  static const ClipTokenizer t = ClipTokenizer::fromFiles(
      R"({"a":1,"a</w>":2,"c":3,"t":4,"t</w>":5,"ca":6,"cat</w>":7,"d":8,"o":9,"g</w>":10,"!</w>":11,"Ã":12,"©</w>":13,
          "'":14,"s</w>":15,"1</w>":16,"2</w>":17,"!":18})",
      "#version: 0.2\nc a\nca t</w>\n");
  return t;
}
}  // namespace

TEST("merges by rank and marks word ends") {
  CHECK_EQ(tokenizer().encodeText("a cat"), Json({2, 7}));
  CHECK_EQ(tokenizer().encodeText("dog"), Json({8, 9, 10}));
  CHECK_EQ(tokenizer().encodeText("ca"), Json({3, 2}));
}

TEST("lowercases, collapses white space and splits punctuation off words") {
  CHECK_EQ(tokenizer().encodeText("  A\n\tCAT! "), Json({2, 7, 11}));
}

TEST("lowercases Roman numerals and circled letters too, as the model's own tokenizer does") {
  // ⅻ is bytes E2 85 BB, the last of which shows as "»"; the capital's last is AB.
  const auto t = ClipTokenizer::fromFiles(R"({"»</w>":1})", "");
  CHECK_EQ(t.encodeText("Ⅻ").back(), 1);
  CHECK_EQ(t.encodeText("Ⅻ"), t.encodeText("ⅻ"));
}

TEST("splits 's off, keeps other symbols together and takes digits one at a time") {
  CHECK_EQ(tokenizer().encodeText("cat's"), Json({7, 14, 15}));
  CHECK_EQ(tokenizer().encodeText("cat!!12"), Json({7, 18, 11, 16, 17}));
}

TEST("byte-encodes other scripts instead of failing on them") {
  // é is bytes C3 A9, which the byte map shows as "Ã" and "©"; also when written as an e and an accent.
  CHECK_EQ(tokenizer().encodeText("é"), Json({12, 13}));
  CHECK_EQ(tokenizer().encodeText("e\xCC\x81"), Json({12, 13}));
  CHECK_EQ(tokenizer().encodeText(""), Json::array());
}

TEST("wraps in start and end tokens and cuts to 77") {
  CHECK_EQ(tokenizer().encode("a cat"), Json({ClipTokenizer::START, 2, 7, ClipTokenizer::END}));
  std::string many;
  for (int i = 0; i < 100; i++) many += "a ";
  const auto ids = tokenizer().encode(many);
  CHECK_EQ(ids.size(), 77);
  CHECK_EQ(ids.front(), ClipTokenizer::START);
  CHECK_EQ(ids.back(), ClipTokenizer::END);
}
