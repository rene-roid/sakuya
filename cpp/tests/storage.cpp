#include "app/storage.hpp"

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "helpers.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {
std::string at(const std::string& name) { return joinPath(dataDir(), name); }

/** A data folder with an upload, a library cover in it, and a file from a folder elsewhere. */
std::string makeData() {
  static int count = 0;
  const std::string dir = at("data-" + std::to_string(count++));
  for (const char* sub : {"thumbnails", "uploads"}) makeDirs(joinPath(dir, sub));
  writeFile(joinPath(dir, "thumbnails", "a.webp"), "thumb");
  writeFile(joinPath(dir, "uploads", "x.png"), "upload");
  sqlRun("VACUUM INTO ?", joinPath(dir, "tbge.db"));
  Db d(joinPath(dir, "tbge.db"));
  d.run("INSERT INTO libraries (id, name, created_at, custom_image_path) VALUES (1, 'l', 0, ?)", joinPath(dir, "covers", "1.webp"));
  const char* media = "INSERT INTO media (library_id, source, path, filename, type, created_at) VALUES (1, ?, ?, 'f', 'image', 0)";
  d.run(media, "upload", joinPath(dir, "uploads", "x.png"));
  d.run(media, "folder", "/elsewhere/uploads/y.png");
  return dir;
}
Json pathsIn(const std::string& dir) {
  Db d(joinPath(dir, "tbge.db"));
  Json out = d.strings("SELECT path FROM media ORDER BY id");
  out.push_back(d.getText("SELECT custom_image_path FROM libraries").value_or(""));
  return out;
}
Json expected(const std::string& dir) { return {joinPath(dir, "uploads", "x.png"), "/elsewhere/uploads/y.png", joinPath(dir, "covers", "1.webp")}; }
}  // namespace

TEST("a move takes every file along and points the stored paths at the new place") {
  const std::string from = makeData(), to = joinPath(at("moved"), ".sakuya");
  migrateDataDir(from, to);
  CHECK_EQ(readFile(joinPath(to, "thumbnails", "a.webp")), "thumb");
  CHECK_EQ(pathsIn(to), expected(to));
  CHECK(!exists(from) && !exists(to + ".partial"));
}

TEST("a target that exists without a database keeps what is its own") {
  const std::string from = makeData(), to = at("existing");
  makeDirs(joinPath(to, "thumbnails"));
  writeFile(joinPath(to, "thumbnails", "a.webp"), "older");
  writeFile(joinPath(to, "mine.txt"), "mine");
  writeFile(joinPath(to, "tbge.db-wal"), "old");
  migrateDataDir(from, to);
  CHECK_EQ(readFile(joinPath(to, "thumbnails", "a.webp")), "thumb");
  CHECK_EQ(readFile(joinPath(to, "mine.txt")), "mine");
  CHECK_EQ(pathsIn(to), expected(to));
  // The log of a database that is no longer there is not taken for this one's.
  CHECK_EQ(readFile(joinPath(to, "tbge.db-wal.replaced")), "old");
  int around = 0;
  for (const auto& entry : listDir(dataDir())) around += startsWith(entry.name, "existing");
  CHECK_EQ(around, 1);
}

TEST("somebody else's folders with the names a move uses are left alone") {
  const std::string from = makeData(), to = at("taken-names");
  for (const auto& theirs : {to + ".partial", from + ".moved"}) {
    makeDirs(theirs);
    writeFile(joinPath(theirs, "keep.txt"), "x");
    clearMoveLeftovers({from, to});
    CHECK_THROWS(migrateDataDir(from, to), "already exists");
    CHECK(exists(joinPath(theirs, "keep.txt")));
    removeAll(theirs);
  }
  CHECK(exists(joinPath(from, "tbge.db")) && !exists(to));
}

TEST("a target with a database, or the same folder, is refused") {
  const std::string from = makeData(), to = makeData();
  CHECK_THROWS(migrateDataDir(from, to), "already holds");
  CHECK_THROWS(migrateDataDir(from, joinPath(from, ".")), "same folder");
  CHECK_EQ(pathsIn(from), expected(from));
  CHECK_EQ(pathsIn(to), expected(to));
}

#ifndef _WIN32
TEST("a source that can't be deleted still leaves its place, so the next start uses the copy") {
  if (getuid() == 0) return;
  const std::string from = makeData(), to = at("cut-cleanup");
  chmod(joinPath(from, "thumbnails").c_str(), 0555);
  migrateDataDir(from, to);
  CHECK(!exists(from) && exists(from + ".moved"));
  CHECK_EQ(pathsIn(to), expected(to));
  chmod(joinPath(from + ".moved", "thumbnails").c_str(), 0755);
  clearMoveLeftovers({from});
  CHECK(!exists(from + ".moved"));
}
#endif

TEST("files of a folder inside the data folder keep their searchable path") {
  const std::string from = makeData(), to = at("searchable"), pics = joinPath(from, "downloader", "pics");
  auto indexed = [](Db& d) { return d.getText("SELECT path FROM media_fts WHERE rowid = 77").value_or(""); };
  std::string before;
  {
    Db d(joinPath(from, "tbge.db"));
    d.run("INSERT INTO folders (library_id, path, created_at) VALUES (1, ?, 0)", pics);
    d.run("INSERT INTO media (id, library_id, source, path, filename, type, created_at) VALUES (77, 1, 'folder', ?, 'z.png', 'image', 0)",
          joinPath(pics, "z.png"));
    before = indexed(d);
  }
  CHECK(startsWith(before, joinPath("pics", "z.png")));
  migrateDataDir(from, to);
  Db d(joinPath(to, "tbge.db"));
  CHECK_EQ(indexed(d), before);
}

TEST("a data folder moved by hand is repaired when it is opened, a path already taken stays") {
  for (const bool taken : {false, true}) {
    const std::string from = makeData(), to = at(taken ? "by-hand-taken" : "by-hand");
    renameFile(from, to);
    {
      Db d(joinPath(to, "tbge.db"));
      if (taken)
        d.run("INSERT INTO media (library_id, source, path, filename, type, created_at) VALUES (1, 'folder', ?, 'f', 'image', 0)", joinPath(to, "uploads", "x.png"));
      relocateMovedUploads(d, to);
    }
    if (!taken) CHECK_EQ(pathsIn(to), expected(to));
    else CHECK_EQ(pathsIn(to)[0], joinPath(from, "uploads", "x.png"));
  }
}

TEST("the log of the database a backup replaced is set aside, a log in use is not") {
  const std::string dir = makeData(), file = joinPath(dir, "tbge.db");
  // Straight out of VACUUM INTO, a backup is not in WAL mode.
  writeFile(file + "-wal", "changes of the old one");
  sleepMs(20);
  const std::string backup = joinPath(dir, "backup.db");
  sqlRun("VACUUM INTO ?", backup);
  writeFile(file, readFile(backup));
  dropForeignLog(file);
  CHECK(!exists(file + "-wal"));
  CHECK_EQ(readFile(file + "-wal.replaced"), "changes of the old one");

  Db d(file);
  d.exec("PRAGMA journal_mode = WAL; CREATE TABLE t (x); PRAGMA wal_checkpoint; INSERT INTO t VALUES (1);");
  dropForeignLog(file);
  CHECK(exists(file + "-wal"));
}
