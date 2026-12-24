import fs from 'node:fs';
import path from 'node:path';
import { Database } from 'bun:sqlite';

/**
 * Columns holding an absolute path that can point inside the data dir. Folders come before media: the
 * trigger that keeps the search index looks up the folder a file's new path is in.
 */
const PATH_COLUMNS: [table: string, column: string][] = [
  ['folders', 'path'],
  ['media', 'path'],
  ['libraries', 'custom_image_path'],
  ['download_cookies', 'stored_path'],
  ['download_batches', 'folder_path'],
  ['download_files', 'path'],
  ['trash', 'original_path'],
  ['trash', 'restoring_to'],
];

/**
 * Point every stored path under `from` at the same place under `to`. Returns how many changed. A path
 * another row already has is left alone: this runs at boot, where failing would keep Sakuya from starting.
 */
export function relocatePaths(db: Database, from: string, to: string): number {
  const prefix = path.resolve(from) + path.sep;
  let changed = 0;
  db.transaction(() => {
    for (const [table, column] of PATH_COLUMNS) {
      changed += db
        .query(`UPDATE OR IGNORE ${table} SET ${column} = ?1 || substr(${column}, length(?2) + 1)
                WHERE substr(${column}, 1, length(?2)) = ?2 RETURNING 1`)
        .all(path.resolve(to) + path.sep, prefix).length;
    }
  })();
  return changed;
}

/**
 * Repair a library whose data dir was moved without its stored paths: by the in-app move before it
 * rewrote them, or by hand. The old data dir is read off an upload that is missing where the row
 * says and present in this data dir's uploads folder.
 */
export function relocateMovedUploads(db: Database, dataDir: string): void {
  const uploads = path.join(path.resolve(dataDir), 'uploads');
  const rows = db.query(`SELECT path FROM media WHERE source = 'upload'`).all() as { path: string }[];
  const checked = new Set<string>();
  for (const row of rows) {
    const dir = path.dirname(row.path);
    if (dir === uploads || path.basename(dir) !== 'uploads' || checked.has(dir)) continue;
    if (fs.existsSync(row.path) || !fs.existsSync(path.join(uploads, path.basename(row.path)))) continue;
    checked.add(dir);
    const changed = relocatePaths(db, path.dirname(dir), dataDir);
    console.log(`[sakuya] the data folder moved from ${path.dirname(dir)}: updated ${changed} stored paths`);
  }
}

/** Move everything in `from` into `to` by renames, the database last. Both are on one filesystem. */
function moveInto(from: string, to: string): void {
  if (!fs.existsSync(to)) return fs.renameSync(from, to);
  const entries = fs.readdirSync(from, { withFileTypes: true });
  for (const entry of entries.sort((a, b) => Number(a.name === 'tbge.db') - Number(b.name === 'tbge.db'))) {
    const [src, dst] = [path.join(from, entry.name), path.join(to, entry.name)];
    if (entry.isDirectory()) moveInto(src, dst);
    else fs.renameSync(src, dst);
  }
  fs.rmSync(from, { recursive: true, force: true });
}

const stagingFor = (dir: string) => `${path.resolve(dir)}.partial`;
const movedAside = (dir: string) => `${path.resolve(dir)}.moved`;

/** Delete what a data dir move that was cut short left next to `dirs`: an unfinished copy, or an old original. */
export function clearMoveLeftovers(dirs: string[]): void {
  for (const dir of dirs) {
    for (const leftover of [stagingFor(dir), movedAside(dir)]) {
      try {
        fs.rmSync(leftover, { recursive: true, force: true });
      } catch (err) {
        console.warn(`[sakuya] could not delete ${leftover}, which is no longer used: ${(err as Error).message}`);
      }
    }
  }
}

/**
 * Copy a whole data dir to a new location, then delete the original. The caller must checkpoint and
 * close the SQLite handle first, otherwise the copied DB can land mid-transaction.
 *
 * Copy-then-delete rather than rename: home and the repo often sit on different filesystems, where
 * rename() fails outright. The copy is built next to the target and moved into place once complete,
 * because the target's existence alone decides which data dir the next start uses (resolveDataDir). For
 * the same reason the original is renamed out of the way before it is deleted: half of it left in the home
 * folder would be opened as an empty library.
 */
export function migrateDataDir(from: string, to: string): void {
  if (path.resolve(from) === path.resolve(to)) throw new Error('Source and target are the same folder');
  if (fs.existsSync(path.join(to, 'tbge.db'))) throw new Error(`${to} already holds a Sakuya database`);

  const staging = stagingFor(to);
  fs.rmSync(staging, { recursive: true, force: true });
  try {
    fs.mkdirSync(staging, { recursive: true });
    fs.cpSync(from, staging, { recursive: true });

    const src = path.join(from, 'tbge.db');
    if (fs.existsSync(src)) {
      const copy = path.join(staging, 'tbge.db');
      if (!fs.existsSync(copy) || fs.statSync(copy).size !== fs.statSync(src).size) {
        throw new Error('Copy verification failed — the original folder was left untouched');
      }
      const db = new Database(copy);
      try {
        relocatePaths(db, from, to);
        db.exec('PRAGMA wal_checkpoint(TRUNCATE)');
      } finally {
        db.close();
      }
    }
    moveInto(staging, to);
  } catch (err) {
    fs.rmSync(staging, { recursive: true, force: true });
    throw err;
  }

  const aside = movedAside(from);
  fs.rmSync(aside, { recursive: true, force: true });
  fs.renameSync(from, aside);
  clearMoveLeftovers([from]);
}
