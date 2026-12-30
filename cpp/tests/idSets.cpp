#include "lib/idSets.hpp"

#include <numeric>

#include "helpers.hpp"
#include "lib/mediaOrder.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {
i64 library() {
  static const i64 id = addLibrary("ids");
  return id;
}
i64 add(const char* type = "image") {
  static int n = 0;
  n++;
  return addMedia(library(), "/nowhere/" + std::to_string(n) + ".png", {type, n * 7919 % 1000, n});
}
i64 tag() {
  static const i64 id = sqlRun("INSERT INTO tags (name) VALUES ('common')");
  return id;
}
IdQuery tagged() { return {"SELECT media_id AS id FROM media_tags WHERE tag_id = ?", {tag()}, CHANGED_LINKS}; }
void link(i64 id) { sqlRun("INSERT INTO media_tags (media_id, tag_id) VALUES (?, ?)", id, tag()); }
constexpr Changes ALL = CHANGED_IDS | CHANGED_ATTRS | CHANGED_NAMES | CHANGED_LINKS | CHANGED_BOARDS;
Json idsOf(const std::vector<PageKey>& page) {
  Json out = Json::array();
  for (const auto& r : page) out.push_back(r.id);
  return out;
}
}  // namespace

TEST("the shuffle is exact for any id and seed") {
  // The numbers the server has always given: a cursor from before an update must go on where it was.
  const ShuffleKey one(1), negative(-5), huge(9'007'199'254'740'991);
  const std::int64_t P = SHUFFLE_RANGE;
  auto plain = [&](i64 id, i64 seed) {
    const std::int64_t k = std::int64_t((static_cast<unsigned long long>(id % P) * 1103515245ULL) % static_cast<unsigned long long>(P)) + seed % P;
    const std::int64_t m = k % P;
    return static_cast<std::uint32_t>(static_cast<unsigned long long>(m * m) % static_cast<unsigned long long>(P));
  };
  for (const i64 id : {1LL, 2LL, 3LL, 1234LL, 65536LL, 8'162'000LL, 2'147'483'646LL}) {
    CHECK_EQ(one(id), plain(id, 1));
    CHECK_EQ(negative(id), plain(id, -5));
    CHECK_EQ(huge(id), plain(id, 9'007'199'254'740'991));
  }
}

TEST("topByKey pages through the order of a full sort, both ways, ties by id") {
  std::vector<std::int32_t> ids(500);
  std::iota(ids.begin(), ids.end(), 1);
  auto key = [](i64 id) { return id * 37 % 23; };
  for (const bool up : {true, false}) {
    auto all = ids;
    std::sort(all.begin(), all.end(), [&](int a, int b) { return (key(a) != key(b) ? key(a) < key(b) : a < b) == up && a != b; });
    std::vector<std::int32_t> seen;
    std::optional<Ranked> after;
    for (;;) {
      const auto page = topByKey(ids, key, up, 60, after);
      for (const auto& r : page) seen.push_back(std::int32_t(r.id));
      if (page.size() < 60) break;
      after = page.back();
    }
    CHECK_EQ(seen, all);
    CHECK_EQ(topByKey(ids, key, up, 1000).size(), 500);
  }
}

TEST("kept sets follow every write that changes what they hold") {
  const i64 a = add(), b = add("video");
  auto now = [] {
    Locked lock;
    return Json({idSet(tagged())->ids(), matchingMedia({tagged()}, {"m.type = ?"}, {"video"})->ids()});
  };
  const Json none = Json::array();
  link(a);
  CHECK_EQ(now(), Json({{a}, none}));
  link(b);
  CHECK_EQ(now(), Json({{a, b}, {b}}));
  sqlRun("UPDATE media SET type = 'video' WHERE id = ?", a);
  CHECK_EQ(now(), Json({{a, b}, {a, b}}));
  sqlRun("DELETE FROM media_tags WHERE media_id = ?", a);
  CHECK_EQ(now(), Json({{b}, {b}}));
}

TEST("a link whose media is gone is left out, and watching something throws nothing away") {
  link(987'654);
  const i64 id = add();
  Locked lock;
  CHECK(idSet(tagged())->has(987'654));
  CHECK(!matchingMedia({tagged()}, {}, {})->has(987'654));
  const std::string before = changeStamp(ALL);
  db().run("UPDATE media SET view_progress = 0.5, last_viewed_at = 5, dwell_seconds = 9 WHERE id = ?", id);
  CHECK_EQ(changeStamp(ALL), before);
  db().run("UPDATE media SET liked = 1 WHERE id = ?", id);
  CHECK(changeStamp(ALL) != before);
}

TEST("membership") {
  const IdSet set({1, 31, 32, 63, 64, 1000});
  Json in = Json::array();
  for (const i64 id : {0, 1, 30, 31, 32, 33, 64, 999, 1000, 1001, 5'000'000})
    if (set.has(id)) in.push_back(id);
  CHECK_EQ(in, Json({1, 31, 32, 64, 1000}));
}

TEST("a broad filter walks the order of sorting its matches, even when they sit at the far end") {
  Locked lock;
  db().transaction([] {
    for (int i = 0; i < 2600; i++) add();
  });
  // More than are looked up one by one, and all of them the oldest.
  const IdSet old = selectIds("SELECT id FROM media WHERE created_at < 1800", {});
  CHECK(old.size() > 1500);
  for (const auto& [sort, column] : std::vector<std::pair<MediaOrder::Sort, std::string>>{
           {MediaOrder::Recent, "created_at"}, {MediaOrder::Size, "size_bytes"}, {MediaOrder::Name, "lower(filename)"}})
    for (const bool up : {true, false}) {
      const std::string dir = up ? " ASC" : " DESC";
      const auto all = db().ids("SELECT id FROM media WHERE created_at < 1800 ORDER BY " + column + dir + ", id" + dir);
      MediaOrder order{sort, up, 1, {}};
      auto first = inOrder(&old, order, 60);
      const PageKey last = first.back();
      order.libraryId = library();
      for (auto& r : inOrder(&old, order, 60, last)) first.push_back(std::move(r));
      CHECK_EQ(idsOf(first), std::vector<i64>(all.begin(), all.begin() + 120));
      order.libraryId.reset();
      CHECK_EQ(idsOf(inOrder(&old, order, 1u << 31)), all);
    }
}
