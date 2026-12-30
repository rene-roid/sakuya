#include "app/database.hpp"

#include <regex>

#include "app/storage.hpp"
#include "core/paths.hpp"
#include "lib/phash.hpp"

namespace sakuya {
namespace {

Db* connection = nullptr;

/**
 * Every search is a prefix search. Without the `prefix` tables a short one merges the match lists of all
 * the words it could start: "motif" took 13 ms on 40k items, and 1 ms with them.
 */
#define MEDIA_FTS "fts5(path, tags, prefix = '1 2 3 4 5')"

struct Migration {
  int version;
  std::string sql;
};

/** Each runs once, by PRAGMA user_version. ADD COLUMN ones go by the real table instead: see below. */
std::vector<Migration> migrations() {
  std::vector<Migration> all = {
      {1, "ALTER TABLE libraries ADD COLUMN auto_scan_interval INTEGER NOT NULL DEFAULT 0"},
      {2, "ALTER TABLE libraries ADD COLUMN custom_image_path TEXT"},
      {3, "ALTER TABLE media ADD COLUMN liked INTEGER NOT NULL DEFAULT 0"},
      {4, "ALTER TABLE media ADD COLUMN liked_at INTEGER"},
      {5, "ALTER TABLE media ADD COLUMN perceptual_hash TEXT"},
      {6, "ALTER TABLE media ADD COLUMN view_count INTEGER NOT NULL DEFAULT 0"},
      {7, "ALTER TABLE media ADD COLUMN watched_seconds REAL NOT NULL DEFAULT 0"},
      {8, "CREATE INDEX IF NOT EXISTS media_liked_idx ON media(liked)"},
      {9, "ALTER TABLE media ADD COLUMN transcoded_at INTEGER"},
      {10, "ALTER TABLE media ADD COLUMN dwell_seconds REAL NOT NULL DEFAULT 0"},
      {11, "ALTER TABLE libraries ADD COLUMN sort_order INTEGER NOT NULL DEFAULT 0"},
  };
  // The bands of the perceptual hash, which the similarity search looks candidates up by.
  for (int i = 0; i < PHASH_BANDS; i++) all.push_back({12 + i, "ALTER TABLE media ADD COLUMN phash_b" + std::to_string(i) + " INTEGER"});
  std::string dropBands;
  for (int i = 0; i < PHASH_BANDS; i++) dropBands += "DROP INDEX IF EXISTS media_phash_b" + std::to_string(i) + "_idx;";
  const std::vector<Migration> rest = {
      // All superseded by an index with the same first column, or by the media_tags primary key.
      {20, "DROP INDEX IF EXISTS media_library_idx"},
      {21, "DROP INDEX IF EXISTS media_tags_media_idx"},
      {22, "DROP INDEX IF EXISTS media_type_idx"},
      // A label shown instead of the canonical name, which addresses, filters and search keep using.
      {23, "ALTER TABLE tags ADD COLUMN display_name TEXT"},
      // The post a gallery-dl download came from, and the date of the sidecar it was read from.
      {41, "ALTER TABLE media ADD COLUMN source_url TEXT"},
      {42, "ALTER TABLE media ADD COLUMN sidecar_mtime INTEGER"},
      // The tag a user said an unnamed character is not, so it stops being suggested.
      {45, "ALTER TABLE characters ADD COLUMN dismissed_suggestion TEXT"},
      // The hover-scrub sprite: how many frames it holds (0 when making it failed) and when it was written.
      {47, "ALTER TABLE media ADD COLUMN sprite_frames INTEGER"},
      {48, "ALTER TABLE media ADD COLUMN sprite_at INTEGER"},
      // When the thumbnail was written: its version in the address, so browsers keep it until it changes.
      {49, "ALTER TABLE media ADD COLUMN thumb_at INTEGER"},
      // The search index held full paths; emptied here, it is rebuilt with searchPathSql() below.
      {50, "DROP TABLE media_fts; CREATE VIRTUAL TABLE media_fts USING fts5(path, tags)"},
      // Which file on which file system a row was last seen as: tells an unmounted drive from deleted files.
      {51, "ALTER TABLE media ADD COLUMN file_id TEXT"},
      // Where a restore is putting the file, so one cut short by a killed server can be finished.
      {52, "ALTER TABLE trash ADD COLUMN restoring_to TEXT"},
      // The search index without prefix tables; emptied here, rebuilt with them below.
      {53, "DROP TABLE media_fts; CREATE VIRTUAL TABLE media_fts USING " MEDIA_FTS},
      // The band indexes that held only the band; created again below with what "similar" reads.
      {54, dropBands},
  };
  all.insert(all.end(), rest.begin(), rest.end());
  return all;
}

/** media_tags used to be a rowid table, which stored every pair twice. SQLite can't convert one in place. */
void convertMediaTags(Db& d) {
  const auto sql = d.getText("SELECT sql FROM sqlite_master WHERE type = 'table' AND name = 'media_tags'");
  if (!sql || contains(asciiLower(*sql), "without rowid")) return;
  d.transaction([&] {
    d.exec("CREATE TABLE media_tags_new (" + std::string(MEDIA_TAGS_COLUMN_SQL) +
           ") WITHOUT ROWID;"
           "INSERT INTO media_tags_new (media_id, tag_id, confidence, source)"
           "  SELECT media_id, tag_id, confidence, source FROM media_tags ORDER BY media_id, tag_id;"
           "DROP TABLE media_tags;"
           "ALTER TABLE media_tags_new RENAME TO media_tags;");
  });
}

void migrate(Db& d, bool fresh) {
  static const std::regex ADD_COLUMN(R"(^ALTER TABLE (\w+) ADD COLUMN (\w+).*)");
  const auto all = migrations();
  const int latest = all.back().version;
  // user_version can't be trusted for a database from before it: those say 0 whichever columns they
  // have, and some were stamped as current with a column missing. So a column is added when the table
  // lacks it; anything else runs once, by version.
  const i64 current = fresh ? latest : d.count("PRAGMA user_version");
  d.transaction([&] {
    for (const auto& m : all) {
      std::smatch match;
      bool needed = m.version > current;
      if (std::regex_match(m.sql, match, ADD_COLUMN)) {
        needed = !d.count("SELECT COUNT(*) FROM pragma_table_info(?) WHERE name = ?", match[1].str(), match[2].str());
      }
      if (needed) d.exec(m.sql);
    }
  });
  d.exec("PRAGMA user_version = " + std::to_string(latest));
}

/** Marks a database that 2.0 or later has opened: "SAK2". The versions before it left this at 0. */
constexpr i64 APPLICATION_ID = 0x53414b32;

/**
 * 2.0 is another program than the one that wrote a 1.x library, so it leaves a copy of that as it was, once.
 * Not named like a backup: those are deleted after a while.
 */
void keepOldLibrary(Db& d, const std::string& path, bool fresh) {
  if (d.count("PRAGMA application_id") == APPLICATION_ID) return;
  if (!fresh) {
    const std::string file = joinPath(dirname(path), "backups", "before-2.0.db"), part = file + ".part";
    try {
      makeDirs(dirname(file));
      removeFile(part);
      d.run("VACUUM INTO ?", part);
      syncToDisk(part);
      renameFile(part, file);
      logInfo("[sakuya] kept a copy of the library from before 2.0 in " + file);
    } catch (const std::exception& err) {
      removeAll(part);
      throw std::runtime_error("Sakuya 2.0 saves a copy of your library before it opens it, and that failed: " + std::string(err.what()) +
                               ". Free some space and start it again; nothing was changed.");
    }
  }
  d.exec("PRAGMA application_id = " + std::to_string(APPLICATION_ID));
}

/** For rows hashed before the band columns existed. Finds nothing once every row has them. */
void fillBands(Db& d) {
  std::vector<std::pair<i64, std::string>> rows;
  for (auto c = d.query("SELECT id, perceptual_hash FROM media WHERE perceptual_hash IS NOT NULL AND phash_b0 IS NULL"); c.next();)
    rows.emplace_back(c.i(0), c.s(1));
  if (rows.empty()) return;
  d.transaction([&] {
    for (const auto& [id, hash] : rows) d.run("UPDATE media SET " + std::string(PHASH_BANDS_SET) + " WHERE id = ?", phashBands(hash), id);
  });
  logInfo("[sakuya] backfilled perceptual-hash bands for " + std::to_string(rows.size()) + " media rows");
}

/**
 * Index the rows the search index lacks. Goes by what is missing and not by a version, so it also heals a
 * database an older build wrote to. ~30 ms on a 34k library when nothing is.
 */
void fillSearchIndex(Db& d) {
  const i64 missing = d.count("SELECT COUNT(*) FROM media WHERE id NOT IN (SELECT rowid FROM media_fts)");
  if (!missing) return;
  d.exec("INSERT INTO media_fts(rowid, path, tags) SELECT m.id, " + searchPathSql("m") +
         ", COALESCE((SELECT group_concat(t.name, ' ') FROM media_tags mt JOIN tags t ON t.id = mt.tag_id WHERE mt.media_id = m.id), '')"
         " FROM media m WHERE m.id NOT IN (SELECT rowid FROM media_fts)");
  // One merged index instead of the pieces a bulk insert leaves, which every search would walk.
  d.exec("INSERT INTO media_fts(media_fts) VALUES ('optimize')");
  logInfo("[sakuya] built search index for " + std::to_string(missing) + " media rows");
}

void seedSchedules(Db& d) {
  if (!d.count("SELECT COUNT(*) FROM job_schedules WHERE library_id IS NULL"))
    d.exec("INSERT OR IGNORE INTO job_schedules (job_type, library_id, mode, interval_minutes, use_global) VALUES"
           " ('scan', NULL, 'off', 0, 0), ('tag', NULL, 'after-scan', 0, 0), ('hash', NULL, 'after-scan', 0, 0),"
           " ('cleanup', NULL, 'off', 0, 0)");
  // The interval libraries had before schedules existed.
  d.exec("INSERT OR IGNORE INTO job_schedules (job_type, library_id, mode, interval_minutes, use_global)"
         " SELECT 'scan', id, 'interval', auto_scan_interval, 0 FROM libraries WHERE auto_scan_interval > 0");
}

}  // namespace

Db& db() {
  if (!connection) throw DbError("The database is not open");
  return *connection;
}

std::string searchPathSql(const std::string& row) {
  const std::string sep(1, SEP);
  // rtrim with every character but the separator leaves the parent folder, separator included.
  const std::string parent = "length(rtrim(f.path, replace(f.path, '" + sep + "', '')))";
  return "(CASE WHEN " + row + ".source = 'upload' THEN " + row + ".filename ELSE COALESCE((SELECT substr(" + row + ".path, " + parent +
         " + 1) FROM folders f WHERE f.library_id = " + row + ".library_id AND substr(" + row + ".path, 1, length(f.path) + 1) = f.path || '" +
         sep + "' ORDER BY length(f.path) LIMIT 1), " + row + ".path) || ' ' || " + row + ".filename END)";
}

void openDatabase(const std::string& path) {
  dropForeignLog(path);
  connection = new Db(path);
  Db& d = *connection;
  // NORMAL goes with WAL: only checkpoints wait for the disk. A crash can't corrupt anything; a power cut
  // can lose the last few commits, which here are progress ticks and job updates.
  d.exec("PRAGMA busy_timeout = 5000; PRAGMA journal_mode = WAL; PRAGMA foreign_keys = ON; PRAGMA synchronous = NORMAL;"
         // The default cache is 2 MB. Both are ceilings: neither takes memory until that much has been read.
         "PRAGMA cache_size = -65536; PRAGMA mmap_size = 268435456;");
  const bool fresh = !d.getInt("SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = 'libraries'");
  keepOldLibrary(d, path, fresh);
  convertMediaTags(d);
  d.exec(TABLES_SQL);
  d.exec(replaceAll(replaceAll(SEARCH_SQL, "@@FTS@@", MEDIA_FTS), "@@PATH@@", searchPathSql("NEW")));
  migrate(d, fresh);
  fillBands(d);

  // After the migrations, which add the columns these are on.
  // The hash and type come along so that comparing a band's thousand-odd candidates reads no media rows.
  for (int i = 0; i < PHASH_BANDS; i++) {
    const std::string n = std::to_string(i);
    d.exec("CREATE INDEX IF NOT EXISTS media_phash_b" + n + "_idx ON media(phash_b" + n + ", perceptual_hash, type)");
  }
  d.exec(
      // Continue watching: without it the dashboard walked everything ever viewed to find 12 unfinished items.
      "CREATE INDEX IF NOT EXISTS media_in_progress_idx ON media(last_viewed_at) WHERE view_progress > 0.01 AND view_progress < 0.98;"
      // What Discover asks after every like: which items were ever opened or liked.
      "CREATE INDEX IF NOT EXISTS media_engaged_idx ON media(id) WHERE " SAKUYA_ENGAGED ";"
      "CREATE INDEX IF NOT EXISTS media_viewed_undated_idx ON media(id) WHERE last_viewed_at IS NULL AND view_count > 0;"
      "CREATE UNIQUE INDEX IF NOT EXISTS tags_display_name_idx ON tags(display_name COLLATE NOCASE);");
  fillSearchIndex(d);
  relocateMovedUploads(d, dirname(path));
  seedSchedules(d);
}

void resetInterrupted() {
  db().exec(
      "UPDATE jobs SET status = 'error', log = log || ' (interrupted by restart)' WHERE status IN ('queued', 'running');"
      // Would otherwise show "scanning" until the next scan of that library.
      "UPDATE folders SET status = 'error' WHERE status = 'scanning';"
      // gallery-dl picks up where it was when run again.
      "UPDATE download_items SET status = 'queued', pid = NULL WHERE status IN ('running', 'queued');");
}

}  // namespace sakuya
