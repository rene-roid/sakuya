import { describe, expect, spyOn, test } from 'bun:test';
import { Database } from 'bun:sqlite';
import fs from 'node:fs';
import path from 'node:path';
import { useTestConfig } from './testConfig';

// Importing the database gives a data dir with today's schema to copy.
const root = useTestConfig('storage');
const { sqlite } = await import('./db');
const { clearMoveLeftovers, migrateDataDir, relocateMovedUploads } = await import('./lib/storage');

let count = 0;
/** A data dir with one upload, a library cover inside it and a file from a folder elsewhere. */
function makeDataDir(): string {
  const dir = path.join(root, `data-${count++}`);
  for (const sub of ['thumbnails', 'uploads']) fs.mkdirSync(path.join(dir, sub), { recursive: true });
  fs.writeFileSync(path.join(dir, 'thumbnails', 'a.webp'), 'thumb');
  fs.writeFileSync(path.join(dir, 'uploads', 'x.png'), 'upload');
  sqlite.query('VACUUM INTO ?').run(path.join(dir, 'tbge.db'));
  const db = new Database(path.join(dir, 'tbge.db'));
  db.query(`INSERT INTO libraries (id, name, created_at, custom_image_path) VALUES (1, 'l', 0, ?)`).run(
    path.join(dir, 'covers', '1.webp'),
  );
  const media = db.query(
    `INSERT INTO media (library_id, source, path, filename, type, created_at) VALUES (1, ?, ?, 'f', 'image', 0)`,
  );
  media.run('upload', path.join(dir, 'uploads', 'x.png'));
  media.run('folder', '/elsewhere/uploads/y.png');
  db.close();
  return dir;
}

function pathsIn(dir: string) {
  const db = new Database(path.join(dir, 'tbge.db'));
  const media = (db.query('SELECT path FROM media ORDER BY id').all() as { path: string }[]).map((r) => r.path);
  const { cover } = db.query('SELECT custom_image_path AS cover FROM libraries').get() as { cover: string };
  db.close();
  return { media, cover };
}

describe('migrateDataDir', () => {
  test('moves every file and points the stored paths at the new place', () => {
    const from = makeDataDir();
    const to = path.join(root, 'moved', '.sakuya');

    migrateDataDir(from, to);

    expect(fs.readFileSync(path.join(to, 'thumbnails', 'a.webp'), 'utf8')).toBe('thumb');
    expect(pathsIn(to)).toEqual({
      media: [path.join(to, 'uploads', 'x.png'), '/elsewhere/uploads/y.png'],
      cover: path.join(to, 'covers', '1.webp'),
    });
    expect(fs.existsSync(from)).toBe(false);
    expect(fs.existsSync(`${to}.partial`)).toBe(false);
  });

  test('moves into a folder that already exists without a database', () => {
    const from = makeDataDir();
    const to = path.join(root, 'existing');
    fs.mkdirSync(path.join(to, 'thumbnails'), { recursive: true });
    fs.writeFileSync(path.join(to, 'thumbnails', 'a.webp'), 'older');
    fs.writeFileSync(path.join(to, 'mine.txt'), 'mine');
    migrateDataDir(from, to);
    expect(fs.existsSync(path.join(to, 'tbge.db'))).toBe(true);
    expect(fs.existsSync(path.join(to, 'uploads', 'x.png'))).toBe(true);
    expect(fs.readFileSync(path.join(to, 'thumbnails', 'a.webp'), 'utf8')).toBe('thumb');
    expect(fs.readFileSync(path.join(to, 'mine.txt'), 'utf8')).toBe('mine');
    expect(fs.readdirSync(root).filter((name) => name.startsWith('existing'))).toEqual(['existing']);
  });

  test("the log of a database that is no longer in the target is not taken for this one's", () => {
    const from = makeDataDir();
    const to = path.join(root, 'old-log');
    fs.mkdirSync(to);
    fs.writeFileSync(path.join(to, 'tbge.db-wal'), 'old');
    migrateDataDir(from, to);
    expect(fs.existsSync(path.join(to, 'tbge.db-wal'))).toBe(false);
    expect(fs.readFileSync(path.join(to, 'tbge.db-wal.replaced'), 'utf8')).toBe('old');
  });

  test('a target that already exists never stands there without the database', () => {
    // The home folder is the one the next start opens as soon as it exists, whatever is in it.
    const from = makeDataDir();
    const to = path.join(root, 'cut-target');
    fs.mkdirSync(path.join(to, 'thumbnails'), { recursive: true });
    const seen: string[] = [];
    const rename = fs.renameSync;
    const spy = spyOn(fs, 'renameSync').mockImplementation((a, b) => {
      rename(a, b);
      if (fs.existsSync(to)) seen.push(fs.existsSync(path.join(to, 'tbge.db')) ? 'whole' : 'without database');
    });
    try {
      migrateDataDir(from, to);
    } finally {
      spy.mockRestore();
    }
    expect(new Set(seen)).toEqual(new Set(['whole']));
  });

  test("folders of somebody else's with the names a move uses are left alone", () => {
    const from = makeDataDir();
    const to = path.join(root, 'taken-names');
    for (const theirs of [`${to}.partial`, `${from}.moved`]) {
      fs.mkdirSync(theirs);
      fs.writeFileSync(path.join(theirs, 'keep.txt'), 'x');
      clearMoveLeftovers([from, to]);
      expect(() => migrateDataDir(from, to)).toThrow(/already exists/);
      expect(fs.existsSync(path.join(theirs, 'keep.txt'))).toBe(true);
      fs.rmSync(theirs, { recursive: true });
    }
    expect(fs.existsSync(path.join(from, 'tbge.db'))).toBe(true);
    expect(fs.existsSync(to)).toBe(false);
  });

  test('refuses a target that already holds a database, leaving both alone', () => {
    const [from, to] = [makeDataDir(), makeDataDir()];
    expect(() => migrateDataDir(from, to)).toThrow(/already holds/);
    expect(pathsIn(from).media[0]).toBe(path.join(from, 'uploads', 'x.png'));
    expect(pathsIn(to).media[0]).toBe(path.join(to, 'uploads', 'x.png'));
  });

  test('refuses a no-op move onto itself', () => {
    const from = makeDataDir();
    expect(() => migrateDataDir(from, path.join(from, '.'))).toThrow(/same folder/);
    expect(fs.existsSync(path.join(from, 'tbge.db'))).toBe(true);
  });
});

test.skipIf(process.getuid?.() === 0)('a source that cannot be deleted still leaves its place, so the next start uses the copy', () => {
  // Whether the home folder exists is what picks the data dir at the next start (resolveDataDir).
  const from = makeDataDir();
  const to = path.join(root, 'cut-cleanup');
  const stuck = path.join(from, 'thumbnails');
  fs.chmodSync(stuck, 0o555);
  try {
    migrateDataDir(from, to);
    expect(fs.existsSync(from)).toBe(false);
    expect(pathsIn(to).media[0]).toBe(path.join(to, 'uploads', 'x.png'));
    expect(fs.existsSync(`${from}.moved`)).toBe(true);
  } finally {
    for (const dir of [stuck, path.join(`${from}.moved`, 'thumbnails')]) if (fs.existsSync(dir)) fs.chmodSync(dir, 0o755);
  }

  // What a move that was cut short left behind goes at the next start.
  clearMoveLeftovers([from]);
  expect(fs.existsSync(`${from}.moved`)).toBe(false);
});

test('files of a folder inside the data dir keep their searchable path when it moves', () => {
  const from = makeDataDir();
  const to = path.join(root, 'searchable');
  const db = new Database(path.join(from, 'tbge.db'));
  const pics = path.join(from, 'downloader', 'pics');
  db.query(`INSERT INTO folders (library_id, path, created_at) VALUES (1, ?, 0)`).run(pics);
  db.query(
    `INSERT INTO media (id, library_id, source, path, filename, type, created_at) VALUES (77, 1, 'folder', ?, 'z.png', 'image', 0)`,
  ).run(path.join(pics, 'z.png'));
  const indexed = (dir: Database) => (dir.query('SELECT path FROM media_fts WHERE rowid = 77').get() as { path: string }).path;
  const before = indexed(db);
  expect(before).toStartWith(`pics${path.sep}z.png`);
  db.close();

  migrateDataDir(from, to);
  const moved = new Database(path.join(to, 'tbge.db'));
  expect(indexed(moved)).toBe(before);
  moved.close();
});

test('a path another row already has is left alone instead of failing the start', () => {
  const from = makeDataDir();
  const to = path.join(root, 'moved-and-attached');
  fs.renameSync(from, to);
  const db = new Database(path.join(to, 'tbge.db'));
  db.query(
    `INSERT INTO media (library_id, source, path, filename, type, created_at) VALUES (1, 'folder', ?, 'f', 'image', 0)`,
  ).run(path.join(to, 'uploads', 'x.png'));
  relocateMovedUploads(db, to);
  db.close();
  expect(pathsIn(to).media).toContain(path.join(from, 'uploads', 'x.png'));
  expect(pathsIn(to).cover).toBe(path.join(to, 'covers', '1.webp'));
});

test('a data dir moved earlier without its paths is repaired when it is opened', () => {
  const from = makeDataDir();
  const to = path.join(root, 'moved-by-hand');
  fs.renameSync(from, to);
  const db = new Database(path.join(to, 'tbge.db'));
  relocateMovedUploads(db, to);
  db.close();
  expect(pathsIn(to)).toEqual({
    media: [path.join(to, 'uploads', 'x.png'), '/elsewhere/uploads/y.png'],
    cover: path.join(to, 'covers', '1.webp'),
  });
});
