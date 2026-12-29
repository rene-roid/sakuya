#include "core/unicode.hpp"

#include "helpers.hpp"

using namespace sakuya;
using namespace sakuya::test;

static NoApp noApp(__FILE__);

TEST("upper and lower case match JavaScript, symbols included") {
  CHECK_EQ(toLower("ÀÉÎ ΣΑ Ж Ⅻ Ⓐ Ⓩ 東方 ABC"), "àéî σα ж ⅻ ⓐ ⓩ 東方 abc");
  CHECK_EQ(toUpper("àéî ж ⅻ ⓐ ⓩ straße"), "ÀÉÎ Ж Ⅻ Ⓐ Ⓩ STRASSE");
  CHECK_EQ(normalizeTagName("  Final  Fantasy Ⅶ "), "final_fantasy_ⅶ");
}
