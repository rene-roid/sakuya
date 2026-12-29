#include "files.hpp"
#include "services/tags.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {
Api& api() {
  static Api a({registerMediaRoutes, registerLibraryRoutes, registerTagRoutes, registerDownloaderRoutes});
  return a;
}
i64 add(i64 library, const std::string& name, const std::vector<std::string>& tags) {
  const i64 id = addMedia(library, "/tmp/removal-" + name);
  Locked lock;
  std::vector<i64> ids;
  for (const auto& tag : tags) {
    ids.push_back(upsertTag(tag, "user"));
    linkTag(id, ids.back(), TagSource::User);
  }
  refreshUsageCounts(ids);
  return id;
}
Json usage(const std::string& tag) { return sqlOne("SELECT usage_count FROM tags WHERE name = ?", tag); }
bool inLibrary(i64 id) { return !sqlOne("SELECT 1 FROM media WHERE id = ?", id).is_null(); }
int del(const std::string& path) { return api().send("DELETE", path).status; }
std::string media(i64 id) { return "/api/media/" + std::to_string(id); }

/** A library with `/root` and `/root/nested` attached and one indexed file in each. */
struct Nested {
  i64 outer, inner, outerFile, innerFile;
};
Nested nestedLibrary(const std::string& name) {
  const i64 library = addLibrary(name);
  const std::string root = at("removal-" + name), inner = joinPath(root, "nested");
  const auto folder = [&](const std::string& path) { return sqlRun("INSERT INTO folders (library_id, path, created_at) VALUES (?, ?, 1)", library, path); };
  return {folder(root), folder(inner), addMedia(library, joinPath(root, "top.png")), addMedia(library, joinPath(inner, "deep.png"))};
}
}  // namespace

TEST("deleting media updates tag usage counts and clears a library cover pointing at it") {
  const i64 library = addLibrary("delete-one"), a = add(library, "a.png", {"only_on_a", "shared"});
  add(library, "b.png", {"shared"});
  sqlRun("UPDATE libraries SET thumbnail_media_id = ? WHERE id = ?", a, library);
  CHECK_EQ(Json({usage("only_on_a"), usage("shared")}), Json({1, 2}));
  CHECK_EQ(del(media(a)), 200);
  // A stale count kept "only_on_a" in the tag sidebar, leading to an empty result.
  CHECK_EQ(Json({usage("only_on_a"), usage("shared")}), Json({0, 1}));
  CHECK_EQ(sqlOne("SELECT thumbnail_media_id FROM libraries WHERE id = ?", library), nullptr);
  CHECK_EQ(api().get("/api/tags?q=only_on_a").json(), Json::array());
}

TEST("deleting many updates tag usage counts") {
  const i64 library = addLibrary("delete-batch");
  Json ids = Json::array();
  for (int i = 0; i < 250; i++) ids.push_back(add(library, "batch-" + std::to_string(i) + ".png", {"batch_tag"}));
  CHECK_EQ(usage("batch_tag"), 250);
  CHECK_EQ(api().send("POST", "/api/media/delete-batch", {{"ids", ids}}).json()["deleted"], 250);
  CHECK_EQ(usage("batch_tag"), 0);
  CHECK_EQ(rowsIn(library), Json::array());
}

TEST("deleting a library removes its media, tag links and job schedules") {
  const i64 library = addLibrary("delete-lib"), a = add(library, "lib-a.png", {"lib_tag"});
  sqlRun("INSERT INTO job_schedules (job_type, library_id, mode, interval_minutes) VALUES ('scan', ?, 'interval', 60)", library);
  CHECK_EQ(del("/api/libraries/" + std::to_string(library)), 200);
  CHECK(!inLibrary(a));
  CHECK_EQ(sqlOne("SELECT COUNT(*) FROM media_tags WHERE media_id = ?", a), 0);
  // A leftover schedule kept trying to scan the deleted library.
  CHECK_EQ(sqlOne("SELECT COUNT(*) FROM job_schedules WHERE library_id = ?", library), 0);
  CHECK_EQ(usage("lib_tag"), 0);
}

TEST("a removal in steps takes the files along and runs what goes with it in the same step") {
  const i64 library = addLibrary("steps");
  std::vector<i64> ids;
  for (int i = 0; i < 230; i++) ids.push_back(addMedia(library, "/tmp/step-" + std::to_string(i)));
  Locked lock;
  writeFile(thumbPathFor(ids[0]), "x");
  writeFile(spritePathFor(ids[229]), "x");
  std::size_t told = 0;
  // Stopped halfway, the steps before stay done and the failed one is undone.
  CHECK_THROWS(removeMediaRows(ids, [&](const std::vector<i64>& part) {
    if ((told += part.size()) > 200) throw std::runtime_error("stop");
  }), "stop");
  CHECK_EQ(db().count("SELECT COUNT(*) FROM media WHERE library_id = ?", library), 30);
  CHECK(!exists(thumbPathFor(ids[0])) && exists(spritePathFor(ids[229])));
  removeMediaRows(ids);
  CHECK_EQ(db().count("SELECT COUNT(*) FROM media WHERE library_id = ?", library), 0);
  CHECK(!exists(spritePathFor(ids[229])));
}

TEST("library tag autocomplete reflects every tag edit and delete since the last keystroke") {
  const i64 library = addLibrary("autocomplete"), a = add(library, "auto-a.png", {}), b = add(library, "auto-b.png", {});
  const auto suggest = [&] {
    Json out = Json::array();
    for (const auto& tag : api().get("/api/tags?libraryId=" + std::to_string(library) + "&q=auto_").json())
      out.push_back(tag["name"].get<std::string>() + ":" + tag["count"].dump());
    return out;
  };
  CHECK_EQ(suggest(), Json::array());
  api().send("PATCH", media(a) + "/tags", {{"add", {"auto_one", "auto_two"}}});
  CHECK_EQ(suggest(), Json({"auto_one:1", "auto_two:1"}));
  api().send("POST", "/api/media/tags-batch", {{"ids", {a, b}}, {"add", Json::array({"auto_two"})}});
  CHECK_EQ(suggest(), Json({"auto_two:2", "auto_one:1"}));
  api().send("PATCH", media(a) + "/tags", {{"remove", Json::array({"auto_one"})}});
  CHECK_EQ(suggest(), Json::array({"auto_two:2"}));
  del(media(b));
  CHECK_EQ(suggest(), Json::array({"auto_two:1"}));
}

TEST("detaching a folder keeps media under a nested folder that is still attached") {
  const Nested n = nestedLibrary("detach-outer");
  CHECK_EQ(del("/api/folders/" + std::to_string(n.outer)), 200);
  CHECK(!inLibrary(n.outerFile) && inLibrary(n.innerFile));
}

TEST("detaching a nested folder keeps its media, which the outer folder still covers") {
  const Nested n = nestedLibrary("detach-inner");
  CHECK_EQ(del("/api/folders/" + std::to_string(n.inner)), 200);
  CHECK(inLibrary(n.outerFile) && inLibrary(n.innerFile));
}

TEST("a folder that holds, or lies in, one of another library is refused by hand and by the downloader") {
  const Nested n = nestedLibrary("shared");
  const i64 other = addLibrary("other");
  const std::string above = at("shared-parent"), taken = joinPath(above, "taken");
  makeDirs(taken);
  sqlRun("UPDATE folders SET path = ? WHERE id = ?", taken, n.outer);
  for (const auto& folder : {above, taken}) {
    CHECK_EQ(api().send("POST", "/api/libraries/" + std::to_string(other) + "/folders", {{"path", folder}}).status, 409);
    CHECK_EQ(api().send("POST", "/api/downloader/batches",
                        {{"libraryId", other}, {"folderPath", folder}, {"urls", Json::array({"https://example.com/a"})}}).status, 409);
  }
  CHECK_EQ(sqlOne("SELECT COUNT(*) FROM folders WHERE library_id = ?", other), 0);
}
