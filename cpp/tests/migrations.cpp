#include "helpers.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {
// From before the transcode release: every column up to v8, no transcoded_at, and user_version 0. The
// folder is what a server killed in the middle of a scan leaves behind.
const Setup legacy(__FILE__, [](Json&) {
  Db old(joinPath(dataDir(), "tbge.db"));
  old.exec(R"(
CREATE TABLE libraries (id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL, type TEXT NOT NULL DEFAULT 'mixed',
  thumbnail_media_id INTEGER, custom_image_path TEXT, created_at INTEGER NOT NULL, last_visited_at INTEGER,
  auto_scan_interval INTEGER NOT NULL DEFAULT 0);
CREATE TABLE folders (id INTEGER PRIMARY KEY AUTOINCREMENT, library_id INTEGER NOT NULL, path TEXT NOT NULL,
  status TEXT NOT NULL DEFAULT 'pending', created_at INTEGER NOT NULL);
CREATE TABLE media (id INTEGER PRIMARY KEY AUTOINCREMENT, library_id INTEGER NOT NULL, source TEXT NOT NULL, path TEXT NOT NULL,
  filename TEXT NOT NULL, type TEXT NOT NULL, width INTEGER, height INTEGER, size_bytes INTEGER NOT NULL DEFAULT 0,
  duration_seconds REAL, thumbnail_path TEXT, content_hash TEXT, mtime INTEGER, created_at INTEGER NOT NULL, indexed_at INTEGER,
  tagged_at INTEGER, last_viewed_at INTEGER, view_progress REAL NOT NULL DEFAULT 0, view_count INTEGER NOT NULL DEFAULT 0,
  watched_seconds REAL NOT NULL DEFAULT 0, liked INTEGER NOT NULL DEFAULT 0, liked_at INTEGER, perceptual_hash TEXT);
CREATE INDEX media_type_idx ON media(type);
CREATE TABLE tags (id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL, category TEXT NOT NULL DEFAULT 'general',
  usage_count INTEGER NOT NULL DEFAULT 0);
CREATE TABLE media_tags (media_id INTEGER NOT NULL, tag_id INTEGER NOT NULL, confidence REAL, source TEXT NOT NULL DEFAULT 'user',
  PRIMARY KEY (media_id, tag_id));
INSERT INTO libraries (name, created_at, auto_scan_interval) VALUES ('old', 1, 30);
INSERT INTO folders (library_id, path, status, created_at) VALUES (1, '/media/interrupted', 'scanning', 0), (1, '/media/finished', 'indexed', 0);
INSERT INTO media (library_id, source, path, filename, type, created_at, perceptual_hash)
  VALUES (1, 'folder', '/m/a.png', 'a.png', 'image', 1, '00ff000000000001');
INSERT INTO tags (name) VALUES ('sky'), ('sea'), ('sun');
INSERT INTO media_tags VALUES (1, 2, 0.5, 'ai'), (1, 1, NULL, 'user');
)");
});

Json namesOf(const std::string& type) { return pluck(sqlAll("SELECT name FROM sqlite_master WHERE type = ?", type), "name"); }
bool has(const Json& list, const std::string& value) { return std::find(list.begin(), list.end(), value) != list.end(); }
}  // namespace

TEST("an old database gets the columns it lacks, filled in") {
  const Json columns = pluck(sqlAll("PRAGMA table_info(media)"), "name");
  for (const char* name : {"transcoded_at", "dwell_seconds", "phash_b0", "phash_b7", "sprite_at", "thumb_at", "file_id"}) CHECK(has(columns, name));
  CHECK_EQ(sqlOne("SELECT phash_b1 FROM media"), 255);
  CHECK(sqlOne("PRAGMA user_version") > 50);
}

TEST("a library from before 2.0 is kept as it was, once") {
  const std::string copy = joinPath(dataDir(), "backups", "before-2.0.db");
  Db old(copy, true);
  CHECK_EQ(old.count("SELECT COUNT(*) FROM media_tags"), 2);
  CHECK_EQ(old.count("SELECT COUNT(*) FROM pragma_table_info('media') WHERE name = 'transcoded_at'"), 0);
  removeFile(copy);
  Locked lock;
  openDatabase(joinPath(dataDir(), "tbge.db"));
  CHECK(!exists(copy));
}

TEST("the indexes are today's") {
  const Json indexes = namesOf("index");
  for (int i = 0; i < 8; i++) CHECK(has(indexes, "media_phash_b" + std::to_string(i) + "_idx"));
  CHECK(has(indexes, "media_type_created_idx"));
  CHECK(!has(indexes, "media_type_idx"));
}

TEST("media_tags becomes a WITHOUT ROWID table with its rows, index and search triggers") {
  CHECK(contains(sqlOne("SELECT sql FROM sqlite_master WHERE name = 'media_tags'").get<std::string>(), "WITHOUT ROWID"));
  for (const char* name : {"media_tags_fts_ai", "media_tags_fts_ad"}) CHECK(has(namesOf("trigger"), name));
  CHECK(has(namesOf("index"), "media_tags_tag_idx"));
  CHECK_EQ(sqlAll("SELECT * FROM media_tags"),
           Json::array({{{"media_id", 1}, {"tag_id", 1}, {"confidence", nullptr}, {"source", "user"}},
                        {{"media_id", 1}, {"tag_id", 2}, {"confidence", 0.5}, {"source", "ai"}}}));
  auto found = [](const char* term) { return sqlAll("SELECT rowid FROM media_fts WHERE media_fts MATCH ?", term).size(); };
  CHECK_EQ(Json({found("sky"), found("sun")}), Json({1, 0}));
  sqlRun("INSERT INTO media_tags (media_id, tag_id) VALUES (1, 3)");
  CHECK_EQ(found("sun"), 1);
}

TEST("a folder left scanning by a crash reads as failed after a restart") {
  Locked lock;
  resetInterrupted();
  CHECK_EQ(pluck(db().rows("SELECT status FROM folders ORDER BY id"), "status"), Json({"error", "indexed"}));
}

TEST("a new database and an upgraded one have the same columns") {
  Json fresh = Json::object(), upgraded = Json::object();
  auto columns = [](Db& d, Json& out) {
    for (const auto& table : d.strings("SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite_%' AND name NOT LIKE 'media_fts%'"))
      out[table] = sorted(pluck(d.rows("SELECT name FROM pragma_table_info(?)", table), "name"));
  };
  Locked lock;
  columns(db(), upgraded);
  openDatabase(joinPath(dataDir(), "fresh.db"));
  columns(db(), fresh);
  for (const auto& [table, list] : fresh.items()) CHECK_EQ(Json({table, upgraded.value(table, Json())}), Json({table, list}));
  CHECK_EQ(fresh.size(), upgraded.size());
}
