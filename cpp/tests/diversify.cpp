#include "lib/diversify.hpp"

#include <algorithm>
#include <set>

#include "test.hpp"

using namespace sakuya;
using namespace sakuya::test;

static const NoApp noApp(__FILE__);

namespace {
constexpr DiversifyOptions OPTIONS{.window = 20, .folderCap = 4, .reasonCap = 5, .dupDistance = 6, .dupWindow = 60, .lookahead = 200};

struct Item {
  i64 id;
  std::string folder;
  int reason = -1;
  std::string hash = "";
  std::optional<int> reasonCap = {};
};
void push(Diversifier& to, const Item& item) {
  to.push({.id = item.id, .folder = to.folder(item.folder), .reason = item.reason, .hash = hashBits(item.hash), .reasonCap = item.reasonCap});
}
std::vector<i64> diversify(const std::vector<Item>& items, const DiversifyOptions& options = OPTIONS) {
  Diversifier d(options);
  for (const auto& item : items) push(d, item);
  return takeVaried(d);
}
std::vector<i64> ids(i64 from, i64 to) {
  std::vector<i64> out;
  for (i64 id = from; id <= to; id++) out.push_back(id);
  return out;
}
/** Items `from` to `to`, each made by `make`. */
template <class Make>
void add(std::vector<Item>& items, i64 from, i64 to, Make make) {
  for (i64 id = from; id <= to; id++) items.push_back(make(id));
}
std::string n(const std::string& name, i64 id) { return name + std::to_string(id); }
i64 indexOf(const std::vector<i64>& list, i64 id) { return std::find(list.begin(), list.end(), id) - list.begin(); }

constexpr int SUNSET = 0, NIGHT = 1;
const std::string BASE = "ffff0000ffff0000";
}  // namespace

TEST("one folder never fills a window: a batch is spread four per twenty") {
  std::vector<Item> ranked;
  add(ranked, 1, 10, [](i64 id) { return Item{id, "/batch"}; });
  add(ranked, 11, 20, [](i64 id) { return Item{id, n("/other", id)}; });
  CHECK_EQ(diversify(ranked), Json({1, 2, 3, 4, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 5, 6, 7, 8, 9, 10}));
}

TEST("the window slides: a folder gets its fifth slot once its first item is twenty back") {
  std::vector<Item> ranked;
  add(ranked, 1, 6, [](i64 id) { return Item{id, "/batch"}; });
  add(ranked, 7, 30, [](i64 id) { return Item{id, n("/f", id)}; });
  const auto out = diversify(ranked);
  CHECK_EQ(std::vector<i64>(out.begin(), out.begin() + 5), Json({1, 2, 3, 4, 7}));
  // Item 1 sits at position 0, so position 20 is the first whose twenty-item window has room.
  CHECK_EQ(indexOf(out, 5), 20);
  CHECK_EQ(indexOf(out, 6), 21);
}

TEST("no more than five cards credit the same reason tag in any twenty") {
  std::vector<Item> ranked;
  add(ranked, 1, 8, [](i64 id) { return Item{id, n("/a", id), SUNSET}; });
  add(ranked, 9, 12, [](i64 id) { return Item{id, n("/b", id), int(id)}; });
  CHECK_EQ(diversify(ranked), Json({1, 2, 3, 4, 5, 9, 10, 11, 12, 6, 7, 8}));
}

TEST("an item can carry its own reason cap, so a boosted tag gets more of the window") {
  std::vector<Item> ranked;
  add(ranked, 1, 8, [](i64 id) { return Item{id, n("/a", id), SUNSET, "", 7}; });
  add(ranked, 9, 12, [](i64 id) { return Item{id, n("/b", id), int(id)}; });
  CHECK_EQ(diversify(ranked), Json({1, 2, 3, 4, 5, 6, 7, 9, 10, 11, 12, 8}));
}

TEST("near-duplicates collapse to one per sixty, wherever they were saved") {
  const std::string near = "ffff0000ffff0001";
  const std::string far = "ffff0000ffffffff";  // 16 bits from BASE
  // Nothing else to show, so the duplicates still come, after everything that isn't one.
  CHECK_EQ(diversify({{1, "/x1", -1, BASE}, {2, "/x2", -1, near}, {3, "/x3", -1, "ffff0000ffff0003"}, {4, "/x4", -1, "fffe0000ffff0007"},
                      {5, "/x5", -1, far}, {6, "/x6"}}),
           Json({1, 5, 6, 2, 3, 4}));
  // Among 70 distinct items, the second copy waits until the first has left the sixty-item window.
  std::vector<Item> ranked = {{1, "/x1", -1, BASE}, {2, "/x2", -1, near}};
  add(ranked, 100, 169, [](i64 id) { return Item{id, n("/f", id)}; });
  const auto out = diversify(ranked);
  CHECK_EQ(indexOf(out, 2), 60);
  CHECK_EQ(std::vector<i64>(out.begin(), out.begin() + 3), Json({1, 100, 101}));
}

TEST("when nothing fits, the reason cap gives way before the folder cap") {
  std::vector<Item> ranked;
  add(ranked, 1, 4, [](i64 id) { return Item{id, "/b", int(10 + id)}; });
  add(ranked, 5, 9, [](i64 id) { return Item{id, n("/x", id), SUNSET}; });
  ranked.push_back({10, "/b", NIGHT});   // a fifth from /b
  ranked.push_back({11, "/y", SUNSET});  // a sixth "sunset"
  CHECK_EQ(diversify(ranked), Json({1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 10}));
}

TEST("a near-duplicate waits longer than a fifth item from one folder") {
  std::vector<Item> ranked;
  add(ranked, 1, 4, [](i64 id) { return Item{id, "/b"}; });
  ranked.push_back({5, "/x", -1, BASE});
  ranked.push_back({6, "/y", -1, "ffff0000ffff0001"});  // a copy of 5
  ranked.push_back({7, "/b"});                          // a fifth from /b
  CHECK_EQ(diversify(ranked), Json({1, 2, 3, 4, 5, 7, 6}));
}

TEST("a library that is one folder still fills the feed in rank order") {
  std::vector<Item> ranked;
  add(ranked, 1, 50, [](i64 id) { return Item{id, "/only", SUNSET}; });
  CHECK_EQ(diversify(ranked), ids(1, 50));
}

TEST("items without a hash or a reason are never held back by those rules") {
  std::vector<Item> ranked;
  add(ranked, 1, 10, [](i64 id) { return Item{id, n("/f", id)}; });
  CHECK_EQ(diversify(ranked), ids(1, 10));
}

TEST("fed in chunks that keep the lookahead full, the order matches feeding it all at once") {
  DiversifyOptions small = OPTIONS;
  small.lookahead = 10;
  std::vector<Item> ranked;
  add(ranked, 1, 300, [](i64 id) { return Item{id, n("/f", id % 7), int(id % 5)}; });
  const auto whole = diversify(ranked, small);
  Diversifier d(small);
  std::vector<i64> out;
  std::size_t fed = 0;
  while (out.size() < ranked.size()) {
    if (d.pending() < 10 && fed < ranked.size()) {
      for (const std::size_t end = std::min(ranked.size(), fed + 7); fed < end; fed++) push(d, ranked[fed]);
      continue;
    }
    out.push_back(*d.next());
  }
  CHECK_EQ(std::set<i64>(whole.begin(), whole.end()).size(), 300);
  CHECK_EQ(out, whole);
  // Seven folders can't fill twenty slots at four each, so this also goes through the fallback.
  CHECK_EQ(std::vector<i64>(whole.begin(), whole.begin() + 8), Json({1, 2, 3, 4, 5, 6, 7, 8}));
}

TEST("folderOf takes the folder for both separators") {
  CHECK_EQ(folderOf("/media/a/b.png"), "/media/a");
  CHECK_EQ(folderOf("C:\\media\\a\\b.png"), "C:\\media\\a");
  CHECK_EQ(folderOf("b.png"), "");
}

TEST("only 16 hex digits are a hash") {
  CHECK_EQ(*hashBits("00000000000000Ff"), 255);
  CHECK(!hashBits("") && !hashBits("ff") && !hashBits("zzzzzzzzzzzzzzzz") && !hashBits("-000000000000001"));
}

TEST("fusion adds each list's reciprocal rank, weighted") {
  // k = 1: a = 1/2 + 1/4 = 0.75, b = 1/3 + 1/2 = 0.833, c = 1/4, d = 1/3.
  CHECK_EQ(fuseRankings({{{1, 2, 3}, 1}, {{2, 4, 1}, 1}}, 10, 1), Json({2, 1, 4, 3}));
  // Doubling the second list puts its leader first.
  CHECK_EQ(fuseRankings({{{1, 2, 3}, 1}, {{4, 2}, 2}}, 2, 1), Json({4, 2}));
}
