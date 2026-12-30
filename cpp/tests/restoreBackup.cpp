#include "app/storage.hpp"
#include "files.hpp"

using namespace sakuya;
using namespace sakuya::test;

// The database is opened by the first test, over what it has put there.
static const NoApp noApp(__FILE__);

namespace {
std::string file() { return at("tbge.db"); }
std::string backup() { return at("backup.db"); }
}  // namespace

TEST("a backup restored after a crash is not overwritten by the log of the database it replaces") {
  const std::string killedLog = at("killed.db-wal");
  {
    // A backup, changes made after it, and a server that was killed: its last changes are only in the log.
    Db live(file());
    live.exec("PRAGMA journal_mode = WAL;"
              "CREATE TABLE settings (key TEXT PRIMARY KEY, value TEXT NOT NULL);"
              "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 5000)"
              "INSERT INTO settings SELECT 'before-' || i, hex(randomblob(20)) FROM n;");
    live.run("VACUUM INTO ?", backup());
    live.exec("DELETE FROM settings WHERE rowid % 3 = 0; PRAGMA wal_checkpoint(TRUNCATE);"
              "INSERT INTO settings VALUES ('after', '1'); DELETE FROM settings WHERE rowid % 50 = 1;");
    copyFile(file() + "-wal", killedLog);
  }
  // What Settings says to do: copy the backup over the database.
  renameFile(killedLog, file() + "-wal");
  copyFile(backup(), file());
  writeFile(at("sakuya.config.json"), dump({{"server", {{"dataDir", dataDir()}}}}));
  openApp("sakuya_tests");

  CHECK_EQ(sqlOne("PRAGMA integrity_check"), "ok");
  CHECK_EQ(sqlOne("SELECT COUNT(*) FROM settings WHERE key LIKE 'before-%'"), 5000);
  CHECK_EQ(sqlOne("SELECT 1 FROM settings WHERE key = 'after'"), nullptr);
}

TEST("the log of the database in use is kept") {
  sqlRun("INSERT INTO settings (key, value) VALUES ('fresh', '1')");
  const i64 size = statFile(file() + "-wal")->size;
  CHECK(size > 0);
  dropForeignLog(file());
  CHECK_EQ(statFile(file() + "-wal")->size, size);
}

TEST("changes made since the restore are kept, even while the file still looks like a backup") {
  // Older versions opened a restored backup with the old log in place. When that happened to work, the header
  // stayed a backup's until the first checkpoint, with everything done since only in the log.
  const std::string path = at("reopened.db"), log = at("reopened.log");
  const auto open = [&](const std::string& change) {
    auto opened = std::make_unique<Db>(path);
    opened->exec("PRAGMA journal_mode = WAL; " + change);
    return opened;
  };
  copyFile(backup(), path);
  auto first = open("INSERT INTO settings VALUES ('old', '1')");
  copyFile(path + "-wal", log);
  first.reset();
  copyFile(log, path + "-wal");
  copyFile(backup(), path);
  sleepMs(20);
  const auto second = open("INSERT INTO settings VALUES ('since-the-restore', '1')");
  CHECK_EQ(int(readFile(path)[18]), 1);
  dropForeignLog(path);
  CHECK(exists(path + "-wal"));
}

TEST("a linked database is looked at where it really is") {
#ifndef _WIN32
  const std::string real = at("elsewhere.db");
  writeFile(real + "-wal", "old");
  copyFile(backup(), real);
  std::filesystem::create_symlink(P(real), P(at("link.db")));
  dropForeignLog(at("link.db"));
  CHECK(!exists(real + "-wal"));
  CHECK_EQ(readFile(real + "-wal.replaced"), "old");
#endif
}
