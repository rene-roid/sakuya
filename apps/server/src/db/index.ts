import path from 'node:path';
import { Database } from 'bun:sqlite';
import { drizzle } from 'drizzle-orm/bun-sqlite';
import { DATA_DIR, DB_PATH } from '../lib/config';
import { dropForeignLog, relocateMovedUploads } from '../lib/storage';
import * as schema from './schema';
import { phashBands, PHASH_BAND_COUNT } from '../lib/phashBands';

dropForeignLog(DB_PATH);
export const sqlite = new Database(DB_PATH, { create: true });
sqlite.exec('PRAGMA journal_mode = WAL;');
sqlite.exec('PRAGMA foreign_keys = ON;');
// NORMAL is the recommended pairing with WAL: commits no longer fsync, only checkpoints do. The
// database can't be corrupted by a crash either way; a power cut can at worst lose the last few
// commits, which here are progress ticks and job updates.
sqlite.exec('PRAGMA synchronous = NORMAL;');
// A scan or tag job writing on the same connection can briefly hold the write lock; wait for it
// rather than failing a request with SQLITE_BUSY.
sqlite.exec('PRAGMA busy_timeout = 5000;');
// The default cache is 2 MB, so a page of results kept re-reading a database of tens of MB from the
// OS. Both are ceilings: neither takes memory until that much of the file has been read.
sqlite.exec('PRAGMA cache_size = -65536;');
sqlite.exec('PRAGMA mmap_size = 268435456;');

/**
 * What free-text search sees of a media row's location: the path from the library folder's own name
 * down, or just the name for an upload. The folders above say nothing about the picture, and with them
 * a search for your user name, or for "sakuya", matched everything.
 */
export function searchPathSql(row: string): string {
  const sep = path.sep;
  // rtrim with every character but the separator leaves the parent folder, separator included.
  const parent = `length(rtrim(f.path, replace(f.path, '${sep}', '')))`;
  return `(CASE WHEN ${row}.source = 'upload' THEN ${row}.filename ELSE COALESCE(
    (SELECT substr(${row}.path, ${parent} + 1) FROM folders f
     WHERE f.library_id = ${row}.library_id AND substr(${row}.path, 1, length(f.path) + 1) = f.path || '${sep}'
     ORDER BY length(f.path) LIMIT 1),
    ${row}.path) || ' ' || ${row}.filename END)`;
}

/**
 * Every search is a prefix search. Without the `prefix` tables a short one merges the match lists of all
 * the words it could start: "motif" took 13 ms on 40k items, and 1 ms with them.
 */
const MEDIA_FTS = `fts5(path, tags, prefix = '1 2 3 4 5')`;

/** Media with any engagement, in the words of the partial index that lists it. */
export const ENGAGED = 'liked = 1 OR view_count > 0 OR watched_seconds > 0 OR dwell_seconds > 0';

const isFreshDb = !sqlite.query(`SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = 'libraries'`).get();

// media_tags used to be a rowid table, which stored every (media_id, tag_id) twice and made a tag
// filter look each row up a second time. SQLite can't convert one in place, so it is copied. This runs
// before the block below, which puts back the index and triggers that go with the old table.
const MEDIA_TAGS_COLUMNS = `
  media_id INTEGER NOT NULL,
  tag_id INTEGER NOT NULL,
  confidence REAL,
  source TEXT NOT NULL DEFAULT 'user',
  PRIMARY KEY (media_id, tag_id)
`;
const mediaTagsSql = (
  sqlite.query(`SELECT sql FROM sqlite_master WHERE type = 'table' AND name = 'media_tags'`).get() as {
    sql: string;
  } | null
)?.sql;
if (mediaTagsSql && !/WITHOUT ROWID/i.test(mediaTagsSql)) {
  sqlite.transaction(() => {
    sqlite.exec(`
      CREATE TABLE media_tags_new (${MEDIA_TAGS_COLUMNS}) WITHOUT ROWID;
      INSERT INTO media_tags_new (media_id, tag_id, confidence, source)
        SELECT media_id, tag_id, confidence, source FROM media_tags ORDER BY media_id, tag_id;
      DROP TABLE media_tags;
      ALTER TABLE media_tags_new RENAME TO media_tags;
    `);
  })();
}

sqlite.exec(`
CREATE TABLE IF NOT EXISTS libraries (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  name TEXT NOT NULL,
  type TEXT NOT NULL DEFAULT 'mixed',
  thumbnail_media_id INTEGER,
  custom_image_path TEXT,
  created_at INTEGER NOT NULL,
  last_visited_at INTEGER,
  auto_scan_interval INTEGER NOT NULL DEFAULT 0,
  sort_order INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE IF NOT EXISTS folders (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  library_id INTEGER NOT NULL,
  path TEXT NOT NULL,
  status TEXT NOT NULL DEFAULT 'pending',
  created_at INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS media (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  library_id INTEGER NOT NULL,
  source TEXT NOT NULL,
  path TEXT NOT NULL,
  filename TEXT NOT NULL,
  type TEXT NOT NULL,
  width INTEGER,
  height INTEGER,
  size_bytes INTEGER NOT NULL DEFAULT 0,
  duration_seconds REAL,
  thumbnail_path TEXT,
  content_hash TEXT,
  mtime INTEGER,
  created_at INTEGER NOT NULL,
  indexed_at INTEGER,
  tagged_at INTEGER,
  transcoded_at INTEGER,
  sprite_frames INTEGER,
  sprite_at INTEGER,
  thumb_at INTEGER,
  last_viewed_at INTEGER,
  view_progress REAL NOT NULL DEFAULT 0,
  view_count INTEGER NOT NULL DEFAULT 0,
  watched_seconds REAL NOT NULL DEFAULT 0,
  dwell_seconds REAL NOT NULL DEFAULT 0,
  liked INTEGER NOT NULL DEFAULT 0,
  liked_at INTEGER,
  perceptual_hash TEXT,
  phash_b0 INTEGER,
  phash_b1 INTEGER,
  phash_b2 INTEGER,
  phash_b3 INTEGER,
  phash_b4 INTEGER,
  phash_b5 INTEGER,
  phash_b6 INTEGER,
  phash_b7 INTEGER,
  source_url TEXT,
  sidecar_mtime INTEGER,
  file_id TEXT
);
CREATE UNIQUE INDEX IF NOT EXISTS media_path_idx ON media(path);
-- (library_id, created_at) rather than library_id alone: browsing a library sorts by created_at,
-- and with only the single-column index every page (and every library card's cover lookup) sorted
-- the whole library in a temp b-tree — 28ms a page on a 15k-item library, 0.14ms with this.
CREATE INDEX IF NOT EXISTS media_library_created_idx ON media(library_id, created_at);
CREATE INDEX IF NOT EXISTS media_created_idx ON media(created_at);
CREATE INDEX IF NOT EXISTS media_last_viewed_idx ON media(last_viewed_at);
-- (type, created_at) rather than type alone, which made a ?type= listing sort every matching row
-- in a temp b-tree to serve the default recent sort.
CREATE INDEX IF NOT EXISTS media_type_created_idx ON media(type, created_at);
CREATE INDEX IF NOT EXISTS media_library_type_idx ON media(library_id, type, created_at);
CREATE INDEX IF NOT EXISTS media_hash_idx ON media(content_hash);
CREATE INDEX IF NOT EXISTS media_liked_idx ON media(liked);
-- The name and size sorts, whole and per library: without them each page sorted every row.
CREATE INDEX IF NOT EXISTS media_name_idx ON media(lower(filename));
CREATE INDEX IF NOT EXISTS media_size_idx ON media(size_bytes);
CREATE INDEX IF NOT EXISTS media_library_name_idx ON media(library_id, lower(filename));
CREATE INDEX IF NOT EXISTS media_library_size_idx ON media(library_id, size_bytes);
CREATE TABLE IF NOT EXISTS tags (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  name TEXT NOT NULL,
  category TEXT NOT NULL DEFAULT 'general',
  usage_count INTEGER NOT NULL DEFAULT 0,
  display_name TEXT
);
CREATE UNIQUE INDEX IF NOT EXISTS tags_name_idx ON tags(name);
CREATE TABLE IF NOT EXISTS media_tags (${MEDIA_TAGS_COLUMNS}) WITHOUT ROWID;
CREATE INDEX IF NOT EXISTS media_tags_tag_idx ON media_tags(tag_id);
-- AI tags the user removed from one item, so a retag doesn't put them back.
CREATE TABLE IF NOT EXISTS media_tag_vetoes (
  media_id INTEGER NOT NULL REFERENCES media(id) ON DELETE CASCADE,
  tag_id INTEGER NOT NULL REFERENCES tags(id) ON DELETE CASCADE,
  created_at INTEGER NOT NULL,
  PRIMARY KEY (media_id, tag_id)
);
CREATE INDEX IF NOT EXISTS media_tag_vetoes_tag_idx ON media_tag_vetoes(tag_id);
-- Booru-style siblings: from_tag_id is an alias of to_tag_id. Every write of the alias lands on
-- the target, so to_tag_id is never itself an alias.
CREATE TABLE IF NOT EXISTS tag_siblings (
  from_tag_id INTEGER PRIMARY KEY REFERENCES tags(id) ON DELETE CASCADE,
  to_tag_id INTEGER NOT NULL REFERENCES tags(id) ON DELETE CASCADE,
  created_at INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS tag_siblings_to_idx ON tag_siblings(to_tag_id);
-- tag_id implies implies_tag_id: an item carrying the first gets the second with source 'implied'.
CREATE TABLE IF NOT EXISTS tag_implications (
  tag_id INTEGER NOT NULL REFERENCES tags(id) ON DELETE CASCADE,
  implies_tag_id INTEGER NOT NULL REFERENCES tags(id) ON DELETE CASCADE,
  created_at INTEGER NOT NULL,
  PRIMARY KEY (tag_id, implies_tag_id)
);
CREATE INDEX IF NOT EXISTS tag_implications_implies_idx ON tag_implications(implies_tag_id);
CREATE TABLE IF NOT EXISTS boards (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  name TEXT NOT NULL,
  created_at INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS board_media (
  board_id INTEGER NOT NULL REFERENCES boards(id) ON DELETE CASCADE,
  media_id INTEGER NOT NULL REFERENCES media(id) ON DELETE CASCADE,
  added_at INTEGER NOT NULL,
  PRIMARY KEY (board_id, media_id)
);
CREATE INDEX IF NOT EXISTS board_media_media_idx ON board_media(media_id);
CREATE TABLE IF NOT EXISTS jobs (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  type TEXT NOT NULL,
  library_id INTEGER,
  label TEXT NOT NULL DEFAULT '',
  status TEXT NOT NULL DEFAULT 'queued',
  progress INTEGER NOT NULL DEFAULT 0,
  total INTEGER NOT NULL DEFAULT 0,
  log TEXT NOT NULL DEFAULT '',
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS settings (
  key TEXT PRIMARY KEY,
  value TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS job_schedules (
  job_type TEXT NOT NULL,
  library_id INTEGER,
  mode TEXT NOT NULL,
  interval_minutes INTEGER NOT NULL DEFAULT 0,
  use_global INTEGER NOT NULL DEFAULT 0,
  PRIMARY KEY (job_type, library_id)
);
CREATE TABLE IF NOT EXISTS download_batches (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  library_id INTEGER NOT NULL,
  folder_path TEXT NOT NULL,
  extra_args TEXT,
  cookie_file_id INTEGER,
  created_at INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS download_items (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  batch_id INTEGER NOT NULL,
  url TEXT NOT NULL,
  status TEXT NOT NULL DEFAULT 'queued',
  files_downloaded INTEGER NOT NULL DEFAULT 0,
  pid INTEGER,
  error_message TEXT,
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS download_items_batch_idx ON download_items(batch_id);
CREATE TABLE IF NOT EXISTS download_logs (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  item_id INTEGER NOT NULL,
  line TEXT NOT NULL,
  created_at INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS download_logs_item_idx ON download_logs(item_id);
CREATE TABLE IF NOT EXISTS download_files (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  item_id INTEGER NOT NULL,
  path TEXT NOT NULL
);
CREATE INDEX IF NOT EXISTS download_files_item_idx ON download_files(item_id);
CREATE TABLE IF NOT EXISTS download_cookies (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  filename TEXT NOT NULL,
  stored_path TEXT NOT NULL,
  uploaded_at INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS saved_searches (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  name TEXT NOT NULL,
  query TEXT NOT NULL,
  created_at INTEGER NOT NULL
);
CREATE UNIQUE INDEX IF NOT EXISTS saved_searches_name_idx ON saved_searches(name);
-- Deleted media waiting out the retention window. trashed_path is relative to <dataDir>/trash so a
-- data-dir move keeps it valid; media_json is the media row with its tags, vetoes and boards.
CREATE TABLE IF NOT EXISTS trash (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  media_id INTEGER NOT NULL,
  library_id INTEGER NOT NULL,
  filename TEXT NOT NULL,
  type TEXT NOT NULL,
  size_bytes INTEGER NOT NULL DEFAULT 0,
  original_path TEXT NOT NULL,
  trashed_path TEXT NOT NULL,
  trashed_at INTEGER NOT NULL,
  media_json TEXT NOT NULL,
  restoring_to TEXT
);
CREATE INDEX IF NOT EXISTS trash_trashed_at_idx ON trash(trashed_at);
CREATE TABLE IF NOT EXISTS characters (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  tag_id INTEGER REFERENCES tags(id) ON DELETE SET NULL,
  cover_detection_id INTEGER REFERENCES character_detections(id) ON DELETE SET NULL,
  hidden INTEGER NOT NULL DEFAULT 0,
  created_at INTEGER NOT NULL,
  dismissed_suggestion TEXT
);
CREATE INDEX IF NOT EXISTS characters_tag_idx ON characters(tag_id);
CREATE TABLE IF NOT EXISTS character_detections (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  media_id INTEGER NOT NULL REFERENCES media(id) ON DELETE CASCADE,
  x REAL NOT NULL,
  y REAL NOT NULL,
  w REAL NOT NULL,
  h REAL NOT NULL,
  score REAL NOT NULL,
  embedding BLOB NOT NULL,
  character_id INTEGER REFERENCES characters(id) ON DELETE SET NULL,
  assignment TEXT NOT NULL DEFAULT 'auto',
  created_at INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS character_detections_media_idx ON character_detections(media_id);
CREATE INDEX IF NOT EXISTS character_detections_character_idx ON character_detections(character_id);
CREATE TABLE IF NOT EXISTS character_scans (
  media_id INTEGER PRIMARY KEY REFERENCES media(id) ON DELETE CASCADE,
  scanned_at INTEGER NOT NULL,
  detections INTEGER NOT NULL
);
-- Search by description: one CLIP image embedding per media item, 512 float16 values. The model column
-- names the encoder, so switching models re-embeds instead of mixing two spaces.
CREATE TABLE IF NOT EXISTS media_embeddings (
  media_id INTEGER PRIMARY KEY REFERENCES media(id) ON DELETE CASCADE,
  model TEXT NOT NULL,
  embedding BLOB NOT NULL,
  created_at INTEGER NOT NULL
);
-- Counting the rows of a model through the table itself reads every embedding.
CREATE INDEX IF NOT EXISTS media_embeddings_model_idx ON media_embeddings(model, created_at);
-- Discover steering. Keyed by tag name rather than id: a cleanup prunes unused tag rows, and a
-- mute has to survive the tag coming back on the next tag run.
CREATE TABLE IF NOT EXISTS tag_preferences (
  tag TEXT PRIMARY KEY,
  mode TEXT NOT NULL,
  updated_at INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS media_feedback (
  media_id INTEGER NOT NULL REFERENCES media(id) ON DELETE CASCADE,
  kind TEXT NOT NULL,
  at INTEGER NOT NULL,
  PRIMARY KEY (media_id, kind)
);

-- Free-text search index over filenames/paths and tag names. Replaces a pair of unindexable
-- LIKE '%term%' scans; see buildMediaFilter in routes/media.ts.
--
-- rowid is media.id, which is what lets the triggers below address a row directly and what the
-- search subquery selects. The path column holds searchPathSql(), so searching a folder name works.
CREATE VIRTUAL TABLE IF NOT EXISTS media_fts USING ${MEDIA_FTS};

-- Triggers rather than application writes: media rows are inserted and renamed from several
-- places (scanner, uploads, downloader, bulk rename), and an index that only some of those
-- paths maintain is worse than no index at all. Dropped first where what they write has changed.
DROP TRIGGER IF EXISTS media_fts_ai;
DROP TRIGGER IF EXISTS media_fts_au;
CREATE TRIGGER media_fts_ai AFTER INSERT ON media BEGIN
  INSERT INTO media_fts(rowid, path, tags) VALUES (NEW.id, ${searchPathSql('NEW')}, '');
END;
CREATE TRIGGER IF NOT EXISTS media_fts_ad AFTER DELETE ON media BEGIN
  DELETE FROM media_fts WHERE rowid = OLD.id;
END;
CREATE TRIGGER media_fts_au AFTER UPDATE OF path, filename ON media BEGIN
  UPDATE media_fts SET path = ${searchPathSql('NEW')} WHERE rowid = NEW.id;
END;
-- A tag change rewrites that media's whole tag string; there is no cheaper incremental form,
-- and the row count touched is one.
CREATE TRIGGER IF NOT EXISTS media_tags_fts_ai AFTER INSERT ON media_tags BEGIN
  UPDATE media_fts SET tags = COALESCE(
    (SELECT group_concat(t.name, ' ') FROM media_tags mt JOIN tags t ON t.id = mt.tag_id WHERE mt.media_id = NEW.media_id),
    ''
  ) WHERE rowid = NEW.media_id;
END;
CREATE TRIGGER IF NOT EXISTS media_tags_fts_ad AFTER DELETE ON media_tags BEGIN
  UPDATE media_fts SET tags = COALESCE(
    (SELECT group_concat(t.name, ' ') FROM media_tags mt JOIN tags t ON t.id = mt.tag_id WHERE mt.media_id = OLD.media_id),
    ''
  ) WHERE rowid = OLD.media_id;
END;
`);

// Versioned migrations, tracked via PRAGMA user_version so each runs exactly once.
// Add new columns/indexes here (next version number) instead of a bare try/catch —
// a real failure (locked file, disk full) should crash loudly, not get swallowed
// alongside "column already exists".
const BANDS = [...Array(PHASH_BAND_COUNT).keys()];
const MIGRATIONS: { version: number; sql: string }[] = [
  { version: 1, sql: 'ALTER TABLE libraries ADD COLUMN auto_scan_interval INTEGER NOT NULL DEFAULT 0' },
  { version: 2, sql: 'ALTER TABLE libraries ADD COLUMN custom_image_path TEXT' },
  { version: 3, sql: 'ALTER TABLE media ADD COLUMN liked INTEGER NOT NULL DEFAULT 0' },
  { version: 4, sql: 'ALTER TABLE media ADD COLUMN liked_at INTEGER' },
  { version: 5, sql: 'ALTER TABLE media ADD COLUMN perceptual_hash TEXT' },
  { version: 6, sql: 'ALTER TABLE media ADD COLUMN view_count INTEGER NOT NULL DEFAULT 0' },
  { version: 7, sql: 'ALTER TABLE media ADD COLUMN watched_seconds REAL NOT NULL DEFAULT 0' },
  { version: 8, sql: 'CREATE INDEX IF NOT EXISTS media_liked_idx ON media(liked)' },
  { version: 9, sql: 'ALTER TABLE media ADD COLUMN transcoded_at INTEGER' },
  { version: 10, sql: 'ALTER TABLE media ADD COLUMN dwell_seconds REAL NOT NULL DEFAULT 0' },
  { version: 11, sql: 'ALTER TABLE libraries ADD COLUMN sort_order INTEGER NOT NULL DEFAULT 0' },
  // Perceptual-hash bands: eight indexed 8-bit slices of media.perceptual_hash, so similarity
  // search can prefilter candidates rather than scanning every image row. Values are backfilled
  // from the existing hashes below — no re-hashing of files is needed.
  // Versions 12-19, one per band.
  ...BANDS.map((i) => ({ version: 12 + i, sql: `ALTER TABLE media ADD COLUMN phash_b${i} INTEGER` })),
  // Both superseded: media_library_created_idx has library_id as its prefix, and the media_tags
  // primary key (media_id, tag_id) already serves every media_id lookup.
  { version: 20, sql: 'DROP INDEX IF EXISTS media_library_idx' },
  { version: 21, sql: 'DROP INDEX IF EXISTS media_tags_media_idx' },
  // Superseded by media_type_created_idx, which the CREATE block above adds.
  { version: 22, sql: 'DROP INDEX IF EXISTS media_type_idx' },
  // A label shown instead of the canonical name, which URLs, filters and search keep using.
  { version: 23, sql: 'ALTER TABLE tags ADD COLUMN display_name TEXT' },
  // The post a gallery-dl download came from, and the mtime of the sidecar it was read from so a
  // rescan only re-reads a sidecar that changed.
  { version: 41, sql: 'ALTER TABLE media ADD COLUMN source_url TEXT' },
  { version: 42, sql: 'ALTER TABLE media ADD COLUMN sidecar_mtime INTEGER' },
  // The WD tag a user said an unnamed character is not, so it stops being suggested.
  { version: 45, sql: 'ALTER TABLE characters ADD COLUMN dismissed_suggestion TEXT' },
  // The hover-scrub sprite: how many frames it holds (0 when generation failed) and when it was written.
  { version: 47, sql: 'ALTER TABLE media ADD COLUMN sprite_frames INTEGER' },
  { version: 48, sql: 'ALTER TABLE media ADD COLUMN sprite_at INTEGER' },
  // When the thumbnail was written: its version in the URL, so browsers can keep it until it changes.
  { version: 49, sql: 'ALTER TABLE media ADD COLUMN thumb_at INTEGER' },
  // The search index held full paths; emptied here, it is rebuilt with searchPathSql() below.
  { version: 50, sql: 'DROP TABLE media_fts; CREATE VIRTUAL TABLE media_fts USING fts5(path, tags)' },
  // Which file on which filesystem a row was last seen as: tells an unmounted drive from deleted files.
  { version: 51, sql: 'ALTER TABLE media ADD COLUMN file_id TEXT' },
  // Where a restore is putting the file, so one cut short by a killed server can be finished.
  { version: 52, sql: 'ALTER TABLE trash ADD COLUMN restoring_to TEXT' },
  // The search index without prefix tables; emptied here, rebuilt with them below.
  { version: 53, sql: `DROP TABLE media_fts; CREATE VIRTUAL TABLE media_fts USING ${MEDIA_FTS}` },
  // The band indexes that held only the band; created again below with what "similar" reads.
  { version: 54, sql: BANDS.map((i) => `DROP INDEX IF EXISTS media_phash_b${i}_idx;`).join(' ') },
];
const LATEST_VERSION = MIGRATIONS[MIGRATIONS.length - 1].version;
const ADD_COLUMN = /^ALTER TABLE (\w+) ADD COLUMN (\w+)/i;

/** True when this migration adds a column the table already has. */
function columnExists(sql: string): boolean {
  const match = ADD_COLUMN.exec(sql);
  if (!match) return false;
  const cols = sqlite.query(`PRAGMA table_info(${match[1]})`).all() as { name: string }[];
  return cols.some((c) => c.name === match[2]);
}

// user_version alone can't be trusted for DBs that predate it: they report 0 regardless of which
// columns the old ad-hoc try/catch mechanism actually managed to add, and a DB last booted before
// the transcode release ended up stamped as current while `media.transcoded_at` was still missing.
// So ADD COLUMN migrations are decided by the real schema, which also heals a DB already stamped
// wrong; anything else (index creation, future backfills) still runs once, by version.
const currentVersion = isFreshDb
  ? LATEST_VERSION // the CREATE TABLE block above already has every column
  : (sqlite.query('PRAGMA user_version').get() as { user_version: number }).user_version;

sqlite.transaction(() => {
  for (const m of MIGRATIONS) {
    if (ADD_COLUMN.test(m.sql) ? !columnExists(m.sql) : m.version > currentVersion) sqlite.exec(m.sql);
  }
})();
sqlite.exec(`PRAGMA user_version = ${LATEST_VERSION}`);

// Backfill phash bands for rows hashed before the band columns existed. Derived from the stored
// hex, so nothing is re-hashed and no files are read. Keyed on the data rather than a migration
// version so it also heals rows written by a build that knew the hash but not the bands; once
// every row is filled this finds nothing and does no writes.
const unbanded = sqlite
  .query(`SELECT id, perceptual_hash AS hash FROM media WHERE perceptual_hash IS NOT NULL AND phash_b0 IS NULL`)
  .all() as { id: number; hash: string }[];
if (unbanded.length > 0) {
  const setBands = sqlite.prepare(
    `UPDATE media SET ${BANDS.map((i) => `phash_b${i}=?`).join(', ')} WHERE id = ?`,
  );
  sqlite.transaction(() => {
    for (const row of unbanded) setBands.run(...phashBands(row.hash), row.id);
  })();
  console.log(`[sakuya] backfilled perceptual-hash bands for ${unbanded.length} media rows`);
}

// Built here rather than in the CREATE TABLE block above, which runs before the migrations that
// add these columns — on an existing database that block would reference columns that don't exist
// yet. Creating them after the backfill is also cheaper than maintaining them during it.
// IF NOT EXISTS keeps this idempotent across both fresh and migrated databases.
// The hash and type come along so that comparing a band's thousand-odd candidates reads no media rows.
sqlite.exec(
  BANDS.map(
    (i) => `CREATE INDEX IF NOT EXISTS media_phash_b${i}_idx ON media(phash_b${i}, perceptual_hash, type);`,
  ).join('\n'),
);
// Continue Watching: without it the dashboard walked everything ever viewed to find 12 unfinished items.
sqlite.exec(
  'CREATE INDEX IF NOT EXISTS media_in_progress_idx ON media(last_viewed_at) WHERE view_progress > 0.01 AND view_progress < 0.98',
);
// What Discover asks after every like: which items were ever opened or liked, a small part of a library.
sqlite.exec(`CREATE INDEX IF NOT EXISTS media_engaged_idx ON media(id) WHERE ${ENGAGED}`);
sqlite.exec(
  'CREATE INDEX IF NOT EXISTS media_viewed_undated_idx ON media(id) WHERE last_viewed_at IS NULL AND view_count > 0',
);
// After the migrations for the same reason: display_name is added by one.
sqlite.exec('CREATE UNIQUE INDEX IF NOT EXISTS tags_display_name_idx ON tags(display_name COLLATE NOCASE)');

// Populate the search index for rows that predate it. Keyed on which rows are missing rather
// than a migration version, so it also heals a database that lost the index or was written to by
// an older build. Costs ~30ms on a 34k-row library once every row is present.
// Counted separately rather than read off .changes: an insert into an FTS5 table reports the
// writes to its shadow tables, which is several times the number of rows actually indexed.
const pendingIndex = (
  sqlite.query(`SELECT COUNT(*) AS c FROM media WHERE id NOT IN (SELECT rowid FROM media_fts)`).get() as { c: number }
).c;
if (pendingIndex > 0) {
  sqlite.exec(`INSERT INTO media_fts(rowid, path, tags)
               SELECT m.id, ${searchPathSql('m')},
                      COALESCE(
                        (SELECT group_concat(t.name, ' ') FROM media_tags mt JOIN tags t ON t.id = mt.tag_id
                         WHERE mt.media_id = m.id),
                        ''
                      )
               FROM media m WHERE m.id NOT IN (SELECT rowid FROM media_fts)`);
  // One merged index instead of the pieces a bulk insert leaves, which every search would walk.
  sqlite.exec(`INSERT INTO media_fts(media_fts) VALUES ('optimize')`);
  console.log(`[sakuya] built search index for ${pendingIndex} media rows`);
}

relocateMovedUploads(sqlite, DATA_DIR);

/**
 * Settle what the previous server process left unfinished. Called once this one holds the port, not at
 * import: a second copy started by accident would otherwise mark the running one's jobs as failed.
 */
export function resetInterrupted(): void {
  // Jobs interrupted by a server restart can never finish — mark them as errored.
  sqlite.exec(
    `UPDATE jobs SET status = 'error', log = log || ' (interrupted by restart)' WHERE status IN ('queued', 'running')`,
  );
  // Their folders would otherwise show "scanning" until the next scan of that library.
  sqlite.exec(`UPDATE folders SET status = 'error' WHERE status = 'scanning'`);
  // Download items interrupted by a server restart lose their tracked process — mark running as queued
  // (gallery-dl resumes safely on re-run) and clear stale pids.
  sqlite.exec(`UPDATE download_items SET status = 'queued', pid = NULL WHERE status IN ('running', 'queued')`);
}

export const db = drizzle(sqlite, { schema });
export { schema };

// Seed global defaults for job schedules if none exist yet.
const globalCount = sqlite.query('SELECT COUNT(*) AS c FROM job_schedules WHERE library_id IS NULL').get() as { c: number };
if (globalCount.c === 0) {
  const insertGlobal = sqlite.prepare(
    'INSERT OR IGNORE INTO job_schedules (job_type, library_id, mode, interval_minutes, use_global) VALUES (?, NULL, ?, 0, 0)',
  );
  insertGlobal.run('scan', 'off');
  insertGlobal.run('tag', 'after-scan');
  insertGlobal.run('hash', 'after-scan');
  insertGlobal.run('cleanup', 'off');
}

// Migrate legacy per-library autoScanInterval values into job_schedules once.
const libRows = sqlite
  .query('SELECT id, auto_scan_interval FROM libraries WHERE auto_scan_interval > 0')
  .all() as { id: number; auto_scan_interval: number }[];
if (libRows.length > 0) {
  const insertLib = sqlite.prepare(
    "INSERT OR IGNORE INTO job_schedules (job_type, library_id, mode, interval_minutes, use_global) VALUES ('scan', ?, 'interval', ?, 0)",
  );
  for (const lib of libRows) insertLib.run(lib.id, lib.auto_scan_interval);
}
