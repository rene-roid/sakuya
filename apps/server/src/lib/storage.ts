import { spawnSync } from 'node:child_process';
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

/** Move the log of a database that is no longer there out of SQLite's sight. Kept, in case it is wanted after all. */
function setLogAside(dbFile: string): boolean {
  if (!fs.existsSync(`${dbFile}-wal`)) return false;
  fs.renameSync(`${dbFile}-wal`, `${dbFile}-wal.replaced`);
  fs.rmSync(`${dbFile}-shm`, { force: true });
  return true;
}

/**
 * Restoring a backup is copying it over the database. After a crash or a kill the log of the old
 * database is still next to it, and SQLite would write that into the backup: the changes come back, or
 * the file ends up corrupt. Two things tell that log apart. A backup, written by `VACUUM INTO`, is not in
 * WAL mode (1 in the header), and the database in use is (2) from its first checkpoint on. And the backup
 * was put there after the last write to the log. Call before opening the database.
 */
export function dropForeignLog(dbPath: string): void {
  if (!fs.existsSync(dbPath)) return;
  const dbFile = fs.realpathSync(dbPath); // SQLite keeps the log next to the file a link points to
  const log = fs.statSync(`${dbFile}-wal`, { throwIfNoEntry: false });
  if (!log || fs.statSync(dbFile).ctimeMs < log.ctimeMs) return;
  const header = Buffer.alloc(20);
  const fd = fs.openSync(dbFile, 'r');
  try {
    if (fs.readSync(fd, header, 0, 20, 0) < 20 || header[18] !== 1) return;
  } finally {
    fs.closeSync(fd);
  }
  try {
    setLogAside(dbFile);
  } catch (err) {
    throw new Error(
      `${dbFile} is a restored backup, but ${dbFile}-wal still holds changes of the database it replaced ` +
        `and can't be moved away (${(err as Error).message}). Delete that file, then start again`,
      { cause: err },
    );
  }
  console.log(`Found a restored backup. The last changes of the database it replaced are now in ${dbFile}-wal.replaced`);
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

/** In every folder a move may delete. Without it, one of those names is somebody else's folder. */
const MARKER = '.sakuya-move';
const mark = (dir: string) => fs.writeFileSync(path.join(dir, MARKER), '');

function discard(dir: string): void {
  if (!fs.lstatSync(dir).isSymbolicLink()) {
    for (const name of fs.readdirSync(dir)) {
      if (name !== MARKER) fs.rmSync(path.join(dir, name), { recursive: true, force: true });
    }
  }
  // Last, so that one cut short here is still known to be ours at the next start.
  fs.rmSync(path.join(dir, MARKER), { force: true });
  fs.rmSync(dir, { recursive: true, force: true });
}

/** Delete what a data dir move that was cut short left next to `dirs`: an unfinished copy, or an old original. */
export function clearMoveLeftovers(dirs: string[]): void {
  for (const leftover of dirs.flatMap((dir) => [stagingFor(dir), movedAside(dir)])) {
    if (!fs.existsSync(path.join(leftover, MARKER))) continue;
    try {
      discard(leftover);
    } catch (err) {
      console.warn(`[sakuya] could not delete ${leftover}, which is no longer used: ${(err as Error).message}`);
    }
  }
}

/** Put the finished copy in the place of `to`, never leaving there a folder without its database. */
function takePlace(staging: string, to: string): void {
  const aside = movedAside(to);
  if (!fs.existsSync(to)) {
    fs.renameSync(staging, to);
  } else {
    fs.cpSync(to, staging, { recursive: true, force: false });
    try {
      fs.renameSync(to, aside);
    } catch {
      return moveInto(staging, to); // the folder itself can't be renamed: a mount point, or in use on Windows
    }
    fs.renameSync(staging, to);
    mark(aside);
    clearMoveLeftovers([to]);
  }
  fs.rmSync(path.join(to, MARKER), { force: true });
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

  clearMoveLeftovers([from, to]);
  setLogAside(path.join(to, 'tbge.db')); // the database it belonged to is not there: see above
  const [staging, aside] = [stagingFor(to), movedAside(from)];
  const inTheWay = [staging, aside, ...(fs.existsSync(to) ? [movedAside(to)] : [])].find((dir) => fs.existsSync(dir));
  if (inTheWay) throw new Error(`${inTheWay} already exists. Rename or delete it, then try again`);

  fs.mkdirSync(staging, { recursive: true });
  mark(staging);
  try {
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
    // Best effort, for a power cut right after the original is gone: Windows has no such command.
    spawnSync('sync', ['-f', staging], { stdio: 'ignore' });
    takePlace(staging, to);
  } catch (err) {
    clearMoveLeftovers([to]);
    throw err;
  }

  mark(from);
  fs.renameSync(from, aside);
  clearMoveLeftovers([from]);
}
