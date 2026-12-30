#include "files.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {
constexpr i64 DAY = 86'400'000;

Api& api() {
  static Api a({registerMediaRoutes, registerLibraryRoutes, registerTagRoutes, registerBoardRoutes, registerSystemRoutes, registerTrashRoutes});
  return a;
}
std::string root() { return at("library"); }
std::string inRoot(const std::string& name) { return joinPath(root(), name); }
i64 library() {
  static const i64 id = [] {
    const i64 lib = addLibrary("Trash test");
    attach(lib, root());
    return lib;
  }();
  return id;
}
void writeImage(const std::string& name, const std::string& colour) { writePng(inRoot(name), colour, 16, 16); }
void rescan() { CHECK_EQ(scan(library())["status"], "done"); }
Json listed() { return pluck(rowsIn(library()), "filename"); }
/** Null when there is none. */
Json idOf(const std::string& name) { return sqlOne("SELECT id FROM media WHERE filename = ?", name); }
/** A picture that was just indexed. */
i64 indexed(const std::string& name, const std::string& colour) {
  writeImage(name, colour);
  rescan();
  return idOf(name).get<i64>();
}
std::string media(i64 id, const std::string& rest = "") { return "/api/media/" + std::to_string(id) + rest; }
int remove(i64 id) { return api().send("DELETE", media(id)).status; }
Json removeBatch(const Json& ids) { return api().send("POST", "/api/media/delete-batch", {{"ids", ids}}).json(); }
Json trash() { return api().get("/api/trash").json(); }
Json trashNames() { return sorted(pluck(trash()["items"], "filename")); }
Json itemOf(i64 mediaId) {
  const Json now = trash();
  for (const auto& item : now["items"])
    if (item["mediaId"] == mediaId) return item;
  fail(__FILE__, __LINE__, "item " + std::to_string(mediaId) + " is not in the trash");
}
Reply restore(const Json& item) { return api().send("POST", "/api/trash/" + item["id"].dump() + "/restore"); }
Json empty() { return api().send("DELETE", "/api/trash").json(); }
void addTags(i64 id, const Json& names) { api().send("PATCH", media(id, "/tags"), {{"add", names}}); }
Json tagsOf(i64 id) { return sorted(pluck(api().get(media(id)).json()["tags"], "name")); }
std::string trashDirNow() {
  Locked lock;
  return trashDir();
}
std::vector<std::string> trashFolders() { return namesIn(trashDirNow()); }
std::string thumbOf(i64 id) { return at("thumbnails/" + std::to_string(id) + ".webp"); }
std::string transcodeOf(i64 id) { return at("transcodes/" + std::to_string(id) + ".mp4"); }
void finish() {
  Locked lock;
  finishInterrupted();
}
/** Other steps for `moveFile` while this lives. */
struct Moves {
  Moves() { fileMoves() = {}; }
  ~Moves() { fileMoves() = {}; }
  FileMoves* operator->() { return &fileMoves(); }
};
/** What the system says when two paths are on different drives. */
bool otherDrive(const std::string&, const std::string&) { return false; }
std::vector<std::string> partials(const std::string& dir) {
  auto names = namesIn(dir);
  std::erase_if(names, [](const std::string& name) { return !endsWith(name, ".sakuya-partial"); });
  return names;
}
}  // namespace

TEST("delete moves the file into the trash and restore brings it back with its tags, like and board") {
  writeImage("red.png", "#ff0000");
  writeImage("green.png", "#00ff00");
  writeImage("blue.png", "#0000ff");
  writeImage("grey.png", "#808080");
  library();
  rescan();
  CHECK_EQ(listed(), Json({"blue.png", "green.png", "grey.png", "red.png"}));

  const i64 id = idOf("red.png").get<i64>();
  addTags(id, {"crimson", "sunset"});
  api().send("PATCH", media(id, "/like"), {{"liked", true}});
  const Json board = api().send("POST", "/api/boards", {{"name", "Reds"}}).json();
  api().send("POST", "/api/boards/" + board["id"].dump() + "/media", {{"mediaIds", {id}}});
  sqlRun("INSERT INTO media_feedback (media_id, kind, at) VALUES (?, 'less', 7)", id);
  sqlRun("UPDATE libraries SET thumbnail_media_id = ? WHERE id = ?", id, library());
  CHECK(exists(thumbOf(id)));
  writeFile(transcodeOf(id), "transcoded");
  const Json before = sqlAll("SELECT * FROM media WHERE id = ?", id);

  CHECK_EQ(remove(id), 200);
  CHECK(!exists(transcodeOf(id)) && !exists(thumbOf(id)) && !exists(inRoot("red.png")));
  CHECK_EQ(listed(), Json({"blue.png", "green.png", "grey.png"}));
  const Json now = trash();
  CHECK_EQ(Json({now["count"], now["retentionDays"]}), Json({1, 30}));
  const Json item = now["items"][0];
  CHECK_EQ(Json({item["mediaId"], item["filename"], item["type"], item["libraryName"], item["originalPath"]}),
           Json({id, "red.png", "image", "Trash test", inRoot("red.png")}));
  CHECK_EQ(item["expiresAt"].get<i64>() - item["trashedAt"].get<i64>(), 30 * DAY);
  CHECK_EQ(now["totalBytes"], item["sizeBytes"]);
  CHECK_EQ(item["sizeBytes"], statFile(joinPath(trashDirNow(), trashFolders()[0], "red.png"))->size);
  CHECK_EQ(api().get("/api/trash/" + item["id"].dump() + "/thumb").header("content-type"), "image/webp");

  CHECK_EQ(restore(item).json(), Json({{"ok", true}, {"mediaId", id}, {"path", inRoot("red.png")}, {"renamed", false}}));
  CHECK(exists(inRoot("red.png")) && exists(thumbOf(id)));
  CHECK_EQ(readFile(transcodeOf(id)), "transcoded");
  CHECK_EQ(listed(), Json({"blue.png", "green.png", "grey.png", "red.png"}));
  const Json detail = api().get(media(id)).json();
  CHECK_EQ(tagsOf(id), Json({"crimson", "sunset"}));
  CHECK_EQ(detail["liked"], true);
  CHECK_EQ(pluck(detail["boards"], "name"), Json::array({"Reds"}));
  CHECK_EQ(sqlOne("SELECT usage_count FROM tags WHERE name = 'crimson'"), 1);
  CHECK_EQ(sqlOne("SELECT at FROM media_feedback WHERE media_id = ? AND kind = 'less'", id), 7);
  CHECK_EQ(sqlOne("SELECT thumbnail_media_id FROM libraries WHERE id = ?", library()), id);
  CHECK_EQ(sqlAll("SELECT * FROM media WHERE id = ?", id), before);
  CHECK_EQ(trash()["count"], 0);
  CHECK(trashFolders().empty());
}

TEST("a rescan does not re-add a trashed file") {
  removeBatch(Json::array({idOf("blue.png")}));
  rescan();
  CHECK_EQ(listed(), Json({"green.png", "grey.png", "red.png"}));
  CHECK_EQ(trashNames(), Json::array({"blue.png"}));
}

TEST("a file now at the original path makes restore bring the item back under a new name") {
  const Json item = trash()["items"][0];
  writeImage("blue.png", "#0000aa");
  CHECK_EQ(restore(item).json(),
           Json({{"ok", true}, {"mediaId", item["mediaId"]}, {"path", inRoot("blue (restored).png")}, {"renamed", true}}));
  CHECK(exists(inRoot("blue.png")) && exists(inRoot("blue (restored).png")));
  rescan();
  CHECK_EQ(listed(), Json({"blue (restored).png", "blue.png", "green.png", "grey.png", "red.png"}));
}

TEST("restore answers 409 with the path when the original folder is gone, and the item stays") {
  const i64 id = [] {
    writeImage("sub/yellow.png", "#ffff00");
    rescan();
    return idOf("yellow.png").get<i64>();
  }();
  remove(id);
  removeAll(inRoot("sub"));
  const Json item = itemOf(id);
  const Reply res = restore(item);
  CHECK_EQ(res.status, 409);
  CHECK_EQ(res.json(), Json({{"error", "The folder " + inRoot("sub") + " no longer exists"}}));
  CHECK_EQ(trashNames(), Json::array({"yellow.png"}));
  CHECK_EQ(api().send("DELETE", "/api/trash/" + item["id"].dump()).json(), Json({{"ok", true}, {"removed", 1}, {"freedBytes", item["sizeBytes"]}}));
  CHECK_EQ(trash()["count"], 0);
  CHECK_EQ(restore(item).json(), Json({{"error", "Not in the trash"}}));
}

TEST("a file that cannot be moved keeps its row and is reported as failed") {
  if (isRoot()) return;
  const std::string locked = inRoot("locked");
  writeImage("locked/cyan.png", "#00ffff");
  rescan();
  const Json id = idOf("cyan.png");
  const auto refused = [&] {
    const Json res = removeBatch(Json::array({id}));
    CHECK_EQ(res["deleted"], 0);
    CHECK_EQ(pluck(res["failed"], "id"), Json::array({id}));
    CHECK(startsWith(res["failed"][0]["error"].get<std::string>(), "Could not move to trash: "));
    CHECK_EQ(idOf("cyan.png"), id);
    CHECK_EQ(trash()["count"], 0);
    CHECK(trashFolders().empty());
  };
  {
    const Mode readOnly(locked, 0555);
    refused();
    // On another drive the copy works and only deleting the original fails: then the copy goes.
    Moves moves;
    moves->rename = otherDrive;
    refused();
  }
  CHECK(exists(joinPath(locked, "cyan.png")));
}

TEST("cleanup purges only items trashed more than 30 days ago") {
  removeBatch(Json::array({idOf("green.png"), idOf("grey.png")}));
  sqlRun("UPDATE trash SET trashed_at = ? WHERE filename = 'green.png'", nowMs() - 31 * DAY);
  sqlRun("UPDATE trash SET trashed_at = ? WHERE filename = 'grey.png'", nowMs() - 29 * DAY);
  CHECK_EQ(api().send("POST", "/api/system/cleanup").json()["purgedTrash"], 1);
  CHECK_EQ(trashNames(), Json::array({"grey.png"}));
  CHECK_EQ(trashFolders().size(), 1);
}

TEST("empty trash deletes every item and its files") {
  removeBatch(Json::array({idOf("red.png"), idOf("blue.png")}));
  makeDirs(joinPath(trashDirNow(), "left-behind"));
  const Json before = trash();
  CHECK_EQ(trashNames(), Json({"blue.png", "grey.png", "red.png"}));
  CHECK_EQ(empty(), Json({{"ok", true}, {"removed", 3}, {"freedBytes", before["totalBytes"]}}));
  CHECK_EQ(trash(), Json({{"items", Json::array()}, {"count", 0}, {"totalBytes", 0}, {"retentionDays", 30}}));
  CHECK(trashFolders().empty());
  CHECK(!exists(inRoot("red.png")));
}

TEST("moveFile copies then deletes when the target is on another drive, keeping the date") {
  const std::string from = at("cross-src.bin"), to = at("cross-dst.bin");
  writeFile(from, "payload");
  setMtime(from, 1714564800123);
  Moves moves;
  moves->rename = otherDrive;
  moveFile(from, to);
  CHECK(!exists(from));
  CHECK_EQ(readFile(to), "payload");
  CHECK_EQ(statFile(to)->mtimeMs, 1714564800123);
}

TEST("moveFile leaves the source alone on any other error") {
  const std::string from = at("perm-src.bin"), to = at("perm-dst.bin");
  writeFile(from, "payload");
  Moves moves;
  moves->rename = [](const std::string&, const std::string&) -> bool { throw std::runtime_error("permission denied"); };
  CHECK_THROWS(moveFile(from, to), "permission denied");
  CHECK_EQ(readFile(from), "payload");
  CHECK(!exists(to));
  // A copy that comes out short is no copy, and one that would replace a file is not made.
  moves->rename = otherDrive;
  moves->copy = [](const std::string&, const std::string& target) { writeFile(target, "pay"); };
  CHECK_THROWS(moveFile(from, to), "not complete");
  moves->copy = copyFile;
  writeFile(to, "someone else");
  CHECK_THROWS(moveFile(from, to), "already exists");
  CHECK_EQ(readFile(from) + readFile(to), "payloadsomeone else");
  CHECK(partials(dataDir()).empty());
}

TEST("emptying the trash while a bulk delete is still moving files leaves that delete whole") {
  Json ids = Json::array();
  for (int i = 0; i < 40; i++) writeImage("bulk/b" + std::to_string(i) + ".png", "#445566");
  rescan();
  for (int i = 0; i < 40; i++) ids.push_back(idOf("b" + std::to_string(i) + ".png"));

  std::atomic<int> landed = 0;
  std::atomic<bool> emptied = false;
  Moves moves;
  moves->rename = [&](const std::string& from, const std::string& to) {
    const bool done = tryRename(from, to);
    // The rest waits until the trash was emptied under it.
    if (++landed >= 5)
      while (!emptied) sleepMs(1);
    return done;
  };
  Json deleted;
  std::thread deleting([&] { deleted = removeBatch(ids); });
  while (landed < 5) sleepMs(1);
  const Json recorded = sqlOne("SELECT COUNT(*) FROM trash");
  {
    Locked lock;
    emptyTrash();
  }
  emptied = true;
  deleting.join();
  CHECK_EQ(recorded, 0);
  CHECK_EQ(deleted, Json({{"ok", true}, {"deleted", 40}, {"failed", Json::array()}}));
  const Json rows = sqlAll("SELECT trashed_path AS dir, filename FROM trash");
  CHECK_EQ(rows.size(), 40);
  for (const auto& row : rows) CHECK(exists(joinPath(trashDirNow(), row["dir"].get<std::string>(), row["filename"].get<std::string>())));
  const Json item = trash()["items"][0];
  CHECK_EQ(restore(item).status, 200);
  CHECK(exists(inRoot("bulk/" + item["filename"].get<std::string>())));
  empty();
}

TEST("a delete whose database write fails puts the file and its thumbnail and transcode back") {
  const i64 id = indexed("orange.png", "#ff8800");
  writeFile(transcodeOf(id), "transcoded");
  writeFile(inRoot("orange.png.json"), "{}");
  sqlRun("CREATE TEMP TRIGGER trash_fails BEFORE INSERT ON trash BEGIN SELECT RAISE(ABORT, 'disk full'); END");
  const int status = remove(id);
  sqlRun("DROP TRIGGER temp.trash_fails");
  CHECK_EQ(status, 500);
  CHECK_EQ(idOf("orange.png"), id);
  CHECK(exists(inRoot("orange.png")) && exists(inRoot("orange.png.json")) && exists(thumbOf(id)));
  CHECK_EQ(readFile(transcodeOf(id)), "transcoded");
  CHECK(trashFolders().empty());
}

TEST("a gallery-dl sidecar goes to the trash with its file and comes back on restore") {
  const std::string sidecar = inRoot("post.png.json");
  writeImage("post.png", "#123456");
  writeFile(sidecar, R"({"category":"danbooru","id":7,"tag_string_artist":"david_revoy"})");
  rescan();
  const i64 id = idOf("post.png").get<i64>();
  const auto tags = [&] { return sqlAll("SELECT t.name, mt.source FROM media_tags mt JOIN tags t ON t.id = mt.tag_id WHERE media_id = ?", id); };
  const Json fromSidecar = Json::array({{{"name", "david_revoy"}, {"source", "meta"}}});
  CHECK_EQ(tags(), fromSidecar);
  CHECK_EQ(remove(id), 200);
  CHECK(!exists(sidecar));
  // Under another name when the file's own is taken.
  writeImage("post.png", "#ffffff");
  CHECK_EQ(restore(itemOf(id)).json()["renamed"], true);
  CHECK(contains(readFile(inRoot("post (restored).png.json")), "david_revoy"));
  rescan();
  CHECK_EQ(tags(), fromSidecar);
}

TEST("a delete killed after moving the files is finished at the next start, and can be undone") {
  writeFile(inRoot("killed.png.json"), R"({"category":"x"})");
  const i64 id = indexed("killed.png", "#0a0b0c");
  addTags(id, {"kept_tag"});
  // The state between moving the file and writing its trash row. "lk3m5n8o" is a time in base 36.
  const std::string entry = joinPath(trashDirNow(), "lk3m5n8o-" + std::to_string(id)), leftover = joinPath(trashDirNow(), "abc123-999999");
  makeDirs(entry);
  makeDirs(leftover);
  renameFile(inRoot("killed.png"), joinPath(entry, "killed.png"));

  // Not even a scan that starts first drops the row, and its tags with it.
  rescan();
  CHECK_EQ(idOf("killed.png"), nullptr);
  const Json item = itemOf(id);
  CHECK_EQ(item["trashedAt"], i64(std::stoll("lk3m5n8o", nullptr, 36)));
  CHECK(!exists(inRoot("killed.png.json")));
  CHECK_EQ(restore(item).status, 200);
  CHECK(exists(inRoot("killed.png.json")) && exists(thumbOf(id)));
  CHECK_EQ(tagsOf(id), Json::array({"kept_tag"}));
  // Nothing in the library claims this one, so it is left for "Empty trash".
  CHECK(exists(leftover));
  removeAll(leftover);
}

TEST("a tag merged away while its item was in the trash comes back as the tag it was merged into") {
  const i64 id = indexed("merged.png", "#0d0e0f");
  addTags(id, {"old_name"});
  remove(id);
  CHECK(api().send("POST", "/api/tag-relations/siblings", {{"from", "old_name"}, {"to", "new_name"}}).status < 300);
  restore(itemOf(id));
  CHECK_EQ(tagsOf(id), Json::array({"new_name"}));
}

TEST("a copy to another drive only takes the name of the file once it is whole") {
  const std::string from = at("whole-src.bin"), to = at("whole-dst.bin");
  writeFile(from, "payload");
  // What a killed server leaves behind: whatever was written so far, under the name it was written to.
  std::vector<std::string> during;
  Moves moves;
  moves->rename = otherDrive;
  moves->copy = [&](const std::string& source, const std::string& target) {
    copyFile(source, target);
    during = partials(dataDir());
    CHECK(!exists(to));
  };
  moveFile(from, to);
  CHECK_EQ(during.size(), 1);
  // Hidden, so a scan passes over it.
  CHECK(startsWith(during[0], "."));
  CHECK_EQ(readFile(to), "payload");
  CHECK(partials(dataDir()).empty());
}

TEST("a delete killed while it copied to another drive leaves nothing behind in the trash") {
  empty();
  const i64 id = indexed("copying.png", "#0b0c0d");
  const std::string bytes = readFile(inRoot("copying.png")), entry = joinPath(trashDirNow(), "abc124-" + std::to_string(id));
  // Killed before the copy was whole, by this version or by one that copied under the final name.
  for (const char* name : {".unfinished.sakuya-partial", "copying.png"}) {
    makeDirs(entry);
    writeFile(joinPath(entry, name), bytes.substr(0, 20));
    finish();
    CHECK(!exists(entry));
  }
  // Killed by a restore that had yet to tidy up: the thumbnail is still in the entry.
  makeDirs(joinPath(entry, ".derived"));
  renameFile(thumbOf(id), joinPath(entry, ".derived", "thumb.webp"));
  finish();
  CHECK(!exists(entry) && exists(thumbOf(id)));
  // Another file has taken the name since: the trashed one is the only copy, so it stays.
  makeDirs(entry);
  writeFile(joinPath(entry, "copying.png"), bytes + bytes);
  finish();
  CHECK(exists(joinPath(entry, "copying.png")));
  std::string other = bytes;
  other[other.size() / 2] ^= 1;
  writeFile(joinPath(entry, "copying.png"), other);
  finish();
  CHECK(exists(joinPath(entry, "copying.png")));
  empty();
}

TEST("a restore killed after moving the file is finished at the next start, tags and all") {
  for (const bool taken : {false, true}) {
    const std::string name = taken ? "cut-taken.png" : "cut-short.png";
    const i64 id = indexed(name, taken ? "#1a2b3c" : "#3c2b1a");
    addTags(id, {"kept_tag"});
    remove(id);
    if (taken) writeImage(name, "#ffffff");
    const Json item = itemOf(id);
    const std::string target = inRoot(taken ? "cut-taken (restored).png" : name);
    {
      // Nothing after the move gets to run, as when the server is killed right there.
      Moves moves;
      moves->rename = [&](const std::string& from, const std::string& to) {
        tryRename(from, to);
        if (to == target) throw std::runtime_error("killed");
        return true;
      };
      CHECK_EQ(restore(item).status, 500);
    }
    CHECK(exists(target));
    // Copied from another drive, and killed before the one in the trash was deleted.
    if (taken) copyFile(target, joinPath(trashDirNow(), sqlOne("SELECT trashed_path FROM trash WHERE id = ?", item["id"].get<i64>()).get<std::string>(), name));
    finish();
    CHECK_EQ(sqlOne("SELECT 1 FROM trash WHERE id = ?", item["id"].get<i64>()), nullptr);
    CHECK_EQ(idOf(basename(target)), id);
    CHECK_EQ(tagsOf(id), Json::array({"kept_tag"}));
    CHECK(exists(thumbOf(id)));
  }
  CHECK(trashFolders().empty());
}

TEST("a restore killed while it copied back to another drive leaves no half file there") {
  const i64 id = indexed("half.png", "#4c5b6a");
  remove(id);
  const Json item = itemOf(id);
  std::string partial;
  {
    Moves moves;
    moves->rename = otherDrive;
    moves->copy = [&](const std::string&, const std::string& to) {
      partial = to;
      throw std::runtime_error("killed");
    };
    CHECK_EQ(restore(item).status, 500);
  }
  // Nothing gets to clean up after a kill.
  writeFile(partial, "half");
  CHECK_EQ(partials(root()).size(), 1);
  finish();
  CHECK(partials(root()).empty());
  CHECK_EQ(restore(item).status, 200);
  CHECK_EQ(idOf("half.png"), id);
}

TEST("a file whose original is gone by the time its copy is done keeps the copy") {
  const std::string from = at("vanish-src.bin"), to = at("vanish-dst.bin");
  writeFile(from, "payload");
  Moves moves;
  moves->rename = otherDrive;
  moves->remove = [](const std::string& path) {
    removeAll(path);
    removeFile(path);
  };
  moveFile(from, to);
  CHECK_EQ(readFile(to), "payload");
}

TEST("deleting the same item twice in one request makes one trash entry") {
  empty();
  const i64 id = indexed("twice.png", "#717273");
  CHECK_EQ(removeBatch(Json::array({id, id})), Json({{"ok", true}, {"deleted", 1}, {"failed", Json::array()}}));
  CHECK_EQ(trashNames(), Json::array({"twice.png"}));
}

TEST("a file the server cannot reach right now is not dropped from the library") {
  if (isRoot()) return;
  writeImage("unreachable/far.png", "#818283");
  rescan();
  const Json id = idOf("far.png");
  const Mode none(inRoot("unreachable"), 0);
  CHECK_EQ(pluck(removeBatch(Json::array({id}))["failed"], "id"), Json::array({id}));
  CHECK_EQ(idOf("far.png"), id);
}

TEST("a file on a drive that is away stays in the library, one that is deleted leaves it") {
  empty();
  const i64 other = addLibrary("away");
  attach(other, at("drive"));
  writePng(at("drive/a.png"), "#010203");
  writePng(at("drive/b.png"), "#040506");
  scan(other);
  const Json a = idOf("a.png"), b = idOf("b.png");
  renameFile(at("drive"), at("drive-away"));
  CHECK_EQ(removeBatch(Json::array({a}))["failed"],
           Json::array({{{"id", a}, {"error", "Could not move to trash: " + at("drive") + " looks like a drive that isn't connected"}}}));
  renameFile(at("drive-away"), at("drive"));
  removeFile(at("drive/b.png"));
  CHECK_EQ(removeBatch(Json::array({b})), Json({{"ok", true}, {"deleted", 1}, {"failed", Json::array()}}));
  CHECK_EQ(idOf("b.png"), nullptr);
  CHECK_EQ(trash()["count"], 0);
}

TEST("deleting and restoring work the same when the trash is on another drive") {
  const i64 id = indexed("far-away.png", "#a0b0c0");
  const auto before = statFile(inRoot("far-away.png"));
  Moves moves;
  moves->rename = otherDrive;
  CHECK_EQ(remove(id), 200);
  CHECK(!exists(inRoot("far-away.png")) && !exists(thumbOf(id)));
  CHECK_EQ(restore(itemOf(id)).status, 200);
  CHECK(exists(thumbOf(id)));
  CHECK_EQ(statFile(inRoot("far-away.png"))->mtimeNs, before->mtimeNs);
  // The date is the same, so a scan leaves it alone.
  CHECK(contains(scan(library())["log"].get<std::string>(), "Completed. 0 indexed"));
}

TEST("two restores of one item at once: the second is refused") {
  const i64 id = indexed("both.png", "#0f0f1f");
  remove(id);
  const Json item = itemOf(id);
  std::atomic<bool> moving = false, go = false;
  Moves moves;
  moves->rename = [&](const std::string& from, const std::string& to) {
    moving = true;
    while (!go) sleepMs(1);
    return tryRename(from, to);
  };
  int first = 0;
  std::thread restoring([&] { first = restore(item).status; });
  while (!moving) sleepMs(1);
  const Reply second = restore(item);
  const Json emptied = empty();
  go = true;
  restoring.join();
  CHECK_EQ(second.status, 409);
  CHECK_EQ(second.json(), Json({{"error", "This item is already being restored"}}));
  CHECK_EQ(emptied["removed"], 0);
  CHECK_EQ(first, 200);
  CHECK_EQ(idOf("both.png"), id);
}
