#include "helpers.hpp"
#include "routes/routes.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {
Api& api() {
  static Api a({registerMediaRoutes, registerTagRoutes});
  return a;
}
i64 library() {
  static const i64 id = addLibrary("search");
  return id;
}
i64 add(const std::string& name, const std::vector<std::string>& tags = {}, const std::string& dir = "mroot") {
  // A library folder: outside of one the whole path is searched, and "sakuya" is in that of every test.
  static const i64 folder = sqlRun("INSERT INTO folders (library_id, path, created_at) VALUES (?, ?, 1)", library(), joinPath(dataDir(), "mroot"));
  (void)folder;
  const i64 id = addFile(library(), joinPath(dataDir(), dir, name));
  if (!tags.empty()) api().send("POST", "/api/media/tags-batch", {{"ids", {id}}, {"add", tags}});
  return id;
}
Json found(const std::string& query) { return sorted(pluck(api().get("/api/media?limit=100&" + query).json()["items"], "id")); }
Json q(const std::string& text) { return found("q=" + encode(text)); }
struct Items {
  i64 sakuya = add("sakuya_izayoi.png", {"maid", "silver_hair"});
  i64 remilia = add("remilia_scarlet.png", {"vampire", "silver_hair"});
  i64 dated = add("IMG_20240101_123.jpg");
};
const Items& items() {
  static const Items i;
  return i;
}
const Json NONE = Json::array();
}  // namespace

TEST("a name is found by whole words and by their beginning, not from the middle") {
  const auto& i = items();
  CHECK_EQ(q("sakuya_izayoi.png"), Json({i.sakuya}));
  CHECK_EQ(q("saku"), Json({i.sakuya}));
  CHECK_EQ(q("aku"), NONE);
  CHECK_EQ(q("2024"), Json({i.dated}));
  CHECK_EQ(q("0101"), NONE);
}

TEST("tags are searched too, words in any order, quoted ones together") {
  const auto& i = items();
  CHECK_EQ(q("vampire"), Json({i.remilia}));
  CHECK_EQ(q("silver_hair"), Json({i.sakuya, i.remilia}));
  CHECK_EQ(found("q=silver_hair&q=maid"), Json({i.sakuya}));
  CHECK_EQ(found("q=vampire&q=maid"), NONE);
  CHECK_EQ(q("izayoi sakuya"), Json({i.sakuya}));
  CHECK_EQ(q("sakuya maid"), Json({i.sakuya}));
  CHECK_EQ(q("\"sakuya izayoi\""), Json({i.sakuya}));
  CHECK_EQ(q("\"izayoi sakuya\""), NONE);
}

TEST("punctuation and operators are only text") {
  CHECK_EQ(q("---"), NONE);
  for (const char* text : {"a\" OR \"b", "AND", "*", "tags:x", "\"", "\"\"", "(", "NEAR(a b)"}) CHECK_EQ(api().get("/api/media?q=" + encode(text)).status, 200);
}

TEST("the tag filter wants all of them, and one named twice counts once") {
  const auto& i = items();
  CHECK_EQ(found("tags=silver_hair,maid"), Json({i.sakuya}));
  CHECK_EQ(found("tags=maid,vampire"), NONE);
  CHECK_EQ(found("tags=maid,maid"), Json({i.sakuya}));
  CHECK_EQ(found("tags=" + encode("Silver Hair,silver_hair,vampire")), Json({i.remilia}));
  CHECK_EQ(found("tags=never_made"), NONE);
}

TEST("the index follows renames, tags and deletes") {
  const i64 id = add("before_zebrafish.png");
  CHECK_EQ(q("zebrafish"), Json({id}));
  api().send("POST", "/api/media/rename-batch", {{"items", {{{"id", id}, {"filename", "after_quokka.png"}}}}});
  CHECK_EQ(q("zebrafish"), NONE);
  CHECK_EQ(q("quokka"), Json({id}));
  api().send("POST", "/api/media/tags-batch", {{"ids", {id}}, {"add", {"wombatology"}}});
  CHECK_EQ(q("wombatology"), Json({id}));
  api().send("POST", "/api/media/tags-batch", {{"ids", {id}}, {"remove", {"wombatology"}}});
  CHECK_EQ(q("wombatology"), NONE);
  sqlRun("DELETE FROM media WHERE id = ?", id);
  CHECK_EQ(q("quokka"), NONE);
}

TEST("Chinese and Japanese are found in the middle of a name") {
  const i64 tokyo = add("東京タワー夜景.png", {"砂漠"});
  for (const char* text : {"東京", "タワー", "夜景", "砂漠", "夜景 東京", "\"東京タワー\"", "\"夜景\" 東京"}) CHECK_EQ(q(text), Json({tokyo}));
  CHECK_EQ(q("大阪"), NONE);
}

TEST("folders above a library folder are not searched, the ones inside are") {
  const std::string root = joinPath(dataDir(), "secretparent", "holiday");
  sqlRun("INSERT INTO folders (library_id, path, created_at) VALUES (?, ?, 1)", library(), root);
  const i64 inside = add("beach/one.png", {}, "secretparent/holiday");
  CHECK_EQ(q("beach"), Json({inside}));
  CHECK_EQ(q("holiday"), Json({inside}));
  CHECK_EQ(q("secretparent"), NONE);
}

TEST("two shuffles differ in more than where they start") {
  for (int i = 0; i < 30; i++) add("shuffle-" + std::to_string(i) + ".png");
  auto order = [](int seed) { return pluck(api().get("/api/media?sort=random&limit=100&seed=" + std::to_string(seed)).json()["items"], "id"); };
  const Json a = order(1), b = order(2);
  CHECK_EQ(a, order(1));
  auto next = [](const Json& ids, const Json& id) { return ids[(std::find(ids.begin(), ids.end(), id) - ids.begin() + 1) % ids.size()]; };
  std::size_t same = 0;
  for (const auto& id : a) same += next(a, id) == next(b, id);
  CHECK(same < a.size() / 2);
}

TEST("display names: suggested by, shown everywhere, never two alike") {
  const i64 id = add("display.png");
  api().send("POST", "/api/media/tags-batch", {{"ids", {id}}, {"add", {"uraraka_ochako"}}, {"category", "character"}});
  api().send("POST", "/api/media/tags-batch", {{"ids", {id}}, {"add", {"froppy_tag"}}});
  auto rename = [](const std::string& tag, const Json& name) { return api().send("PATCH", "/api/tags/" + tag, {{"displayName", name}}); };
  const Json tag = {{"name", "uraraka_ochako"}, {"category", "character"}, {"displayName", "Zero Gravity"}};
  CHECK_EQ(rename("uraraka_ochako", "  Zero   Gravity ").json(), tag);
  Json counted = tag;
  counted["count"] = 1;
  CHECK_EQ(api().get("/api/tags?q=zero").json(), Json::array({counted}));
  CHECK_EQ(api().get("/api/tags?q=Grav&libraryId=" + std::to_string(library())).json(), Json::array({counted}));
  CHECK_EQ(q("gravity"), NONE);
  CHECK_EQ(pluck(api().get("/api/media/" + std::to_string(id)).json()["tags"], "displayName"), Json({"Zero Gravity", nullptr}));
  CHECK_EQ(api().get("/api/tags/info?names=uraraka_ochako,froppy_tag,no_such_tag").json(),
           Json::array({{{"name", "froppy_tag"}, {"category", "user"}, {"displayName", nullptr}}, tag}));

  const auto taken = rename("froppy_tag", "zero gravity");
  CHECK_EQ(taken.status, 409);
  CHECK_EQ(taken.json()["error"], "\"uraraka_ochako\" is already shown as \"Zero Gravity\"");
  CHECK_EQ(rename("froppy_tag", "Uraraka Ochako").json()["error"], "\"Uraraka Ochako\" is the name of another tag");
  CHECK_EQ(rename("uraraka_ochako", "").json()["displayName"], nullptr);
  CHECK_EQ(rename("uraraka_ochako", nullptr).status, 200);
  CHECK_EQ(api().get("/api/tags?q=zero").json(), NONE);
  CHECK_EQ(rename("no_such_tag", "x").status, 404);
}

TEST("tag suggestions take _ and % literally") {
  add("literal.png", {"long_hair", "longxhair", "100%_done"});
  for (const std::string scope : {std::string(), "&libraryId=" + std::to_string(library())}) {
    CHECK_EQ(pluck(api().get("/api/tags?q=long_h" + scope).json(), "name"), Json({"long_hair"}));
    CHECK_EQ(pluck(api().get("/api/tags?q=0%25_" + scope).json(), "name"), Json({"100%_done"}));
  }
}
