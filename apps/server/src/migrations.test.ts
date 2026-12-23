import { describe, expect, test } from 'bun:test';
import { Database } from 'bun:sqlite';
import path from 'node:path';
import { useTestConfig } from './testConfig';

const dataDir = useTestConfig('migrations');

// A DB last booted before the transcode release: it has every column up to v8, no transcoded_at,
// and (like every DB from that era) user_version 0. Docker users who skipped that release hit this.
const legacy = new Database(path.join(dataDir, 'tbge.db'), { create: true });
legacy.exec(`
CREATE TABLE libraries (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  name TEXT NOT NULL,
  type TEXT NOT NULL DEFAULT 'mixed',
  thumbnail_media_id INTEGER,
  custom_image_path TEXT,
  created_at INTEGER NOT NULL,
  last_visited_at INTEGER,
  auto_scan_interval INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE media (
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
  last_viewed_at INTEGER,
  view_progress REAL NOT NULL DEFAULT 0,
  view_count INTEGER NOT NULL DEFAULT 0,
  watched_seconds REAL NOT NULL DEFAULT 0,
  liked INTEGER NOT NULL DEFAULT 0,
  liked_at INTEGER,
  perceptual_hash TEXT
);
CREATE INDEX media_type_idx ON media(type);
CREATE TABLE tags (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  name TEXT NOT NULL,
  category TEXT NOT NULL DEFAULT 'general',
  usage_count INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE media_tags (
  media_id INTEGER NOT NULL,
  tag_id INTEGER NOT NULL,
  confidence REAL,
  source TEXT NOT NULL DEFAULT 'user',
  PRIMARY KEY (media_id, tag_id)
);
INSERT INTO media (library_id, source, path, filename, type, created_at) VALUES (1, 'folder', '/m/a.png', 'a.png', 'image', 1);
INSERT INTO tags (name) VALUES ('sky'), ('sea'), ('sun');
INSERT INTO media_tags VALUES (1, 2, 0.5, 'ai'), (1, 1, NULL, 'user');
`);
legacy.close();

describe('schema migrations', () => {
  test('add the columns a pre-user_version database is missing', async () => {
    await import('./db');

    const db = new Database(path.join(dataDir, 'tbge.db'));
    const cols = (db.query('PRAGMA table_info(media)').all() as { name: string }[]).map((c) => c.name);
    db.close();

    expect(cols).toContain('transcoded_at');
    expect(cols).toContain('dwell_seconds');
    // Perceptual-hash bands: added long after this legacy snapshot was taken.
    expect(cols).toContain('phash_b0');
    expect(cols).toContain('phash_b7');
  });

  test('the phash band indexes exist on a migrated database', async () => {
    await import('./db');

    const db = new Database(path.join(dataDir, 'tbge.db'));
    const indexes = (db.query(`SELECT name FROM sqlite_master WHERE type = 'index'`).all() as { name: string }[]).map(
      (r) => r.name,
    );
    db.close();

    // These are created after the migrations rather than in the CREATE TABLE block, because that
    // block runs first and would reference columns an existing database doesn't have yet.
    for (let i = 0; i < 8; i++) expect(indexes).toContain(`media_phash_b${i}_idx`);
  });

  test('the single-column type index is replaced by the (type, created_at) one', async () => {
    await import('./db');

    const db = new Database(path.join(dataDir, 'tbge.db'));
    const indexes = (db.query(`SELECT name FROM sqlite_master WHERE type = 'index'`).all() as { name: string }[]).map(
      (r) => r.name,
    );
    db.close();

    expect(indexes).toContain('media_type_created_idx');
    expect(indexes).not.toContain('media_type_idx');
  });

  test('media_tags becomes a WITHOUT ROWID table, keeping its rows, index and search triggers', async () => {
    const { sqlite } = await import('./db');

    const objects = sqlite.query(`SELECT name, sql FROM sqlite_master WHERE tbl_name = 'media_tags'`).all() as {
      name: string;
      sql: string | null;
    }[];
    expect(objects.find((o) => o.name === 'media_tags')?.sql).toContain('WITHOUT ROWID');
    expect(objects.map((o) => o.name)).toEqual(
      expect.arrayContaining(['media_tags_tag_idx', 'media_tags_fts_ai', 'media_tags_fts_ad']),
    );
    expect(sqlite.query('SELECT * FROM media_tags').all()).toEqual([
      { media_id: 1, tag_id: 1, confidence: null, source: 'user' },
      { media_id: 1, tag_id: 2, confidence: 0.5, source: 'ai' },
    ]);

    const found = (term: string) => sqlite.query('SELECT rowid FROM media_fts WHERE media_fts MATCH ?').all(term).length;
    expect([found('sky'), found('sun')]).toEqual([1, 0]);
    sqlite.exec('INSERT INTO media_tags (media_id, tag_id) VALUES (1, 3)');
    expect(found('sun')).toBe(1);
  });

  test('the live schema matches the Drizzle definitions', async () => {
    const { sqlite, schema } = await import('./db');
    const { getTableConfig } = await import('drizzle-orm/sqlite-core');

    // db/index.ts hand-writes CREATE TABLE while schema.ts declares the same tables for Drizzle.
    // Two sources of truth is what let `transcoded_at` go missing while user_version claimed the
    // database was current, so compare them directly rather than trusting they were kept in step.
    const tables = Object.values(schema).filter((t): t is never => {
      try {
        getTableConfig(t as never);
        return true;
      } catch {
        return false;
      }
    });
    expect(tables.length).toBeGreaterThan(0);

    for (const table of tables) {
      const { name, columns } = getTableConfig(table);
      const live = (sqlite.query(`PRAGMA table_info(${name})`).all() as { name: string }[]).map((c) => c.name);
      expect({ table: name, columns: live.slice().sort() }).toEqual({
        table: name,
        columns: columns.map((c) => c.name).sort(),
      });
    }
  });
});
