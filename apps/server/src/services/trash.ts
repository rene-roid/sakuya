import fs from 'node:fs';
import fsp from 'node:fs/promises';
import path from 'node:path';
import type {
  BulkFailure,
  TagCategory,
  TagSource,
  TrashItem,
  TrashPayload,
  TrashRemoveResult,
  TrashRestoreResult,
} from '@sakuya/shared';
import { sqlite } from '../db';
import { DATA_DIR } from '../lib/config';
import { chunkIds, mediaRowsByIds, type MediaRow } from '../lib/mediaByIds';
import { isUnder } from '../lib/paths';
import { removeMediaRows } from './mediaRemoval';
import { sidecarOnDisk } from './sidecar';
import { linkTag, recomputeImplied } from './tagRelations';
import { refreshUsageCounts, upsertTag } from './tagger';
import { thumbPathFor } from './thumbnailer';
import { transcodePathFor } from './transcoder';
import { fileIdOf, unmountedFolder } from './unmounted';
import { spritePathFor } from './videoSprite';

export const TRASH_DIR = path.join(DATA_DIR, 'trash');
export const TRASH_RETENTION_DAYS = 30;
const RETENTION_MS = TRASH_RETENTION_DAYS * 86_400_000;
const PURGE_INTERVAL_MS = 6 * 3_600_000;
const MOVE_CONCURRENCY = 8;

// Thumbnail, sprite and transcode ride along in a subfolder with no media extension, so they can never
// collide with the trashed file's own name.
const DERIVED = '.derived';
const THUMB = 'thumb.webp';
const SPRITE = 'sprite.webp';
const TRANSCODE = 'transcode.mp4';
const SIDECAR = 'sidecar.json';

export class TrashError extends Error {
  constructor(
    readonly status: number,
    message: string,
  ) {
    super(message);
  }
}

type Rename = (from: string, to: string) => Promise<void>;

/** Flush a file, or a folder's own entries, to the disk. Best effort: Windows and some network mounts refuse. */
async function sync(target: string): Promise<void> {
  try {
    const handle = await fsp.open(target, 'r');
    await handle.sync().finally(() => handle.close());
  } catch {}
}

/** Where a copy to `to` is written until it is whole. Hidden, so a scan skips one a crash left behind. */
const partialPath = (to: string) =>
  path.join(path.dirname(to), `.${Bun.hash(path.basename(to)).toString(36)}.sakuya-partial`);

/**
 * rename(), or copy then unlink when the two paths sit on different filesystems (EXDEV), which is
 * the usual case for a library on another drive. The copy keeps the original mtime so a rescan of
 * a restored file doesn't take it for a changed one. It takes its final name once it is whole and on the
 * disk, and only then does the original go.
 */
export async function moveFile(from: string, to: string, rename: Rename = fsp.rename): Promise<void> {
  try {
    await rename(from, to);
    return;
  } catch (err) {
    if ((err as NodeJS.ErrnoException).code !== 'EXDEV') throw err;
  }
  const stat = await fsp.stat(from);
  const partial = partialPath(to);
  try {
    await fsp.copyFile(from, partial);
    await fsp.utimes(partial, stat.atime, stat.mtime);
    await sync(partial);
    if (fs.existsSync(to)) throw new Error(`${to} already exists`);
    await fsp.rename(partial, to);
  } catch (err) {
    await fsp.rm(partial, { force: true });
    throw err;
  }
  await sync(path.dirname(to));
  try {
    await fsp.unlink(from);
  } catch (err) {
    // Gone already: what is at `to` is the only copy left.
    if ((err as NodeJS.ErrnoException).code === 'ENOENT') return;
    await fsp.rm(to, { force: true });
    throw err;
  }
}

/** Whether `copy` holds nothing `original` doesn't: the same bytes, or the first part of them. */
async function isCopyOf(copy: string, original: string): Promise<boolean> {
  const [a, b] = await Promise.all([fsp.open(copy), fsp.open(original)]);
  try {
    const [bufA, bufB] = [Buffer.alloc(1 << 20), Buffer.alloc(1 << 20)];
    for (let at = 0; ; ) {
      const { bytesRead } = await a.read(bufA, 0, bufA.length, at);
      if (!bytesRead) return true;
      const other = await b.read(bufB, 0, bytesRead, at);
      if (other.bytesRead !== bytesRead || bufA.compare(bufB, 0, bytesRead, 0, bytesRead)) return false;
      at += bytesRead;
    }
  } finally {
    await Promise.all([a.close(), b.close()]);
  }
}

async function moveIfPresent(from: string, to: string): Promise<boolean> {
  if (!fs.existsSync(from)) return false;
  await fsp.mkdir(path.dirname(to), { recursive: true });
  return moveFile(from, to).then(
    () => true,
    () => false,
  );
}

interface Snapshot {
  media: Record<string, unknown>;
  libraryName: string | null;
  wasCover: boolean;
  tags: { name: string; category: TagCategory; source: TagSource; confidence: number | null }[];
  vetoes: { name: string; category: TagCategory; createdAt: number }[];
  boards: { boardId: number; addedAt: number }[];
  /** "Not interested" marks. Missing from entries trashed before they were kept. */
  feedback?: { kind: string; at: number }[];
  /** File name of the gallery-dl sidecar that went to the trash with the file. */
  sidecar?: string;
}

function snapshot(id: number): Snapshot {
  const media = sqlite.query('SELECT * FROM media WHERE id = ?').get(id) as Record<string, unknown>;
  const library = sqlite
    .query('SELECT name, thumbnail_media_id AS cover FROM libraries WHERE id = ?')
    .get(media.library_id as number) as { name: string; cover: number | null } | null;
  return {
    media,
    libraryName: library?.name ?? null,
    wasCover: library?.cover === id,
    tags: sqlite
      .query(
        `SELECT t.name, t.category, mt.source, mt.confidence FROM media_tags mt JOIN tags t ON t.id = mt.tag_id
         WHERE mt.media_id = ?`,
      )
      .all(id) as Snapshot['tags'],
    vetoes: sqlite
      .query(
        `SELECT t.name, t.category, v.created_at AS createdAt FROM media_tag_vetoes v JOIN tags t ON t.id = v.tag_id
         WHERE v.media_id = ?`,
      )
      .all(id) as Snapshot['vetoes'],
    boards: sqlite
      .query('SELECT board_id AS boardId, added_at AS addedAt FROM board_media WHERE media_id = ?')
      .all(id) as Snapshot['boards'],
    feedback: sqlite.query('SELECT kind, at FROM media_feedback WHERE media_id = ?').all(id) as Snapshot['feedback'],
  };
}

// Entry folders a delete is still filling or a restore is still emptying. A delete writes its rows
// only once every file has moved, so emptying the trash must not take these for leftovers.
const busy = new Set<string>();

function freshTrashDir(mediaId: number, now: number, claimed: string[]): string {
  for (let n = 0; ; n++) {
    const name = `${now.toString(36)}-${mediaId}${n ? `-${n}` : ''}`;
    try {
      fs.mkdirSync(path.join(TRASH_DIR, name), { recursive: false });
      busy.add(name);
      claimed.push(name);
      return name;
    } catch (err) {
      if ((err as NodeJS.ErrnoException).code !== 'EEXIST') throw err;
    }
  }
}

/** Each file derived from media `id` and where it waits in the trash entry `dir`. */
function derivedFiles(id: number, dir: string): [live: string, trashed: string][] {
  const abs = path.join(TRASH_DIR, dir, DERIVED);
  return [
    [thumbPathFor(id), path.join(abs, THUMB)],
    [spritePathFor(id), path.join(abs, SPRITE)],
    [transcodePathFor(id), path.join(abs, TRANSCODE)],
  ];
}

/** What goes to the trash with a file that is already in the entry `dir`. */
async function trashCompanions(row: Pick<MediaRow, 'id' | 'path'>, dir: string, snap: Snapshot): Promise<void> {
  for (const [live, trashed] of derivedFiles(row.id, dir)) await moveIfPresent(live, trashed);
  const sidecar = sidecarOnDisk(row.path);
  if (sidecar && (await moveIfPresent(sidecar, path.join(TRASH_DIR, dir, DERIVED, SIDECAR)))) {
    snap.sidecar = path.basename(sidecar);
  }
}

interface Trashed {
  row: Pick<MediaRow, 'id' | 'libraryId' | 'filename' | 'type' | 'sizeBytes' | 'path'>;
  dir: string;
  snap: Snapshot;
}

/** Take the rows of `ids` out of the library, and record in the same step the ones whose file is in the trash. */
async function recordTrashed(ids: number[], trashed: Trashed[], at: number): Promise<void> {
  const byId = new Map(trashed.map((entry) => [entry.row.id, entry]));
  const insert = sqlite.prepare(
    `INSERT INTO trash (media_id, library_id, filename, type, size_bytes, original_path, trashed_path, trashed_at, media_json)
     VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)`,
  );
  await removeMediaRows(ids, (part) => {
    for (const id of part) {
      const entry = byId.get(id);
      if (!entry) continue;
      const { row, dir, snap } = entry;
      insert.run(id, row.libraryId, row.filename, row.type, row.sizeBytes, row.path, dir, at, JSON.stringify(snap));
    }
  });
}

export interface TrashOutcome {
  /** Ids whose rows are gone: moved to the trash, or already missing from disk. */
  removed: number[];
  failed: BulkFailure[];
}

/**
 * Why a row's file can't be told to be gone, or null when it can. One on a drive that isn't mounted, or in a
 * folder the server can't read right now, still exists.
 */
function unreachable(row: MediaRow, err: unknown): string | null {
  const { code, message } = err as NodeJS.ErrnoException;
  if (code !== 'ENOENT' && code !== 'ENOTDIR') return message;
  const roots = sqlite.query('SELECT path FROM folders WHERE library_id = ?').all(row.libraryId) as { path: string }[];
  for (const root of roots.filter((r) => isUnder(row.path, r.path))) {
    const away = fs.existsSync(root.path) ? unmountedFolder(row, root.path) : root.path;
    if (away) return `${away} looks like a drive that isn't connected`;
  }
  return null;
}

/**
 * Delete media by moving each file into `<dataDir>/trash/<entry>/` and dropping its rows. A file
 * that is already gone from disk just loses its row, as before. A file that can't be moved (a
 * read-only folder, say) or reached keeps its row and is reported as failed, rather than vanishing from
 * the library while it stays on disk.
 */
export async function trashMedia(rows: MediaRow[], now: number = Date.now()): Promise<TrashOutcome> {
  const claimed: string[] = [];
  try {
    return await moveToTrash([...new Map(rows.map((row) => [row.id, row])).values()], now, claimed);
  } finally {
    for (const dir of claimed) busy.delete(dir);
  }
}

async function moveToTrash(rows: MediaRow[], now: number, claimed: string[]): Promise<TrashOutcome> {
  if (!rows.length) return { removed: [], failed: [] };
  fs.mkdirSync(TRASH_DIR, { recursive: true });
  const snapshots = new Map(rows.map((row) => [row.id, snapshot(row.id)]));
  const moved: Trashed[] = [];
  const gone: number[] = [];
  const failed: BulkFailure[] = [];

  const trashOne = async (row: MediaRow) => {
    try {
      await fsp.access(row.path);
    } catch (err) {
      const reason = unreachable(row, err);
      if (reason) failed.push({ id: row.id, error: `Could not move to trash: ${reason}` });
      else gone.push(row.id);
      return;
    }
    const dir = freshTrashDir(row.id, now, claimed);
    const abs = path.join(TRASH_DIR, dir);
    try {
      await moveFile(row.path, path.join(abs, path.basename(row.path)));
    } catch (err) {
      fs.rmSync(abs, { recursive: true, force: true });
      failed.push({ id: row.id, error: `Could not move to trash: ${(err as Error).message}` });
      return;
    }
    const snap = snapshots.get(row.id)!;
    await trashCompanions(row, dir, snap);
    moved.push({ row, dir, snap });
  };
  // A few at a time: one by one, a 500-item delete spent most of its time waiting on each rename.
  let next = 0;
  await Promise.all(
    Array.from({ length: Math.min(MOVE_CONCURRENCY, rows.length) }, async () => {
      while (next < rows.length) await trashOne(rows[next++]);
    }),
  );

  const ids = [...moved.map((m) => m.row.id), ...gone];
  try {
    await recordTrashed(ids, moved, now);
  } catch (err) {
    for (const { row, dir, snap } of moved) {
      // Steps before the failed one are in the trash for good, with their rows.
      if (sqlite.query('SELECT 1 FROM trash WHERE trashed_path = ?').get(dir)) continue;
      await putBack(row.id, row.path, dir, snap.sidecar).catch((e) =>
        console.error(`[sakuya] could not put ${row.path} back from the trash:`, e),
      );
    }
    throw err;
  }
  return { removed: ids, failed };
}

/** Undo a move into the trash that never got its trash row. */
async function putBack(id: number, original: string, dir: string, sidecar: string | undefined): Promise<void> {
  const abs = path.join(TRASH_DIR, dir);
  await moveFile(path.join(abs, path.basename(original)), original);
  await putDerivedBack(id, original, dir, sidecar);
  fs.rmSync(abs, { recursive: true, force: true });
}

/** Move what rode along in a trash entry back, except where something is already in its place. */
async function putDerivedBack(id: number, original: string, dir: string, sidecar: string | undefined): Promise<void> {
  const files = derivedFiles(id, dir);
  if (sidecar) files.push([path.join(path.dirname(original), sidecar), path.join(TRASH_DIR, dir, DERIVED, SIDECAR)]);
  for (const [live, trashed] of files) if (!fs.existsSync(live)) await moveIfPresent(trashed, live);
}

/**
 * Finish the deletes a killed server had only moved the files for. The rows still say those files are in the
 * library, so the next scan would drop their tags and likes, and "Empty trash" the files. An entry whose
 * file never left the library is cleared away: a copy that was cut short, or what a restore had yet to
 * tidy up.
 */
async function finishDeletes(): Promise<void> {
  const known = new Set(
    (sqlite.query('SELECT trashed_path AS dir FROM trash').all() as { dir: string }[]).map((r) => r.dir),
  );
  const entries = await fsp.readdir(TRASH_DIR).catch(() => [] as string[]);
  // Named by freshTrashDir: <time>-<media id>[-<n>].
  const orphans = entries.filter((dir) => !known.has(dir) && !busy.has(dir) && /^[0-9a-z]+-\d+(-\d+)?$/.test(dir));
  for (const dir of orphans) busy.add(dir);
  let finished = 0;
  for (const dir of orphans) {
    try {
      const [time, id] = dir.split('-');
      const row = mediaRowsByIds([Number(id)]).get(Number(id));
      if (!row) continue;
      const trashed = path.join(TRASH_DIR, dir, path.basename(row.path));
      const sidecar = `${path.basename(row.path)}.json`;
      if (!fs.existsSync(row.path)) {
        if (!fs.existsSync(trashed)) continue;
        const snap = snapshot(row.id);
        await trashCompanions(row, dir, snap);
        if (!snap.sidecar && fs.existsSync(path.join(TRASH_DIR, dir, DERIVED, SIDECAR))) snap.sidecar = sidecar;
        await recordTrashed([row.id], [{ row, dir, snap }], parseInt(time, 36));
        finished++;
      } else if (!fs.existsSync(trashed) || (await isCopyOf(trashed, row.path))) {
        await putDerivedBack(row.id, row.path, dir, sidecar);
        fs.rmSync(path.join(TRASH_DIR, dir), { recursive: true, force: true });
      }
    } catch (err) {
      console.error(`[sakuya] could not finish the interrupted delete in ${dir}:`, err);
    } finally {
      busy.delete(dir);
    }
  }
  if (finished) console.log(`[sakuya] finished deleting ${finished} files a stopped server had only moved to the trash`);
}

interface TrashRow {
  id: number;
  media_id: number;
  library_id: number;
  filename: string;
  type: TrashItem['type'];
  size_bytes: number;
  original_path: string;
  trashed_path: string;
  trashed_at: number;
}

const ROW_COLUMNS = 'id, media_id, library_id, filename, type, size_bytes, original_path, trashed_path, trashed_at';

function trashRow(id: number): TrashRow {
  const row = sqlite.query(`SELECT ${ROW_COLUMNS} FROM trash WHERE id = ?`).get(id) as TrashRow | null;
  if (!row) throw new TrashError(404, 'Not in the trash');
  return row;
}

export function trashedFilePath(row: Pick<TrashRow, 'trashed_path' | 'original_path'>): string {
  return path.join(TRASH_DIR, row.trashed_path, path.basename(row.original_path));
}

export function trashThumbPath(id: number): string | null {
  const row = trashRow(id);
  const thumb = path.join(TRASH_DIR, row.trashed_path, DERIVED, THUMB);
  if (fs.existsSync(thumb)) return thumb;
  const file = trashedFilePath(row);
  return row.type === 'image' && fs.existsSync(file) ? file : null;
}

export function listTrash(): TrashPayload {
  const rows = sqlite
    .query(
      `SELECT ${ROW_COLUMNS.split(', ')
        .map((c) => `t.${c}`)
        .join(', ')}, l.name AS library_name
       FROM trash t LEFT JOIN libraries l ON l.id = t.library_id
       ORDER BY t.trashed_at DESC, t.id DESC`,
    )
    .all() as (TrashRow & { library_name: string | null })[];
  const items: TrashItem[] = rows.map((r) => ({
    id: r.id,
    mediaId: r.media_id,
    libraryId: r.library_id,
    libraryName: r.library_name,
    filename: r.filename,
    type: r.type,
    sizeBytes: r.size_bytes,
    originalPath: r.original_path,
    trashedAt: r.trashed_at,
    expiresAt: r.trashed_at + RETENTION_MS,
  }));
  return {
    items,
    count: items.length,
    totalBytes: items.reduce((sum, item) => sum + item.sizeBytes, 0),
    retentionDays: TRASH_RETENTION_DAYS,
  };
}

/** `photo.jpg` → `photo (restored).jpg`, `photo (restored 2).jpg`, … the first name free on disk and in the index. */
function freePath(original: string): string {
  const taken = (p: string) => fs.existsSync(p) || !!sqlite.query('SELECT 1 FROM media WHERE path = ?').get(p);
  if (!taken(original)) return original;
  const ext = path.extname(original);
  const stem = original.slice(0, original.length - ext.length);
  for (let n = 1; ; n++) {
    const candidate = `${stem} (restored${n > 1 ? ` ${n}` : ''})${ext}`;
    if (!taken(candidate)) return candidate;
  }
}

/** `photo.png.json` → `photo (restored).png.json` when `photo.png` came back as `photo (restored).png`. */
function renamedSidecar(name: string, original: string, target: string): string {
  const stem = (p: string) => path.basename(p, path.extname(p));
  for (const [from, to] of [
    [path.basename(original), path.basename(target)],
    [stem(original), stem(target)],
  ]) {
    if (name.startsWith(from)) return to + name.slice(from.length);
  }
  return name;
}

/**
 * Put a trashed file back at its original path and re-insert its media row under the same id, so
 * its thumbnail, transcode, tags, like, boards and vetoes all come back with it. Refuses (409) when
 * the library or the original folder is gone; a file now sitting at the original path makes the
 * item come back under a "(restored)" name instead.
 */
export async function restoreFromTrash(id: number): Promise<TrashRestoreResult> {
  const row = trashRow(id);
  if (busy.has(row.trashed_path)) throw new TrashError(409, 'This item is already being restored');
  busy.add(row.trashed_path);
  try {
    return await restoreEntry(id, row);
  } finally {
    busy.delete(row.trashed_path);
  }
}

const readSnapshot = (id: number) =>
  JSON.parse((sqlite.query('SELECT media_json AS j FROM trash WHERE id = ?').get(id) as { j: string }).j) as Snapshot;

async function restoreEntry(id: number, row: TrashRow): Promise<TrashRestoreResult> {
  const snap = readSnapshot(id);
  if (!sqlite.query('SELECT 1 FROM libraries WHERE id = ?').get(row.library_id)) {
    throw new TrashError(
      409,
      `The library ${snap.libraryName ? `"${snap.libraryName}" ` : ''}this item belonged to no longer exists`,
    );
  }
  const folder = path.dirname(row.original_path);
  if (!fs.existsSync(folder)) throw new TrashError(409, `The folder ${folder} no longer exists`);
  const source = trashedFilePath(row);
  if (!fs.existsSync(source)) throw new TrashError(410, 'The file is missing from the trash folder');

  const target = freePath(row.original_path);
  // Before the move: a server killed right after it finds here where the file went.
  sqlite.query('UPDATE trash SET restoring_to = ? WHERE id = ?').run(target, id);
  await moveFile(source, target);
  return bringBackRow(id, row, snap, target);
}

/**
 * Finish the restores a killed server had only moved the file for. Left alone, the file is indexed as a
 * new one and its likes, tags and boards stay in a trash entry that can no longer be restored.
 */
async function finishRestores(): Promise<void> {
  const cut = sqlite
    .query(
      `SELECT ${ROW_COLUMNS}, restoring_to AS target FROM trash
       WHERE restoring_to IS NOT NULL AND library_id IN (SELECT id FROM libraries)`,
    )
    .all() as (TrashRow & { target: string })[];
  let finished = 0;
  for (const { target, ...row } of cut) {
    const source = trashedFilePath(row);
    if (busy.has(row.trashed_path)) continue;
    if (!fs.existsSync(target)) {
      fs.rmSync(partialPath(target), { force: true });
      continue;
    }
    if (sqlite.query('SELECT 1 FROM media WHERE path = ?').get(target)) continue;
    busy.add(row.trashed_path);
    try {
      if (fs.existsSync(source)) {
        // Copied to another drive, and killed before the one in the trash was deleted.
        if (fs.statSync(source).size !== fs.statSync(target).size || !(await isCopyOf(source, target))) continue;
        fs.rmSync(source);
      }
      await bringBackRow(row.id, row, readSnapshot(row.id), target);
      finished++;
    } catch (err) {
      console.error(`[sakuya] could not finish restoring ${target}:`, err);
    } finally {
      busy.delete(row.trashed_path);
    }
  }
  if (finished) console.log(`[sakuya] finished ${finished} restores from the trash that were cut short`);
}

let finishing: Promise<void> | null = null;

/**
 * Finish the deletes and restores a killed server left halfway. At boot, and before each scan: the drive a
 * file was on may only be back by then, and a scan must not get to those files first.
 */
export function finishInterrupted(): Promise<void> {
  finishing ??= finishRestores()
    .then(finishDeletes)
    .finally(() => (finishing = null));
  return finishing;
}

/** The second half of a restore: the file is back at `target`, and now its rows and derived files follow. */
async function bringBackRow(id: number, row: TrashRow, snap: Snapshot, target: string): Promise<TrashRestoreResult> {
  const idFree = !sqlite.query('SELECT 1 FROM media WHERE id = ?').get(row.media_id);
  const derived = path.join(TRASH_DIR, row.trashed_path, DERIVED);
  let mediaId = row.media_id;
  const touchedTags: number[] = [];
  try {
    sqlite.transaction(() => {
      const live = new Set((sqlite.query('PRAGMA table_info(media)').all() as { name: string }[]).map((c) => c.name));
      const values: Record<string, unknown> = {
        ...snap.media,
        path: target,
        filename: path.basename(target),
        file_id: snap.media.source === 'folder' ? fileIdOf(target, fs.statSync(target)) : null,
      };
      if (!idFree) delete values.id;
      const columns = Object.keys(values).filter((c) => live.has(c));
      const inserted = sqlite
        .query(`INSERT INTO media (${columns.join(', ')}) VALUES (${columns.map(() => '?').join(', ')}) RETURNING id`)
        .get(...(columns.map((c) => values[c]) as never[])) as { id: number };
      mediaId = inserted.id;

      // Through upsertTag and linkTag, like every other write: a tag merged away while the item sat in
      // the trash comes back as what it was merged into, and implied tags follow today's implications.
      const veto = sqlite.prepare(
        'INSERT OR IGNORE INTO media_tag_vetoes (media_id, tag_id, created_at) VALUES (?, ?, ?)',
      );
      for (const v of snap.vetoes) veto.run(mediaId, upsertTag(v.name, v.category), v.createdAt);
      for (const tag of snap.tags) {
        if (tag.source === 'implied') continue;
        const tid = upsertTag(tag.name, tag.category);
        linkTag(mediaId, tid, tag.source, tag.confidence);
        touchedTags.push(tid);
      }
      touchedTags.push(...recomputeImplied([mediaId], true));
      const feedback = sqlite.prepare('INSERT OR IGNORE INTO media_feedback (media_id, kind, at) VALUES (?, ?, ?)');
      for (const f of snap.feedback ?? []) feedback.run(mediaId, f.kind, f.at);
      const board = sqlite.prepare(
        `INSERT OR IGNORE INTO board_media (board_id, media_id, added_at)
         SELECT id, ?, ? FROM boards WHERE id = ?`,
      );
      for (const b of snap.boards) board.run(mediaId, b.addedAt, b.boardId);
      if (snap.wasCover) {
        sqlite
          .query('UPDATE libraries SET thumbnail_media_id = ? WHERE id = ? AND thumbnail_media_id IS NULL')
          .run(mediaId, row.library_id);
      }
      sqlite.query('DELETE FROM trash WHERE id = ?').run(id);
    })();
  } catch (err) {
    await moveFile(target, trashedFilePath(row)).catch(() => {});
    throw err;
  }

  // Derived files are named by media id, so they only fit back when the id was reused.
  const thumbBack = idFree && (await moveIfPresent(path.join(derived, THUMB), thumbPathFor(mediaId)));
  const transcodeBack = idFree && (await moveIfPresent(path.join(derived, TRANSCODE), transcodePathFor(mediaId)));
  const spriteBack = idFree && (await moveIfPresent(path.join(derived, SPRITE), spritePathFor(mediaId)));
  if (snap.sidecar) {
    const sidecar = path.join(path.dirname(target), renamedSidecar(snap.sidecar, row.original_path, target));
    if (!fs.existsSync(sidecar)) await moveIfPresent(path.join(derived, SIDECAR), sidecar);
  }
  sqlite
    .query(
      `UPDATE media SET thumbnail_path = ?, transcoded_at = CASE WHEN ? THEN transcoded_at ELSE NULL END,
         sprite_frames = CASE WHEN ? THEN sprite_frames ELSE NULL END,
         sprite_at = CASE WHEN ? THEN sprite_at ELSE NULL END
       WHERE id = ?`,
    )
    .run(thumbBack ? thumbPathFor(mediaId) : null, transcodeBack ? 1 : 0, spriteBack ? 1 : 0, spriteBack ? 1 : 0, mediaId);
  fs.rmSync(path.join(TRASH_DIR, row.trashed_path), { recursive: true, force: true });
  refreshUsageCounts(touchedTags);
  return { ok: true, mediaId, path: target, renamed: target !== row.original_path };
}

function removeEntries(all: Pick<TrashRow, 'id' | 'trashed_path' | 'size_bytes'>[]): TrashRemoveResult {
  const rows = all.filter((r) => !busy.has(r.trashed_path));
  for (const part of chunkIds(rows.map((r) => r.id))) {
    sqlite.query(`DELETE FROM trash WHERE id IN (${part.map(() => '?').join(',')})`).run(...part);
  }
  for (const r of rows) fs.rmSync(path.join(TRASH_DIR, r.trashed_path), { recursive: true, force: true });
  return { ok: true, removed: rows.length, freedBytes: rows.reduce((sum, r) => sum + r.size_bytes, 0) };
}

export function deleteFromTrash(id: number): TrashRemoveResult {
  return removeEntries([trashRow(id)]);
}

/** Delete everything in the trash, including folders no row points at (left by a crash or a restored backup). */
export function emptyTrash(): TrashRemoveResult {
  const result = removeEntries(sqlite.query('SELECT id, trashed_path, size_bytes FROM trash').all() as TrashRow[]);
  if (fs.existsSync(TRASH_DIR)) {
    for (const entry of fs.readdirSync(TRASH_DIR)) {
      if (!busy.has(entry)) fs.rmSync(path.join(TRASH_DIR, entry), { recursive: true, force: true });
    }
  }
  return result;
}

/** Delete entries trashed more than 30 days before `now`. */
export function purgeTrash(now: number = Date.now()): TrashRemoveResult {
  return removeEntries(
    sqlite
      .query('SELECT id, trashed_path, size_bytes FROM trash WHERE trashed_at < ?')
      .all(now - RETENTION_MS) as TrashRow[],
  );
}

/**
 * Purge on boot and every six hours. The cleanup job purges too, but its schedule is off by
 * default, and a trash that never empties is a disk that slowly fills.
 */
export function startTrashPurge(): void {
  const run = () => {
    try {
      const { removed } = purgeTrash();
      if (removed) console.log(`[sakuya] purged ${removed} trash items older than ${TRASH_RETENTION_DAYS} days`);
    } catch (err) {
      console.error('[sakuya] trash purge failed', err);
    }
  };
  run();
  setInterval(run, PURGE_INTERVAL_MS).unref();
}
