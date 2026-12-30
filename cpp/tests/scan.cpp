#include "app/jobs.hpp"
#include "files.hpp"

using namespace sakuya;
using namespace sakuya::test;

FFMPEG_SUITE

namespace {
struct Library {
  i64 id;
  std::string dir;
  void image(const std::string& name, const std::string& colour) const { writePng(joinPath(dir, name), colour); }
  Json names() const { return pluck(rowsIn(id), "filename"); }
};
/** A library of its own on a fresh folder. */
Library emptyLibrary(const std::string& name) {
  const Library out{addLibrary(name), at(name)};
  attach(out.id, out.dir);
  return out;
}

std::string root() { return at("library-root"); }
struct Main {
  i64 library, folder;
};
const Main& mainLibrary() {
  static const Main m = [] {
    writePng(joinPath(root(), "a.png"), "#ff0000");
    writePng(joinPath(root(), "b.png"), "#00ff00");
    // TypeScript, not an MPEG transport stream: must be skipped, not probed and logged as an error.
    std::string script;
    for (int i = 0; i < 20; i++) script += "export const x = 1;\n";
    writeFile(joinPath(root(), "main.ts"), script);
    const i64 library = addLibrary("scan");
    return Main{library, attach(library, root())};
  }();
  return m;
}
Json scanMain() { return scan(mainLibrary().library); }
Json mainCount() { return rowsIn(mainLibrary().library).size(); }
Json folderStatus(i64 id) { return sqlOne("SELECT status FROM folders WHERE id = ?", id); }
bool says(const Json& job, const std::string& text) {
  if (contains(job["log"].get<std::string>(), text)) return true;
  fail(__FILE__, __LINE__, "\"" + job["log"].get<std::string>() + "\" does not say \"" + text + "\"");
}
void rename(const std::string& from, const std::string& to) { renameFile(from, to); }
/** An hour ago: a mount point is older than anything indexed on the drive. */
void backdate(const std::string& path) { setMtime(path, nowMs() - 3'600'000); }
}  // namespace

TEST("a scan indexes the folder") {
  const Json job = scanMain();
  CHECK_EQ(job["status"], "done");
  CHECK_EQ(job["log"], "Completed. 2 indexed, 0 unchanged, 0 removed.");
  const Json row = rowsIn(mainLibrary().library)[0];
  CHECK_EQ(Json({row["filename"], row["type"], row["width"], row["source"]}), Json({"a.png", "image", 8, "folder"}));
  CHECK_EQ(row["size_bytes"], statFile(joinPath(root(), "a.png"))->size);
  CHECK(exists(row["thumbnail_path"].get<std::string>()));
  CHECK(row["perceptual_hash"].is_string());
}

TEST("a scan of an unreachable folder keeps its media instead of pruning everything") {
  // What an unmounted drive or a missing Docker volume looks like from here.
  const std::string parked = root() + "-unmounted";
  rename(root(), parked);
  const Json job = scanMain();
  CHECK_EQ(job["status"], "error");
  CHECK(says(job, "Kept 2 items"));
  CHECK_EQ(mainCount(), 2);
  CHECK_EQ(folderStatus(mainLibrary().folder), "error");
  // An empty mount point left behind is the same situation.
  makeDirs(root());
  CHECK_EQ(scanMain()["status"], "error");
  CHECK_EQ(mainCount(), 2);
  removeAll(root());
  rename(parked, root());
}

TEST("files deleted from a folder that is still there are pruned") {
  removeFile(joinPath(root(), "a.png"));
  const Json job = scanMain();
  CHECK_EQ(job["status"], "done");
  CHECK(says(job, "1 removed"));
  CHECK_EQ(mainCount(), 1);
}

TEST("replacing every file in a folder still prunes the old ones") {
  removeFile(joinPath(root(), "b.png"));
  writePng(joinPath(root(), "c.png"), "#0000ff");
  CHECK_EQ(scanMain()["status"], "done");
  CHECK_EQ(pluck(rowsIn(mainLibrary().library), "filename"), Json::array({"c.png"}));
}

TEST("files in a folder the server cannot read are kept") {
  if (isRoot()) return;
  const std::string locked = joinPath(root(), "locked");
  writePng(joinPath(locked, "d.png"), "#ffff00");
  CHECK_EQ(scanMain()["status"], "done");
  CHECK_EQ(mainCount(), 2);
  {
    const Mode none(locked, 0);
    scanMain();
    CHECK_EQ(mainCount(), 2);
  }
  removeAll(locked);
  scanMain();
  CHECK_EQ(mainCount(), 1);
}

TEST("an unmounted folder nested inside another folder of the library keeps its media") {
  const std::string inner = joinPath(root(), "inner"), parked = at("inner-unmounted");
  writePng(joinPath(inner, "e.png"), "#00ffff");
  writePng(joinPath(inner, "f.png"), "#ff00ff");
  const i64 folder = attach(mainLibrary().library, inner);
  const Json first = scanMain();
  CHECK_EQ(first["status"], "done");
  CHECK(says(first, "2 indexed, 1 unchanged"));

  rename(inner, parked);
  makeDirs(inner);
  const Json job = scanMain();
  CHECK_EQ(job["status"], "error");
  CHECK(says(job, "Kept 2 items"));
  CHECK_EQ(mainCount(), 3);
  CHECK_EQ(folderStatus(folder), "error");
  CHECK_EQ(folderStatus(mainLibrary().folder), "indexed");
  removeAll(inner);
  rename(parked, inner);
}

TEST("a folder symlinked inside another folder of the library gets its files indexed") {
#ifndef _WIN32
  const std::string outer = at("linked-outer"), share = at("linked-share"), nas = joinPath(outer, "nas");
  makeDirs(outer);
  writePng(joinPath(share, "g.png"), "#404040");
  std::filesystem::create_directory_symlink(P(share), P(nas));
  const i64 library = addLibrary("linked");
  for (const auto& dir : {outer, nas}) sqlRun("INSERT INTO folders (library_id, path, created_at) VALUES (?, ?, 1)", library, dir);
  CHECK_EQ(scan(library)["status"], "done");
  CHECK_EQ(pluck(rowsIn(library), "path"), Json::array({joinPath(nas, "g.png")}));
#endif
}

TEST("scans of one library never run at the same time") {
  for (int i = 0; i < 20; i++) writePng(joinPath(root(), "burst-" + std::to_string(i) + ".png"), "#" + toHex(std::string(1, char(i * 12))) + "8080");
  const i64 library = mainLibrary().library;
  int running = 0, most = 0, listener;
  i64 first;
  {
    Locked lock;
    listener = jobEvents().on([&](const Json& job) {
      if (job["type"] != "scan" || job["progress"] != 0) return;
      running = int(db().count("SELECT COUNT(*) FROM jobs WHERE type = 'scan' AND status = 'running'"));
      most = std::max(most, running);
    });
    first = enqueueScanJob(library)["id"].get<i64>();
  }
  waitUntil([&] { return db().getText("SELECT status FROM jobs WHERE id = ?", first) != "queued"; });
  i64 second, third;
  {
    Locked lock;
    second = enqueueScanJob(library)["id"].get<i64>();
    third = enqueueScanJob(library)["id"].get<i64>();
  }
  CHECK(second != first);
  CHECK_EQ(third, second);  // still waiting, so it will see the same files
  CHECK(!contains(waitForJob(first)["log"].get<std::string>(), "error"));
  CHECK(!contains(waitForJob(second)["log"].get<std::string>(), "error"));
  Locked lock;
  jobEvents().off(listener);
  CHECK_EQ(most, 1);
}

namespace {
/**
 * Scan a fresh library, running `remove` (what deleting a library or detaching a folder does) once the first
 * files are indexed, while the scan is midway. How many rows are left after.
 */
std::size_t scanWhileRemoving(const std::string& name, const std::function<void(i64 library)>& remove) {
  const Library library = emptyLibrary(name);
  constexpr i64 FILES = 24;
  for (int i = 0; i < FILES; i++) writePng(joinPath(library.dir, std::to_string(i) + ".png"), "#" + toHex(std::string(1, char(i * 10))) + "0000", 64, 64);
  i64 job = 0, removedAt = FILES;
  bool removed = false;
  int listener;
  {
    Locked lock;
    listener = jobEvents().on([&](const Json& row) {
      if (row["id"] != job || row["progress"] < 1 || removedAt < FILES) return;
      removedAt = row["progress"].get<i64>();
      background("remove", [&] {
        remove(library.id);
        removed = true;
      });
    });
    job = enqueueScanJob(library.id)["id"].get<i64>();
  }
  waitForJob(job);
  waitUntil([&] { return removed; });
  Locked lock;
  jobEvents().off(listener);
  CHECK(removedAt < FILES);
  return rowsIn(library.id).size();
}
void removeAllIn(i64 library) { removeMediaRows(db().ids("SELECT id FROM media WHERE library_id = ?", library)); }
}  // namespace

TEST("a folder detached mid-scan gets no rows back from that scan") {
  CHECK_EQ(scanWhileRemoving("detached-mid-scan", [](i64 library) {
    db().run("DELETE FROM folders WHERE library_id = ?", library);
    removeAllIn(library);
  }), 0);
}

TEST("a library deleted mid-scan gets no rows back from that scan") {
  CHECK_EQ(scanWhileRemoving("deleted-mid-scan", [](i64 library) {
    db().run("DELETE FROM folders WHERE library_id = ?", library);
    removeAllIn(library);
    db().run("DELETE FROM libraries WHERE id = ?", library);
  }), 0);
}

TEST("files indexed side by side keep the order the folder lists them in") {
  const Library lib = emptyLibrary("ordered");
  // Every fourth image is large, so it finishes after the ones that start behind it.
  for (int i = 0; i < 16; i++) writePng(joinPath(lib.dir, std::to_string(i) + ".png"), "#123456", i % 4 ? 8 : 2500, i % 4 ? 8 : 2500);
  CHECK(says(scan(lib.id), "16 indexed, 0 unchanged, 0 removed"));
  Json listed = Json::array();
  for (const auto& entry : listDir(lib.dir)) listed.push_back(entry.name);
  CHECK_EQ(pluck(sqlAll("SELECT filename FROM media WHERE library_id = ? ORDER BY created_at", lib.id), "filename"), listed);
  CHECK(says(scan(lib.id), "0 indexed, 16 unchanged, 0 removed"));
}

TEST("a file renamed or moved on disk keeps its row, and so its likes, tags and boards") {
  const Library lib = emptyLibrary("moved-files");
  lib.image("before.png", "#abcdef");
  lib.image("other.png", "#123456");
  scan(lib.id);
  const Json before = rowsIn(lib.id)[0];
  sqlRun("UPDATE media SET liked_at = 5 WHERE id = ?", before["id"].get<i64>());

  makeDirs(joinPath(lib.dir, "sub"));
  rename(joinPath(lib.dir, "before.png"), joinPath(lib.dir, "sub", "after.png"));
  // A copy next to its original is a new file, not a move.
  copyFile(joinPath(lib.dir, "other.png"), joinPath(lib.dir, "other copy.png"));
  CHECK(says(scan(lib.id), "0 removed"));

  const Json rows = rowsIn(lib.id);
  CHECK_EQ(pluck(rows, "filename"), Json({"after.png", "other copy.png", "other.png"}));
  CHECK_EQ(Json({rows[0]["id"], rows[0]["liked_at"], rows[0]["path"]}), Json({before["id"], 5, joinPath(lib.dir, "sub", "after.png")}));
}

TEST("a drive unmounted inside the folder keeps its media, and files deleted from a real folder go") {
  const Library lib = emptyLibrary("nested-mount");
  const std::string mount = joinPath(lib.dir, "drive");
  lib.image("top.png", "#111111");
  lib.image("drive/a.png", "#222222");
  lib.image("drive/b.png", "#333333");
  lib.image("real/c.png", "#444444");
  scan(lib.id);
  CHECK_EQ(rowsIn(lib.id).size(), 4);

  removeFile(joinPath(lib.dir, "real", "c.png"));
  for (const char* file : {"a.png", "b.png"}) removeFile(joinPath(mount, file));
  backdate(mount);
  const Json job = scan(lib.id);
  CHECK_EQ(job["status"], "error");
  CHECK(says(job, "Kept 2 items"));
  CHECK(says(job, mount));
  CHECK_EQ(lib.names(), Json({"a.png", "b.png", "top.png"}));
}

TEST("a BMP, which libvips cannot read, is indexed with its size, a thumbnail and a hash") {
  const Library lib = emptyLibrary("bmp");
  ffmpeg({"-f", "lavfi", "-i", "testsrc=size=48x32", "-frames:v", "1", joinPath(lib.dir, "a.bmp")});
  CHECK_EQ(scan(lib.id)["status"], "done");
  const Json row = rowsIn(lib.id)[0];
  CHECK_EQ(Json({row["width"], row["height"], row["type"], row["duration_seconds"]}), Json({48, 32, "image", nullptr}));
  CHECK(exists(row["thumbnail_path"].get<std::string>()));
  CHECK(row["perceptual_hash"].is_string());
}

TEST("a .ts recording is indexed with its length and a thumbnail") {
  const Library lib = emptyLibrary("recordings");
  ffmpeg({"-f", "lavfi", "-i", "testsrc=size=64x48:rate=10:duration=1", "-c:v", "mpeg2video", joinPath(lib.dir, "recording.ts")});
  scan(lib.id);
  const Json row = rowsIn(lib.id)[0];
  CHECK_EQ(Json({row["type"], row["width"], std::round(row["duration_seconds"].get<double>())}), Json({"video", 64, 1.0}));
  CHECK(exists(row["thumbnail_path"].get<std::string>()));
}

TEST("a picture replaced on disk is read again, not taken from a cache") {
  const Library lib = emptyLibrary("replaced");
  lib.image("a.png", "#808080");
  scan(lib.id);
  const i64 id = rowsIn(lib.id)[0]["id"].get<i64>();
  sqlRun("INSERT INTO character_scans (media_id, scanned_at, detections) VALUES (?, 1, 0)", id);
  sqlRun("UPDATE media SET tagged_at = 1 WHERE id = ?", id);
  writePng(joinPath(lib.dir, "a.png"), "#808080", 30, 20);
  CHECK(says(scan(lib.id), "1 indexed"));
  const Json row = rowsIn(lib.id)[0];
  CHECK_EQ(Json({row["id"], row["width"], row["height"]}), Json({id, 30, 20}));
  // What the old picture was scanned and tagged for no longer counts.
  CHECK_EQ(sqlOne("SELECT 1 FROM character_scans WHERE media_id = ?", id), nullptr);
  CHECK_EQ(row["tagged_at"], nullptr);
}

namespace {
/** Make the files of a library look last seen on a drive that is away, as other devices are out of reach here. */
void seenOnDrive(i64 library, const std::string& under = "") {
  sqlRun("UPDATE media SET file_id = '1:' || substr(file_id, instr(file_id, ':') + 1) + 1 WHERE library_id = ? AND path LIKE ?", library,
         "%" + under + "%");
}
}  // namespace

TEST("a file saved into the folder of an unmounted drive does not cost the library what was on it") {
  const Library lib = emptyLibrary("download-into-the-gap");
  for (int i = 0; i < 4; i++) lib.image("old" + std::to_string(i) + ".png", "#0000" + std::to_string(i) + "0");
  scan(lib.id);
  const std::string old0 = joinPath(lib.dir, "old0.png"), drive = lib.dir + "-drive";
  const auto stat = statFile(old0);
  const std::string fileId = std::to_string(stat->device) + ":" + std::to_string(stat->inode);
  CHECK_EQ(sqlOne("SELECT file_id FROM media WHERE path = ?", old0), fileId);

  rename(lib.dir, drive);
  makeDirs(lib.dir);
  seenOnDrive(lib.id);
  // More of them than there were on the drive: these are not its files.
  for (int i = 0; i < 6; i++) lib.image("download" + std::to_string(i) + ".png", "#ffff" + std::to_string(i) + "0");
  for (int scans = 0; scans < 2; scans++) {
    const Json job = scan(lib.id);
    CHECK_EQ(Json({job["status"], rowsIn(lib.id).size()}), Json({"error", 10}));
    CHECK(says(job, "Kept 4 items"));
  }

  // A library moved to another drive has its files with it, so there the missing one was deleted.
  removeAll(lib.dir);
  rename(drive, lib.dir);
  removeFile(joinPath(lib.dir, "old3.png"));
  CHECK(says(scan(lib.id), "7 removed"));
  CHECK_EQ(lib.names(), Json({"old0.png", "old1.png", "old2.png"}));
  CHECK_EQ(sqlOne("SELECT file_id FROM media WHERE path = ?", old0), fileId);
}

TEST("a drive mounted inside the folder keeps its media when its own folder has files, or is gone") {
  const Library lib = emptyLibrary("nested-drive");
  const std::string usb = joinPath(lib.dir, "usb");
  lib.image("local/a.png", "#a1b2c3");
  lib.image("local/b.png", "#b1c2d3");
  lib.image("usb/c.png", "#c1d2e3");
  lib.image("usb/d.png", "#d1e2f3");
  scan(lib.id);
  seenOnDrive(lib.id, SEP + std::string("usb") + SEP);
  for (const char* file : {"usb/c.png", "usb/d.png", "local/b.png"}) removeFile(joinPath(lib.dir, file));
  lib.image("usb/stray.png", "#ffffff");
  const Json job = scan(lib.id);
  CHECK(says(job, "1 removed"));
  CHECK(says(job, "Kept 2 items: their files under " + usb));
  removeAll(usb);
  scan(lib.id);
  CHECK_EQ(lib.names(), Json({"a.png", "c.png", "d.png"}));
}

TEST("files deleted from a drive that came back under another number are pruned") {
  const Library lib = emptyLibrary("renumbered");
  for (int i = 0; i < 5; i++) lib.image(std::to_string(i) + ".png", "#00" + std::to_string(i) + "000");
  scan(lib.id);
  // The number changes with the port it is plugged into, or on every start; the inodes stay.
  sqlRun("UPDATE media SET file_id = '1' || substr(file_id, instr(file_id, ':')) WHERE library_id = ?", lib.id);
  for (int i = 1; i < 5; i++) removeFile(joinPath(lib.dir, std::to_string(i) + ".png"));
  const Json job = scan(lib.id);
  CHECK_EQ(Json({job["status"], rowsIn(lib.id).size()}), Json({"done", 1}));
}

TEST("the first scan after an update still prunes what was deleted, unless nothing it knew is left") {
  const Library lib = emptyLibrary("before-file-ids");
  for (int i = 0; i < 3; i++) lib.image(std::to_string(i) + ".png", "#0" + std::to_string(i) + "0000");
  scan(lib.id);
  const auto forget = [&] { sqlRun("UPDATE media SET file_id = NULL WHERE library_id = ?", lib.id); };
  forget();
  removeFile(joinPath(lib.dir, "2.png"));
  CHECK(says(scan(lib.id), "1 removed"));
  forget();
  for (const char* file : {"0.png", "1.png"}) removeFile(joinPath(lib.dir, file));
  lib.image("stray.png", "#ffffff");
  for (int scans = 0; scans < 2; scans++) CHECK(says(scan(lib.id), "Kept 2 items"));
}

TEST("a drive that goes while the scan is listing it keeps its media") {
  const Library lib = emptyLibrary("gone-mid-scan");
  for (const std::string sub : {"a", "b", "c"}) lib.image(sub + "/" + sub + ".png", "#0" + sub + "0" + sub + "0" + sub);
  scan(lib.id);
  // Whichever folder comes first holds the scan up for as long as ffmpeg takes to turn this into a gif.
  for (const std::string sub : {"a", "b", "c"}) writeFile(joinPath(lib.dir, sub, "1_p0.zip"), ugoiraZip());
  i64 job;
  {
    Locked lock;
    job = enqueueScanJob(lib.id)["id"].get<i64>();
  }
  waitUntil([&] {
    for (const char* sub : {"a", "b", "c"})
      if (exists(joinPath(lib.dir, sub, "1_p0.gif.part"))) return true;
    return false;
  });
  rename(lib.dir, lib.dir + "-away");
  CHECK_EQ(waitForJob(job)["status"], "error");
  CHECK_EQ(rowsIn(lib.id).size(), 3);
}

TEST("a library copied to another drive keeps its likes when the old, empty folder stays behind") {
  const Library lib = emptyLibrary("moved-to-a-new-drive");
  lib.image("a.png", "#123456");
  scan(lib.id);
  const Json row = rowsIn(lib.id)[0];
  const std::string newDrive = lib.dir + "-new";
  attach(lib.id, newDrive);
  rename(joinPath(lib.dir, "a.png"), joinPath(newDrive, "a.png"));
  backdate(lib.dir);
  scan(lib.id);
  const Json rows = rowsIn(lib.id);
  CHECK_EQ(pluck(rows, "path"), Json::array({joinPath(newDrive, "a.png")}));
  CHECK_EQ(pluck(rows, "id"), Json::array({row["id"]}));
}

TEST("a playlist posing as a video does not make the server fetch what it points at") {
  static std::atomic<int> hits = 0;
  Api elsewhere({[](Router& router) {
    router.get("/api/v.mp4", [](Request&, Response& res) {
      hits++;
      res.send("video/mp4", "x");
    }, {.open = true});
  }});
  elsewhere.get("/api/v.mp4");
  CHECK_EQ(hits.load(), 1);
  const Library lib = emptyLibrary("playlist");
  writeFile(joinPath(lib.dir, "clip.mp4"),
            "<?xml version=\"1.0\"?><MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT10S\"\n"
            "profiles=\"urn:mpeg:dash:profile:isoff-on-demand:2011\"><Period><AdaptationSet mimeType=\"video/mp4\">\n"
            "<Representation id=\"1\" bandwidth=\"1000\"><BaseURL>" + elsewhere.url("/api/v.mp4") + "</BaseURL>\n"
            "<SegmentBase indexRange=\"0-100\"><Initialization range=\"0-50\"/></SegmentBase></Representation>\n"
            "</AdaptationSet></Period></MPD>");
  scan(lib.id);
  CHECK_EQ(hits.load(), 1);
}

TEST("a name that is not valid UTF-8 is indexed, and found unchanged the next time") {
#ifdef __linux__
  const Library lib = emptyLibrary("odd-names");
  writePng(joinPath(lib.dir, "caf\xE9.png"), "#998877");
  CHECK(says(scan(lib.id), "1 indexed"));
  CHECK(says(scan(lib.id), "0 indexed, 1 unchanged, 0 removed"));
#endif
}

TEST("switching how GIFs are treated brings the ones already there in line") {
  const Library lib = emptyLibrary("gifs");
  ffmpeg({"-f", "lavfi", "-i", "testsrc=size=48x32:rate=5:duration=1", joinPath(lib.dir, "a.GIF")});
  scan(lib.id);
  const auto reclassify = [&](bool toVideo) {
    i64 id;
    {
      Locked lock;
      id = enqueueGifReclassifyJob(toVideo)["id"].get<i64>();
    }
    CHECK_EQ(waitForJob(id)["log"], "Completed. 1 reclassified.");
    const Json row = rowsIn(lib.id)[0];
    return Json({row["type"], row["perceptual_hash"].is_null()});
  };
  CHECK_EQ(reclassify(true), Json({"video", true}));
  CHECK_EQ(reclassify(false), Json({"image", false}));
}
