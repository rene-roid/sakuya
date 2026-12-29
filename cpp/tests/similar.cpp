#include <algorithm>

#include "app/config.hpp"
#include "lib/phash.hpp"
#include "routes/routes.hpp"
#include "test.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {
/** Hashes whose distance from `base` is easy to read off: 0, 0, 1, 4 and 64 bits. */
const std::vector<std::pair<std::string, std::string>> HASHES = {{"base", "0000000000000000"},
                                                                 {"identical", "0000000000000000"},
                                                                 {"near", "0000000000000001"},
                                                                 {"mid", "000000000000000f"},
                                                                 {"far", "ffffffffffffffff"}};
i64 idOf(const std::string& name) { return sqlOne("SELECT id FROM media WHERE filename = ?", name + ".png").get<i64>(); }

/**
 * A database as a build from before the band columns left it: hashes without bands. Written before the app
 * opens it, so opening fills the bands in, the way every existing install is upgraded.
 */
const Setup seed(__FILE__, [](Json&) {
  Db old(dataDir() + "/tbge.db");
  old.exec(R"SQL(
CREATE TABLE libraries (
  id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL, type TEXT NOT NULL DEFAULT 'mixed',
  thumbnail_media_id INTEGER, custom_image_path TEXT, created_at INTEGER NOT NULL,
  last_visited_at INTEGER, auto_scan_interval INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE media (
  id INTEGER PRIMARY KEY AUTOINCREMENT, library_id INTEGER NOT NULL, source TEXT NOT NULL,
  path TEXT NOT NULL, filename TEXT NOT NULL, type TEXT NOT NULL, width INTEGER, height INTEGER,
  size_bytes INTEGER NOT NULL DEFAULT 0, duration_seconds REAL, thumbnail_path TEXT,
  content_hash TEXT, mtime INTEGER, created_at INTEGER NOT NULL, indexed_at INTEGER,
  tagged_at INTEGER, last_viewed_at INTEGER, view_progress REAL NOT NULL DEFAULT 0,
  view_count INTEGER NOT NULL DEFAULT 0, watched_seconds REAL NOT NULL DEFAULT 0,
  liked INTEGER NOT NULL DEFAULT 0, liked_at INTEGER, perceptual_hash TEXT
);
INSERT INTO libraries (name, created_at) VALUES ('sim', 0);)SQL");
  for (const auto& [name, hash] : HASHES)
    old.run("INSERT INTO media (library_id, source, path, filename, type, size_bytes, created_at, perceptual_hash) VALUES (1, 'folder', ?, ?, 'image', 10, 0, ?)",
            "/nowhere/" + name + ".png", name + ".png", hash);
});
}  // namespace

TEST("opening an older database fills in the bands of rows that only had a hash") {
  CHECK_EQ(sqlAll("SELECT phash_b0 AS b0, phash_b7 AS b7 FROM media WHERE id = ?", idOf("mid")), Json::array({{{"b0", 0}, {"b7", 15}}}));
  CHECK_EQ(sqlOne("SELECT COUNT(*) FROM media WHERE perceptual_hash IS NOT NULL AND phash_b0 IS NULL"), 0);
}

TEST("similar returns near hashes by distance, without distant ones or the item itself") {
  static Api api({registerMediaRoutes});
  Json names = Json::array();
  const Json found = api.get("/api/media/" + std::to_string(idOf("base")) + "/similar").json();
  for (const auto& m : found["similar"]) names.push_back(m["filename"]);
  CHECK_EQ(names, Json({"identical.png", "near.png", "mid.png"}));
}

TEST("phashBands splits a hash into eight bytes and gives nulls for anything else") {
  const auto bands = [](std::string_view hex) {
    Json out = Json::array();
    for (const auto& band : phashBands(hex)) out.push_back(std::holds_alternative<i64>(band) ? Json(std::get<i64>(band)) : Json(nullptr));
    return out;
  };
  CHECK_EQ(bands("0f1e2d3c4b5a6978"), Json({0x0f, 0x1e, 0x2d, 0x3c, 0x4b, 0x5a, 0x69, 0x78}));
  CHECK_EQ(bands("ffffffffffffffff"), Json(std::vector<int>(8, 255)));
  for (const auto* bad : {"", "abc", "zzzzzzzzzzzzzzzz"}) CHECK_EQ(bands(bad), Json(std::vector<Json>(8, nullptr)));
}
