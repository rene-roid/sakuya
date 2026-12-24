import fs from 'node:fs';
import path from 'node:path';
import readline from 'node:readline';
import { EventEmitter } from 'node:events';
import { spawn, type ChildProcess } from 'node:child_process';
import { eq, and, gt, inArray } from 'drizzle-orm';
import { db, schema } from '../db';
import { downloaderConcurrency, getSetting } from '../lib/settings';
import { detectGalleryDl } from './galleryDl';
import { enqueueScanJob } from './scanner';
import { trashMedia } from './trash';
import { sidecarOnDisk } from './sidecar';
import { chunkIds } from '../lib/mediaByIds';
import { parseShellArgs } from '../lib/shellArgs';
import { isUnder } from '../lib/paths';
import { FFMPEG_PATH, track } from '../lib/run';
import type { BulkFailure, DownloadBatchWithItems, DownloadLogLine } from '@sakuya/shared';

// Directory holding the bundled ffmpeg binary, prepended to the gallery-dl subprocess's
// PATH so its "--ugoira gif" postprocessor (which shells out to "ffmpeg") can find it
// even when no system ffmpeg is installed.
const ffmpegDir = path.isAbsolute(FFMPEG_PATH) ? path.dirname(FFMPEG_PATH) : null;

export const downloaderEvents = new EventEmitter();
downloaderEvents.setMaxListeners(100);

interface RunningEntry {
  child: ChildProcess;
  killIntent: 'pause' | 'skip' | null;
}

const queue: number[] = [];
const runningProcs = new Map<number, RunningEntry>();
let running = 0;

function getItem(id: number) {
  return db.select().from(schema.downloadItems).where(eq(schema.downloadItems.id, id)).get();
}

function getItemOrThrow(id: number) {
  const item = getItem(id);
  if (!item) throw Object.assign(new Error('Item not found'), { status: 404 });
  return item;
}

function removeFromQueue(id: number) {
  const idx = queue.indexOf(id);
  if (idx !== -1) queue.splice(idx, 1);
}

function broadcastItem(id: number) {
  const row = getItem(id);
  if (row) downloaderEvents.emit('item', row);
}

function patchItem(id: number, patch: Partial<typeof schema.downloadItems.$inferInsert>) {
  db.update(schema.downloadItems)
    .set({ ...patch, updatedAt: Date.now() })
    .where(eq(schema.downloadItems.id, id))
    .run();
  broadcastItem(id);
}

function appendLog(itemId: number, line: string) {
  const log: DownloadLogLine = db
    .insert(schema.downloadLogs)
    .values({ itemId, line, createdAt: Date.now() })
    .returning()
    .get();
  downloaderEvents.emit('log', log);
}

function handleStdoutLine(itemId: number, folderPath: string, rawLine: string) {
  const line = rawLine.replace(/\r$/, '');
  if (!line.trim()) return;
  appendLog(itemId, line);
  const resolved = path.isAbsolute(line) ? path.normalize(line) : path.resolve(folderPath, line);
  if (!isUnder(resolved, path.resolve(folderPath))) return;
  try {
    if (!fs.statSync(resolved).isFile()) return;
  } catch {
    return;
  }
  // A redo writes over files the item already lists.
  const listed = and(eq(schema.downloadFiles.itemId, itemId), eq(schema.downloadFiles.path, resolved));
  if (db.select().from(schema.downloadFiles).where(listed).get()) return;
  db.insert(schema.downloadFiles).values({ itemId, path: resolved }).run();
  const row = getItem(itemId);
  if (row) patchItem(itemId, { filesDownloaded: row.filesDownloaded + 1 });
}

function maybeCompleteBatch(batchId: number) {
  const batch = db.select().from(schema.downloadBatches).where(eq(schema.downloadBatches.id, batchId)).get();
  if (!batch) return;
  const items = db.select().from(schema.downloadItems).where(eq(schema.downloadItems.batchId, batchId)).all();
  if (items.length === 0) return;
  const allTerminal = items.every((i) => i.status === 'done' || i.status === 'error' || i.status === 'skipped');
  if (!allTerminal) return;
  // This runs from a child process's 'close' handler, where a throw is an uncaught exception that
  // takes the whole server down — and enqueueScanJob throws if the library was deleted while the
  // batch was still downloading into it.
  try {
    enqueueScanJob(batch.libraryId);
  } catch (err) {
    console.error(`[downloader] post-batch scan for library ${batch.libraryId} failed:`, err);
  }
}

function removeEmptyDirsUpTo(startDir: string, stopAt: string) {
  const stopResolved = path.resolve(stopAt);
  let dir = path.resolve(startDir);
  while (dir !== stopResolved && isUnder(dir, stopResolved)) {
    try {
      if (fs.readdirSync(dir).length > 0) break;
      fs.rmdirSync(dir);
      dir = path.dirname(dir);
    } catch {
      break;
    }
  }
}

function pump() {
  const concurrency = downloaderConcurrency();
  while (running < concurrency && queue.length > 0) {
    const itemId = queue.shift()!;
    running++;
    runOne(itemId)
      .catch((err: Error) => {
        // spawn() itself throws for an argument the system refuses, such as a pasted data: URL.
        console.error(`[downloader] item ${itemId} could not start:`, err);
        const item = getItem(itemId);
        if (!item) return;
        patchItem(itemId, { status: 'error', pid: null, errorMessage: err.message });
        maybeCompleteBatch(item.batchId);
      })
      .finally(() => {
        running--;
        pump();
      });
  }
}

/** The located binary per configured path, so a batch doesn't spawn `gallery-dl --version` per item. */
let located: { setting: string | null; path: Promise<string | null> } | null = null;

function locateGalleryDl(): Promise<string | null> {
  const setting = getSetting('gallery_dl_path');
  if (located?.setting === setting) return located.path;
  const lookup = detectGalleryDl().then((status) => status.path);
  located = { setting, path: lookup };
  // A miss isn't remembered, so installing gallery-dl is picked up by the next item.
  void lookup.then((found) => {
    if (!found && located?.path === lookup) located = null;
  });
  return lookup;
}

async function runOne(itemId: number): Promise<void> {
  const item = getItem(itemId);
  if (!item || item.status !== 'queued') return;
  const batch = db.select().from(schema.downloadBatches).where(eq(schema.downloadBatches.id, item.batchId)).get();
  if (!batch) return;

  const galleryDlPath = await locateGalleryDl();
  // Paused, skipped or removed while gallery-dl was being located.
  if (getItem(itemId)?.status !== 'queued') return;
  if (!galleryDlPath) {
    patchItem(itemId, { status: 'error', errorMessage: 'gallery-dl is not installed' });
    maybeCompleteBatch(item.batchId);
    return;
  }

  let cookiePath: string | null = null;
  if (batch.cookieFileId) {
    const cookie = db
      .select()
      .from(schema.downloadCookies)
      .where(eq(schema.downloadCookies.id, batch.cookieFileId))
      .get();
    cookiePath = cookie?.storedPath ?? null;
  }
  const extraArgs = batch.extraArgs ? parseShellArgs(batch.extraArgs) : [];
  const args = [
    item.url,
    '-d', batch.folderPath,
    ...(cookiePath ? ['--cookies', cookiePath] : []),
    '--ugoira', 'gif',
    // A <file>.json sidecar per download: the scan reads the site's tags, artist and post URL from it.
    '--write-metadata',
    ...extraArgs,
  ];

  patchItem(itemId, { status: 'running' });

  await new Promise<void>((resolve) => {
    const env = ffmpegDir ? { ...process.env, PATH: `${ffmpegDir}${path.delimiter}${process.env.PATH ?? ''}` } : process.env;
    const child = track(spawn(galleryDlPath, args, { cwd: batch.folderPath, stdio: ['ignore', 'pipe', 'pipe'], env }));
    const entry: RunningEntry = { child, killIntent: null };
    runningProcs.set(itemId, entry);
    patchItem(itemId, { pid: child.pid ?? null });

    let lastStderrLine = '';

    // readline flushes a final unterminated line when the stream ends, which is before 'close'.
    if (child.stdout) {
      readline.createInterface({ input: child.stdout }).on('line', (line) => handleStdoutLine(itemId, batch.folderPath, line));
    }
    if (child.stderr) {
      readline.createInterface({ input: child.stderr }).on('line', (line) => {
        if (!line.trim()) return;
        lastStderrLine = line.trim();
        appendLog(itemId, line);
      });
    }
    child.on('error', (err) => {
      lastStderrLine = err.message;
    });
    child.on('close', (code) => {
      // A paused process can close after the item was resumed: the item belongs to the new one now.
      const current = runningProcs.get(itemId);
      if (current && current !== entry) return resolve();
      runningProcs.delete(itemId);
      const { killIntent } = entry;

      let terminal = false;
      if (killIntent === 'pause') {
        // status already set to 'paused' by pauseItem(); leave as-is.
      } else if (killIntent === 'skip') {
        terminal = true; // status already set to 'skipped' by skipItem()/removeItem().
      } else if (code === 0) {
        patchItem(itemId, { status: 'done', pid: null });
        terminal = true;
      } else {
        patchItem(itemId, { status: 'error', pid: null, errorMessage: lastStderrLine || `exited with code ${code}` });
        terminal = true;
      }
      if (killIntent) patchItem(itemId, { pid: null });
      if (terminal) maybeCompleteBatch(item.batchId);
      resolve();
    });
  });
}

export function enqueueBatch(opts: {
  libraryId: number;
  folderPath: string;
  urls: string[];
  extraArgs?: string | null;
  cookieFileId?: number | null;
}): DownloadBatchWithItems {
  const now = Date.now();
  const batchRow = db
    .insert(schema.downloadBatches)
    .values({
      libraryId: opts.libraryId,
      folderPath: opts.folderPath,
      extraArgs: opts.extraArgs ?? null,
      cookieFileId: opts.cookieFileId ?? null,
      createdAt: now,
    })
    .returning()
    .get();

  const itemRows = opts.urls.map((url) =>
    db
      .insert(schema.downloadItems)
      .values({ batchId: batchRow.id, url, status: 'queued', createdAt: now, updatedAt: now })
      .returning()
      .get(),
  );
  for (const row of itemRows) queue.push(row.id);
  queueMicrotask(pump);

  const batch: DownloadBatchWithItems = { ...batchRow, items: itemRows };
  downloaderEvents.emit('batch', batch);
  return batch;
}

export function listBatches(): DownloadBatchWithItems[] {
  const batches: DownloadBatchWithItems[] = db
    .select()
    .from(schema.downloadBatches)
    .all()
    .sort((a, b) => b.createdAt - a.createdAt)
    .map((b) => ({ ...b, items: [] }));
  const byId = new Map(batches.map((b) => [b.id, b]));
  for (const item of db.select().from(schema.downloadItems).orderBy(schema.downloadItems.id).all()) {
    byId.get(item.batchId)?.items.push(item);
  }
  return batches;
}

export function listItemLogs(itemId: number, afterId = 0): DownloadLogLine[] {
  return db
    .select()
    .from(schema.downloadLogs)
    .where(and(eq(schema.downloadLogs.itemId, itemId), gt(schema.downloadLogs.id, afterId)))
    .all();
}

export function pauseItem(id: number): void {
  const item = getItemOrThrow(id);
  if (item.status === 'queued') {
    removeFromQueue(id);
    patchItem(id, { status: 'paused' });
    return;
  }
  if (item.status === 'running') {
    const entry = runningProcs.get(id);
    if (entry) {
      entry.killIntent = 'pause';
      patchItem(id, { status: 'paused' });
      entry.child.kill();
    }
  }
}

export function resumeItem(id: number): void {
  const item = getItemOrThrow(id);
  if (item.status !== 'paused' && item.status !== 'error' && item.status !== 'skipped') return;
  patchItem(id, { status: 'queued', errorMessage: null });
  queue.push(id);
  pump();
}

export function redoItem(id: number): void {
  const item = getItemOrThrow(id);
  if (item.status === 'running' || item.status === 'queued') return;
  // The file list stays: gallery-dl skips what is already on disk, and removing the item with its
  // files has to find them.
  patchItem(id, { status: 'queued', errorMessage: null });
  queue.push(id);
  pump();
}

export function skipItem(id: number): void {
  const item = getItemOrThrow(id);
  if (item.status === 'queued') {
    removeFromQueue(id);
    patchItem(id, { status: 'skipped' });
    maybeCompleteBatch(item.batchId);
    return;
  }
  if (item.status === 'running') {
    const entry = runningProcs.get(id);
    if (entry) {
      entry.killIntent = 'skip';
      patchItem(id, { status: 'skipped' });
      entry.child.kill();
    }
    return;
  }
  patchItem(id, { status: 'skipped' });
  maybeCompleteBatch(item.batchId);
}

/** Files moved to the trash, and indexed files that could not be and stay where they are. */
export interface RemoveItemResult {
  deleted: number;
  failed: BulkFailure[];
}

export async function removeItem(id: number, opts: { deleteFiles: boolean }): Promise<RemoveItemResult> {
  const item = getItemOrThrow(id);
  const result: RemoveItemResult = { deleted: 0, failed: [] };

  const entry = runningProcs.get(id);
  if (entry) {
    entry.killIntent = 'skip';
    entry.child.kill();
    runningProcs.delete(id);
  }
  removeFromQueue(id);

  if (opts.deleteFiles) {
    const batch = db.select().from(schema.downloadBatches).where(eq(schema.downloadBatches.id, item.batchId)).get();
    const files = db.select().from(schema.downloadFiles).where(eq(schema.downloadFiles.itemId, id)).all();
    // The batch-completion scan already indexed most of these into `media`; those go to the trash
    // like any other delete. They're found by path rather than by a rescan: a rescan that finds
    // the folder empty keeps its rows, taking it for an unmounted drive (see pruneMissing), and
    // deleting a whole batch empties the folder.
    const indexed: (typeof schema.media.$inferSelect)[] = [];
    for (const part of chunkIds(files.map((f) => f.path))) {
      indexed.push(...db.select().from(schema.media).where(inArray(schema.media.path, part)).all());
    }
    const { removed, failed } = await trashMedia(indexed);
    result.deleted = removed.length;
    result.failed = failed;
    const kept = new Set(failed.map((f) => f.id));
    const byPath = new Map(indexed.map((m) => [m.path, m.id]));
    // A folder a file went to the trash from stays, even empty, so restoring it has somewhere to go.
    const trashedFrom = new Set<string>();
    const parentDirs = new Set<string>();
    for (const f of files) {
      const mediaId = byPath.get(f.path);
      if (mediaId !== undefined && kept.has(mediaId)) continue;
      if (mediaId === undefined) fs.rmSync(f.path, { force: true });
      else trashedFrom.add(path.dirname(f.path));
      // trashMedia took the sidecars of the files it moved; what is left belongs to the others.
      const sidecar = sidecarOnDisk(f.path);
      if (sidecar) fs.rmSync(sidecar, { force: true });
      parentDirs.add(path.dirname(f.path));
    }
    if (batch) {
      for (const dir of parentDirs) if (!trashedFrom.has(dir)) removeEmptyDirsUpTo(dir, batch.folderPath);
    }
  }

  db.delete(schema.downloadFiles).where(eq(schema.downloadFiles.itemId, id)).run();
  db.delete(schema.downloadLogs).where(eq(schema.downloadLogs.itemId, id)).run();
  db.delete(schema.downloadItems).where(eq(schema.downloadItems.id, id)).run();
  downloaderEvents.emit('removed', { id, batchId: item.batchId });
  // The last unfinished item of a batch leaving completes it, so what it did download gets scanned.
  if (item.status === 'queued' || item.status === 'paused' || item.status === 'running') {
    maybeCompleteBatch(item.batchId);
  }
  return result;
}

/** Walks all registered folders to find the library that owns (or is an ancestor of) `inputPath`. */
export function resolveLibraryForPath(inputPath: string): number | null {
  const resolved = path.resolve(inputPath);
  const owner = db
    .select()
    .from(schema.folders)
    .all()
    .find((f) => isUnder(resolved, path.resolve(f.path)));
  return owner?.libraryId ?? null;
}

/** Requeue items left 'queued' by a server restart (see resetInterrupted in db/index.ts). */
export function resumeDownloads(): void {
  const pending = db
    .select({ id: schema.downloadItems.id })
    .from(schema.downloadItems)
    .where(eq(schema.downloadItems.status, 'queued'))
    .all();
  for (const row of pending) queue.push(row.id);
  pump();
}
