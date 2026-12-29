#include <set>

#include "helpers.hpp"
#include "routes/routes.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {
Api& api() {
  static Api a({registerMediaRoutes, registerBoardRoutes, registerTagRoutes});
  return a;
}
i64 library() {
  static const i64 id = addLibrary("list");
  return id;
}
std::string dir() { return joinPath(dataDir(), "files"); }
i64 file(const std::string& name, const NewMedia& m = {}) { return addFile(library(), joinPath(dir(), name), m); }
Json post(const std::string& path, const Json& body) { return api().send("POST", path, body).json(); }
Json tagsOf(i64 id) {
  return pluck(sqlAll("SELECT t.name FROM media_tags mt JOIN tags t ON t.id = mt.tag_id WHERE mt.media_id = ? ORDER BY t.name", id), "name");
}
/** Every id of a list, page by page. */
Json walk(const std::string& filter) {
  Json seen = Json::array();
  std::string cursor;
  for (int guard = 0; guard < 20; guard++) {
    const Json page = api().get("/api/media?" + filter + (cursor.empty() ? "" : "&cursor=" + cursor)).json();
    for (const auto& item : page["items"]) seen.push_back(item["id"]);
    if (page["nextCursor"].is_null()) break;
    cursor = page["nextCursor"].get<std::string>();
  }
  return seen;
}
}  // namespace

TEST("the first page carries the total of the filter, later ones leave it out") {
  for (int i = 0; i < 25; i++)
    addMedia(library(), "/nowhere/list-" + std::to_string(i) + ".png", {i % 2 ? "video" : "image", 100 + i, 1'700'000'000'000 + i});
  const Json first = api().get("/api/media?limit=10").json();
  CHECK_EQ(first["items"].size(), 10);
  CHECK_EQ(first["total"], 25);
  const Json second = api().get("/api/media?limit=10&cursor=" + first["nextCursor"].get<std::string>()).json();
  // null and not 0, which would read as "no matches".
  CHECK_EQ(second["total"], nullptr);
  CHECK_EQ(second["items"].size(), 10);
  CHECK_EQ(api().get("/api/media?limit=5&type=image").json()["total"], 13);
  CHECK_EQ(api().get("/api/media?limit=5&type=video").json()["total"], 12);
}

TEST("every sort walks the same order as /api/media/ids, page after page, each item once") {
  for (const std::string sort : {"recent", "name", "size", "random"})
    for (const std::string dir : {"asc", "desc"}) {
      const std::string filter = "sort=" + sort + "&dir=" + dir + "&seed=5";
      const Json seen = walk("limit=7&" + filter);
      CHECK_EQ(seen, api().get("/api/media/ids?" + filter).json()["ids"]);
      CHECK_EQ((std::set<i64>(seen.begin(), seen.end()).size()), 25);
    }
}

TEST("a row carries its library's name and how many tags it has") {
  const i64 smallest = api().get("/api/media?limit=1&sort=size&dir=asc").json()["items"][0]["id"].get<i64>();
  const i64 tag = sqlRun("INSERT INTO tags (name) VALUES ('list_tag')");
  sqlRun("INSERT INTO media_tags (media_id, tag_id) VALUES (?, ?)", smallest, tag);
  const Json items = api().get("/api/media?limit=2&sort=size&dir=asc").json()["items"];
  CHECK_EQ(pluck(items, "filename"), Json({"list-0.png", "list-1.png"}));
  CHECK_EQ(pluck(items, "libraryName"), Json({"list", "list"}));
  CHECK_EQ(pluck(items, "tagCount"), Json({1, 0}));
}

TEST("a cursor that is not a list of plain values is a 400") {
  auto status = [](const Json& cursor) { return api().get("/api/media?cursor=" + encodeCursor(cursor)).status; };
  CHECK_EQ(status(Json::array({Json{{"a", 1}}, 1})), 400);
  CHECK_EQ(status("ab"), 400);
  CHECK_EQ(status({0, 0}), 200);
}

TEST("tags-batch adds to all, removes where present, and keeps the counts right") {
  const i64 a = file("tag-a.png"), b = file("tag-b.png"), other = file("tag-c.png");
  post("/api/media/tags-batch", {{"ids", {a}}, {"add", {"solo"}}, {"category", "general"}});
  CHECK_EQ(post("/api/media/tags-batch", {{"ids", {a, b}}, {"add", {"beach"}}}), Json({{"ok", true}, {"updated", 2}, {"failed", Json::array()}}));
  CHECK_EQ(tagsOf(a), Json({"beach", "solo"}));
  CHECK_EQ(tagsOf(b), Json({"beach"}));
  CHECK_EQ(tagsOf(other), Json::array());
  // Only on one of them: nothing to do for the other, which is no failure.
  CHECK_EQ(post("/api/media/tags-batch", {{"ids", {a, b}}, {"remove", {"solo"}}})["updated"], 2);
  CHECK_EQ(tagsOf(a), Json({"beach"}));
  CHECK_EQ(sqlOne("SELECT usage_count FROM tags WHERE name = 'beach'"), 2);
  CHECK_EQ(sqlOne("SELECT usage_count FROM tags WHERE name = 'solo'"), 0);
}

TEST("tags-batch reports missing ids one by one and refuses a call with nothing to do") {
  const i64 a = file("tag-partial.png");
  const Json res = post("/api/media/tags-batch", {{"ids", {a, 999999}}, {"add", {"sunset"}}});
  CHECK_EQ(res["updated"], 1);
  CHECK_EQ(res["failed"], Json::array({{{"id", 999999}, {"error", "Not found"}}}));
  CHECK_EQ(api().send("POST", "/api/media/tags-batch", {{"ids", {a}}, {"add", Json::array()}}).status, 400);
}

TEST("a tag typed with spaces can be filtered on and removed the way it was added") {
  const i64 a = file("spaced.png"), b = file("spaced-batch.png");
  const std::string tags = "/api/media/" + std::to_string(a) + "/tags";
  api().send("PATCH", tags, {{"add", {"Blue Hair"}}});
  post("/api/media/tags-batch", {{"ids", {b}}, {"add", {"Blue Hair"}}});
  CHECK_EQ(tagsOf(a), Json({"blue_hair"}));
  CHECK_EQ(sorted(pluck(api().get("/api/media?tags=Blue%20Hair").json()["items"], "id")), Json({a, b}));
  const Json detail = api().send("PATCH", tags, {{"remove", {"Blue Hair"}}}).json();
  CHECK_EQ(detail["tags"], Json::array());
}

TEST("like-batch sets the time and clears it again") {
  const i64 a = file("like-a.png"), b = file("like-b.png", {.liked = true});
  CHECK_EQ(post("/api/media/like-batch", {{"ids", {a, b}}, {"liked", true}})["updated"], 2);
  CHECK(sqlOne("SELECT liked_at FROM media WHERE id = ?", a) > 0);
  CHECK_EQ(sorted(api().get("/api/media/ids?liked=1").json()["ids"]), Json({a, b}));
  post("/api/media/like-batch", {{"ids", {a, b}}, {"liked", false}});
  CHECK_EQ(sqlOne("SELECT liked_at FROM media WHERE id = ?", a), nullptr);
  CHECK_EQ(api().get("/api/media/ids?liked=1").json()["total"], 0);
}

TEST("rename-batch moves files, refuses collisions and other folders, and applies the rest") {
  const i64 ok = file("ok.png"), one = file("one.png"), two = file("two.png"), sneaky = file("sneaky.png"), occupied = file("taken.png"),
            blocked = file("blocked.png"), same = file("noop.png");
  file("bystander.png");
  file("ghost.png");
  removeAll(joinPath(dir(), "ghost.png"));  // its row still owns the path
  const Json res = post("/api/media/rename-batch", {{"items",
                                                     {{{"id", ok}, {"filename", "renamed.png"}},
                                                      {{"id", one}, {"filename", "same.png"}},
                                                      {{"id", two}, {"filename", "same.png"}},
                                                      {{"id", sneaky}, {"filename", "../escaped.png"}},
                                                      {{"id", occupied}, {"filename", "bystander.png"}},
                                                      {{"id", blocked}, {"filename", "ghost.png"}},
                                                      {{"id", same}, {"filename", "noop.png"}}}}});
  CHECK_EQ(res["updated"], 3);
  CHECK_EQ(res["failed"], Json::array({{{"id", two}, {"error", "Two files would end up with the same name"}},
                                       {{"id", occupied}, {"error", "A file with that name already exists"}},
                                       {{"id", blocked}, {"error", "Another item already has that name"}}}));
  CHECK_EQ(readFile(joinPath(dir(), "renamed.png")), "ok.png");
  CHECK_EQ(readFile(joinPath(dir(), "escaped.png")), "sneaky.png");
  CHECK_EQ(readFile(joinPath(dir(), "bystander.png")), "bystander.png");
  CHECK_EQ(readFile(joinPath(dir(), "blocked.png")), "blocked.png");
  CHECK_EQ(sqlOne("SELECT path FROM media WHERE id = ?", sneaky), joinPath(dir(), "escaped.png"));
}

TEST("a rename that only changes case goes through, unless another file holds that name") {
  const i64 lone = file("case/Lone.PNG");
  auto rename = [](i64 id, const char* name) { return api().send("PATCH", "/api/media/" + std::to_string(id) + "/rename", {{"filename", name}}).status; };
  CHECK_EQ(rename(lone, "lone.png"), 200);
  CHECK_EQ(listDir(joinPath(dir(), "case")).size(), 1);
  const i64 upper = file("case/Pair.PNG");
  if (exists(joinPath(dir(), "case", "pair.png"))) return;  // this file system doesn't tell case apart
  writeFile(joinPath(dir(), "case", "pair.png"), "someone else");
  CHECK_EQ(rename(upper, "pair.png"), 409);
  CHECK_EQ(readFile(joinPath(dir(), "case", "pair.png")), "someone else");
}

TEST("by-ids answers in the order asked and leaves out unknown ones; tags-summary counts") {
  const i64 a = file("order-a.png"), b = file("order-b.png");
  CHECK_EQ(pluck(post("/api/media/by-ids", {{"ids", {b, 999999, a}}}), "id"), Json({b, a}));
  post("/api/media/tags-batch", {{"ids", {a, b}}, {"add", {"shared"}}});
  post("/api/media/tags-batch", {{"ids", {a}}, {"add", {"lonely"}}});
  CHECK_EQ(post("/api/media/tags-summary", {{"ids", {a, b}}}),
           Json::array({{{"name", "shared"}, {"category", "user"}, {"displayName", nullptr}, {"count", 2}},
                        {{"name", "lonely"}, {"category", "user"}, {"displayName", nullptr}, {"count", 1}}}));
}

TEST("a board filters the list, shows on the item, and lets go of what is deleted") {
  const i64 on = file("on.png"), keep = file("keep.png");
  const Json board = api().send("POST", "/api/boards", {{"name", " Trip "}}).json();
  const std::string url = "/api/boards/" + board["id"].dump();
  CHECK_EQ(board["name"], "Trip");
  CHECK_EQ(post(url + "/media", {{"mediaIds", {on, keep, 999999}}})["itemCount"], 2);
  CHECK_EQ(post(url + "/media/remove-batch", {{"mediaIds", {keep, 999999}}})["itemCount"], 1);
  const Json listed = api().get("/api/media?boardId=" + board["id"].dump()).json();
  CHECK_EQ(pluck(listed["items"], "id"), Json({on}));
  CHECK_EQ(listed["total"], 1);
  CHECK_EQ(pluck(api().get("/api/media/" + std::to_string(on)).json()["boards"], "name"), Json({"Trip"}));
  sqlRun("DELETE FROM media WHERE id = ?", on);
  CHECK_EQ(sqlOne("SELECT COUNT(*) FROM board_media"), 0);
  post(url + "/media", {{"mediaIds", {keep}}});
  api().send("DELETE", url);
  CHECK_EQ(sqlOne("SELECT COUNT(*) FROM board_media"), 0);
  CHECK_EQ(sqlOne("SELECT COUNT(*) FROM media WHERE id = ?", keep), 1);
  CHECK_EQ(api().get(url).status, 404);
}

TEST("a saved search under a name that exists replaces it") {
  api().send("POST", "/api/saved-searches", {{"name", "cats"}, {"query", "q=cat"}});
  CHECK_EQ(api().send("POST", "/api/saved-searches", {{"name", "cats"}, {"query", "q=kitten"}}).status, 201);
  const Json all = api().get("/api/saved-searches").json();
  CHECK_EQ(pluck(all, "query"), Json({"q=kitten"}));
  api().send("DELETE", "/api/saved-searches/" + all[0]["id"].dump());
  CHECK_EQ(api().get("/api/saved-searches").json(), Json::array());
}

TEST("progress: a skip is not a view, and watch time adds up") {
  const i64 id = file("watched.png");
  const std::string url = "/api/media/" + std::to_string(id) + "/progress";
  api().send("PATCH", url, {{"view", true}, {"openSeconds", 0.5}});
  CHECK_EQ(sqlOne("SELECT last_viewed_at FROM media WHERE id = ?", id), nullptr);
  api().send("PATCH", url, {{"view", true}, {"openSeconds", 3}, {"watchedDelta", 1.5}});
  api().send("PATCH", url, {{"watchedDelta", 2}, {"dwellDelta", 4}, {"progress", 0.25}});
  const Json m = api().get("/api/media/" + std::to_string(id)).json();
  CHECK_EQ(Json({m["viewCount"], m["watchedSeconds"], m["dwellSeconds"], m["viewProgress"]}), Json({1, 3.5, 4, 0.25}));
  CHECK_EQ(api().send("PATCH", url, {{"progress", 2}}).status, 400);
}

TEST("duplicates are grouped with the oldest first, the most wasteful group on top") {
  auto dup = [](const char* name, i64 size, i64 at, const char* hash) {
    const i64 id = addMedia(library(), std::string("/dup/") + name, {"image", size, at});
    sqlRun("UPDATE media SET content_hash = ? WHERE id = ?", hash, id);
    return id;
  };
  const i64 late = dup("late", 10, 5, "aa"), early = dup("early", 10, 1, "aa"), big1 = dup("big1", 100, 1, "bb"), big2 = dup("big2", 100, 2, "bb");
  dup("alone", 5, 1, "cc");
  const Json res = api().get("/api/media/duplicates").json();
  CHECK_EQ(Json({res["groupCount"], res["fileCount"], res["wastedBytes"]}), Json({2, 4, 110}));
  CHECK_EQ(pluck(res["groups"][0]["items"], "id"), Json({big1, big2}));
  CHECK_EQ(pluck(res["groups"][1]["items"], "id"), Json({early, late}));
}
