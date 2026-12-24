import path from 'node:path';
import { accessSync } from 'node:fs';
import fs from 'node:fs/promises';
import { createHash } from 'node:crypto';
import sharp, { type Metadata } from 'sharp';
import { eq, and } from 'drizzle-orm';
import { db, sqlite, schema } from '../db';
import { IMAGE_EXTS, VIDEO_EXTS } from '../lib/config';
import { gifsAsVideos } from '../lib/settings';
import { generateThumbnail, imageHash } from './thumbnailer';
import { removeSprite } from './videoSprite';
import { transcodePathFor } from './transcoder';
import { removeMediaRows } from './mediaRemoval';
import { characterCropDirFor } from './characters';
import { isUnder } from '../lib/paths';
import { enqueueJob, eachWithProgress, FILE_WORKERS, type JobHandle } from './jobQueue';
import { dispatchAfterScan } from './jobScheduler';
import { tryConvertUgoiraZip } from './ugoira';
import { phashColumns } from '../lib/phashBands';
import { run, FFPROBE_PATH, LOCAL_ONLY } from '../lib/run';
import { sidecarFor, syncSidecar } from './sidecar';
import { refreshUsageCounts } from './tagger';
import { deviceOf, unmountedFolder } from './unmounted';

interface ProbeResult {
  width: number | null;
  height: number | null;
  durationSeconds: number | null;
  videoCodec?: string | null;
  audioCodec?: string | null;
}

/** The parts of `ffprobe -print_format json -show_format -show_streams` read here. */
interface FfprobeOutput {
  format?: { duration?: string };
  streams?: { codec_type?: string; codec_name?: string; width?: number; height?: number; duration?: string }[];
}

export async function probeVideo(filePath: string): Promise<ProbeResult> {
  const json = await run(FFPROBE_PATH, [...LOCAL_ONLY, '-v', 'error', '-print_format', 'json', '-show_format', '-show_streams', filePath]);
  const data = JSON.parse(json) as FfprobeOutput;
  const streams = data.streams ?? [];
  const video = streams.find((s) => s.codec_type === 'video');
  const audio = streams.find((s) => s.codec_type === 'audio');
  const duration = Number(data.format?.duration ?? video?.duration);
  return {
    width: video?.width ?? null,
    height: video?.height ?? null,
    durationSeconds: Number.isFinite(duration) ? duration : null,
    videoCodec: video?.codec_name ?? null,
    audioCodec: audio?.codec_name ?? null,
  };
}

async function probeImage(filePath: string): Promise<ProbeResult> {
  let meta: Metadata;
  try {
    meta = await sharp(filePath).metadata();
  } catch (err) {
    // sharp has no BMP reader; ffmpeg does. ffprobe also "opens" garbage, but finds no size in it.
    const probe = await probeVideo(filePath).catch(() => null);
    if (!probe?.width) throw err;
    return { ...probe, durationSeconds: null };
  }
  const swap = (meta.orientation ?? 1) >= 5;
  return {
    width: (swap ? meta.height : meta.width) ?? null,
    height: (swap ? meta.width : meta.height) ?? null,
    durationSeconds: null,
  };
}

/** Cheap content fingerprint: size + first 4 MB. Enough to detect changed files on re-scan. */
async function hashFile(filePath: string, size: number): Promise<string> {
  const hash = createHash('sha1');
  hash.update(String(size));
  hash.update(await Bun.file(filePath).slice(0, Math.min(size, 4 * 1024 * 1024)).bytes());
  return hash.digest('hex');
}

export function mediaTypeForExt(ext: string): 'image' | 'video' | null {
  const lower = ext.toLowerCase();
  if (lower === '.gif' && gifsAsVideos()) return 'video';
  if (IMAGE_EXTS.has(lower)) return 'image';
  if (VIDEO_EXTS.has(lower)) return 'video';
  return null;
}

/**
 * `.ts` is both MPEG transport stream and TypeScript, and folders like Wallpaper Engine's workshop
 * are full of the latter. A transport stream is 188-byte packets that each start with 0x47.
 */
export async function isTransportStream(filePath: string): Promise<boolean> {
  const buf = await Bun.file(filePath)
    .slice(0, 189)
    .bytes()
    .catch(() => null);
  return buf?.length === 189 && buf[0] === 0x47 && buf[188] === 0x47;
}

/** Collects media files into `out`, and every .json file into `json` for sidecar lookups. */
async function walk(dir: string, out: string[], json: Set<string>): Promise<void> {
  let entries;
  try {
    entries = await fs.readdir(dir, { withFileTypes: true });
  } catch {
    return;
  }
  for (const entry of entries) {
    if (entry.name.startsWith('.')) continue;
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) {
      await walk(full, out, json);
      continue;
    }
    if (!entry.isFile()) continue;
    const ext = path.extname(entry.name);
    if (ext.toLowerCase() === '.json') {
      json.add(full);
      continue;
    }
    if (ext.toLowerCase() === '.zip') {
      const gif = await tryConvertUgoiraZip(full);
      if (gif) out.push(gif);
      continue;
    }
    if (ext.toLowerCase() === '.ts' && !(await isTransportStream(full))) continue;
    if (mediaTypeForExt(ext)) out.push(full);
  }
}

/**
 * Whether `filePath` still has an owner to index into: an attached folder of the library for a
 * scanned file, the library itself for an upload. A scan or upload can outlive a library delete or
 * folder detach, and would otherwise write rows back for what was just removed.
 */
function ownerExists(filePath: string, libraryId: number, source: 'folder' | 'upload'): boolean {
  if (source === 'upload') {
    return db.select().from(schema.libraries).where(eq(schema.libraries.id, libraryId)).get() !== undefined;
  }
  return db
    .select({ path: schema.folders.path })
    .from(schema.folders)
    .where(eq(schema.folders.libraryId, libraryId))
    .all()
    .some((folder) => isUnder(filePath, folder.path));
}

/** Only a path that doesn't exist is gone. EACCES, EIO or a stale network mount says nothing either way. */
const isGone = (err: unknown) => ['ENOENT', 'ENOTDIR'].includes((err as NodeJS.ErrnoException).code ?? '');

function isMissing(filePath: string): boolean {
  try {
    accessSync(filePath);
    return false;
  } catch (err) {
    return isGone(err);
  }
}

/**
 * The row a new file already has when it was renamed or moved on disk: same library, same content, and
 * nothing left at the old path. Indexing it as new would lose its likes, tags, boards and history to the
 * prune at the end of the scan. A file on a drive that isn't mounted hasn't moved: what turned up is a
 * copy of it.
 */
function movedFrom(libraryId: number, contentHash: string, size: number, type: 'image' | 'video') {
  const twins = db
    .select()
    .from(schema.media)
    .where(
      and(
        eq(schema.media.contentHash, contentHash),
        eq(schema.media.libraryId, libraryId),
        eq(schema.media.sizeBytes, size),
        eq(schema.media.type, type),
        eq(schema.media.source, 'folder'),
      ),
    )
    .all()
    .filter((row) => isMissing(row.path));
  if (!twins.length) return undefined;
  const roots = db.select().from(schema.folders).where(eq(schema.folders.libraryId, libraryId)).all();
  return twins.find((row) => !roots.some((root) => unmountedFolder(row, root.path)));
}

/**
 * Index a single file into `media` (used by both folder scans and uploads).
 * Returns the media id, or null if the file is unchanged since last index.
 */
export async function indexFile(
  filePath: string,
  libraryId: number,
  source: 'folder' | 'upload',
  createdAt = Date.now(),
): Promise<number | null> {
  const type = mediaTypeForExt(path.extname(filePath));
  if (!type) return null;
  let stat;
  try {
    stat = await fs.stat(filePath);
  } catch (err) {
    // Benign race: the file was present when the scan listed the folder but has since been
    // removed/renamed — most commonly by an in-progress download writing into the same
    // folder. Treat it as "nothing to index" instead of a scan error.
    if ((err as NodeJS.ErrnoException).code === 'ENOENT') return null;
    throw err;
  }
  const atPath = db.select().from(schema.media).where(eq(schema.media.path, filePath)).get();
  if (atPath && atPath.mtime === Math.round(stat.mtimeMs) && atPath.sizeBytes === stat.size) {
    return null; // unchanged
  }
  const contentHash = await hashFile(filePath, stat.size);
  const existing = atPath ?? (source === 'folder' ? movedFrom(libraryId, contentHash, stat.size, type) : undefined);
  if (existing && existing.contentHash === contentHash && existing.thumbnailPath) {
    db.update(schema.media)
      .set({
        path: filePath,
        filename: path.basename(filePath),
        mtime: Math.round(stat.mtimeMs),
        sizeBytes: stat.size,
      })
      .where(eq(schema.media.id, existing.id))
      .run();
    return null;
  }

  const probe = type === 'video' ? await probeVideo(filePath) : await probeImage(filePath);
  // Checked after the last await so nothing can be removed between the check and the write.
  if (!ownerExists(filePath, libraryId, source)) return null;
  const now = Date.now();
  const values = {
    libraryId,
    source,
    path: filePath,
    filename: path.basename(filePath),
    type,
    width: probe.width,
    height: probe.height,
    sizeBytes: stat.size,
    durationSeconds: probe.durationSeconds,
    contentHash,
    mtime: Math.round(stat.mtimeMs),
    indexedAt: now,
  };

  let mediaId: number;
  if (existing) {
    // The file's content changed under the same path: its AI tags and any transcode describe the
    // old content, so clear the markers that let the after-scan tag/transcode jobs skip it.
    const contentChanged = existing.contentHash !== contentHash;
    db.update(schema.media)
      .set(contentChanged ? { ...values, taggedAt: null, transcodedAt: null, spriteFrames: null, spriteAt: null } : values)
      .where(eq(schema.media.id, existing.id))
      .run();
    if (contentChanged) {
      // Characters and the search embedding were read off the old picture too. Without these rows the
      // after-scan jobs look at the new one.
      for (const table of ['character_scans', 'character_detections', 'media_embeddings']) {
        sqlite.query(`DELETE FROM ${table} WHERE media_id = ?`).run(existing.id);
      }
      await fs.rm(characterCropDirFor(existing.id), { recursive: true, force: true });
      await fs.rm(transcodePathFor(existing.id), { force: true });
      removeSprite(existing.id);
    }
    mediaId = existing.id;
  } else {
    const row = db.insert(schema.media).values({ ...values, createdAt }).returning().get();
    mediaId = row.id;
  }

  try {
    await generateThumbnail(filePath, mediaId, type, probe.durationSeconds);
  } catch (err) {
    console.error(`thumbnail failed for ${filePath}:`, err);
  }
  if (type === 'image') {
    try {
      const phash = await imageHash(filePath, mediaId);
      db.update(schema.media).set(phashColumns(phash)).where(eq(schema.media.id, mediaId)).run();
    } catch (err) {
      console.error(`perceptual hash failed for ${filePath}:`, err);
    }
  }
  return mediaId;
}

/**
 * Drop rows for files under `rootPath` that no longer exist. `walked` is every file this scan's
 * walk found; those are known to exist, so only the rest cost a filesystem check — a rescan of an
 * unchanged library used to stat every indexed file a second time here.
 *
 * `rootHasFiles` is whether this scan's walk found any media under the root. When it found none
 * and every indexed file there is missing too, the likelier story is an unmounted drive, a
 * missing Docker volume or a server started with different paths, not a user who deleted a whole
 * folder. Pruning then would erase every item's tags, likes and watch history with nothing to
 * restore them from, so those rows are withheld and the folder is flagged instead. A folder that
 * really was emptied can be detached from its library, which removes its rows.
 *
 * The same goes for a drive mounted somewhere inside the root (see unmountedFolder), and for a root that
 * is on another filesystem than when it was last scanned, or than when this scan began: a download saved
 * into an unmounted drive's folder leaves it with files, just not the ones that were there. A library
 * that really was moved to another drive has most of its files, and those are what tells the two apart.
 *
 * Rows under `nestedRoots`, deeper folders of the same library, belong to those folders, so an
 * unmounted inner folder gets its own guard instead of being pruned through the outer one.
 */
async function pruneMissing(
  libraryId: number,
  root: { id: number; path: string },
  nestedRoots: string[],
  rootHasFiles: boolean,
  walked: Set<string>,
  deviceBefore: number | null,
): Promise<{ removed: number; withheld: number; unmounted: string[] }> {
  const rows = db
    .select({ id: schema.media.id, path: schema.media.path, indexedAt: schema.media.indexedAt })
    .from(schema.media)
    .where(and(eq(schema.media.libraryId, libraryId), eq(schema.media.source, 'folder')))
    .all()
    .filter((row) => isUnder(row.path, root.path) && !nestedRoots.some((nested) => isUnder(row.path, nested)));
  const device = deviceOf(root.path);
  const leftMidScan = deviceBefore !== null && device !== deviceBefore;
  const gone: number[] = [];
  const unmounted = new Set<string>();
  const seen = new Map<string, number | null>();
  let withheld = 0;
  for (const row of rows) {
    // Found by the walk, so it is there, unless the drive has gone since.
    if (!leftMidScan && walked.has(row.path)) continue;
    try {
      await fs.access(row.path);
    } catch (err) {
      if (!isGone(err)) continue;
      const mountPoint = unmountedFolder(row, root.path, seen);
      if (mountPoint) {
        unmounted.add(mountPoint);
        withheld++;
      } else gone.push(row.id);
    }
  }
  const missing = gone.length + withheld;
  const lastDevice = (
    sqlite.query('SELECT device FROM folders WHERE id = ?').get(root.id) as { device: number | null } | null
  )?.device;
  const otherDrive = lastDevice != null && device !== lastDevice && missing > rows.length - missing;
  if (gone.length > 0 && (leftMidScan || otherDrive || (!rootHasFiles && missing === rows.length))) {
    return { removed: 0, withheld: missing, unmounted: [root.path] };
  }
  await removeMediaRows(gone);
  if (device !== null && !otherDrive) sqlite.query('UPDATE folders SET device = ? WHERE id = ?').run(device, root.id);
  return { removed: gone.length, withheld, unmounted: [...unmounted] };
}

/**
 * Existing media rows keep whatever type they were indexed with; flipping the "GIFs as
 * videos" setting only changes classification for files indexed afterwards. This job
 * retroactively reclassifies already-indexed .gif files to match the new setting.
 */
export function enqueueGifReclassifyJob(toVideo: boolean) {
  return enqueueJob(
    'reclassify-gifs',
    toVideo ? 'Reclassify GIFs as videos' : 'Reclassify GIFs as images',
    async (job: JobHandle) => {
      const fromType = toVideo ? 'image' : 'video';
      const rows = db
        .select()
        .from(schema.media)
        .where(eq(schema.media.type, fromType))
        .all()
        .filter((r) => r.path.toLowerCase().endsWith('.gif'));

      job.update({ total: rows.length, log: `Reclassifying ${rows.length} GIFs…` });
      const errors = await eachWithProgress(
        job,
        rows,
        (done, total) => `Reclassified ${done}/${total}…`,
        (row) => `gif reclassify failed for ${row.path}:`,
        async (row) => {
          if (toVideo) {
            const probe = await probeVideo(row.path);
            db.update(schema.media)
              .set({ type: 'video', durationSeconds: probe.durationSeconds, ...phashColumns(null) })
              .where(eq(schema.media.id, row.id))
              .run();
          } else {
            const phash = await imageHash(row.path, row.id).catch(() => null);
            db.update(schema.media)
              .set({ type: 'image', durationSeconds: null, ...phashColumns(phash) })
              .where(eq(schema.media.id, row.id))
              .run();
          }
        },
      );
      const done = rows.length - errors;

      return `Completed. ${done} reclassified${errors ? `, ${errors} errors` : ''}.`;
    },
  );
}

export function enqueueScanJob(libraryId: number) {
  const lib = db.select().from(schema.libraries).where(eq(schema.libraries.id, libraryId)).get();
  if (!lib) throw Object.assign(new Error('Library not found'), { status: 404 });
  return enqueueJob(
    'scan',
    `Scan: ${lib.name}`,
    async (job: JobHandle) => {
      const libFolders = db.select().from(schema.folders).where(eq(schema.folders.libraryId, libraryId)).all();
      let indexed = 0;
      let skipped = 0;
      let pruned = 0;
      let badSidecars = 0;
      const sidecarTags = new Set<number>();

      for (const folder of libFolders) {
        db.update(schema.folders).set({ status: 'scanning' }).where(eq(schema.folders.id, folder.id)).run();
      }

      const nestedIn = (folder: { path: string }) =>
        libFolders.filter((other) => other.path !== folder.path && isUnder(other.path, folder.path)).map((f) => f.path);
      // Every folder is walked, nested ones too: the outer walk skips dot-directories and symlinks,
      // so it may never reach them. The Set drops the files both walks found.
      const found: string[] = [];
      const jsonFiles = new Set<string>();
      const devices = new Map(libFolders.map((folder) => [folder.id, deviceOf(folder.path)]));
      for (const folder of libFolders) await walk(folder.path, found, jsonFiles);
      const files = [...new Set(found)];
      job.update({ total: files.length, log: `Found ${files.length} files, indexing…` });

      // Read once up front, so a rescan costs one stat per unchanged file instead of a query each.
      const known = new Map(
        (
          sqlite.query('SELECT path, mtime, size_bytes AS size FROM media WHERE library_id = ?').all(libraryId) as {
            path: string;
            mtime: number | null;
            size: number;
          }[]
        ).map((row) => [row.path, row]),
      );
      const unchanged = async (file: string) => {
        const row = known.get(file);
        const stat = row && (await fs.stat(file).catch(() => null));
        return !!stat && row.mtime === Math.round(stat.mtimeMs) && row.size === stat.size;
      };
      // Files are indexed side by side, so whichever finishes first is inserted first. A time taken
      // when a file's turn starts keeps "Recent" in the order the folder listed them.
      let lastAdded = 0;

      const errors = await eachWithProgress(
        job,
        files,
        (done, total) => `Indexing ${done}/${total} files…`,
        (file) => `index failed for ${file}:`,
        async (file) => {
          if (!known.has(file)) lastAdded = Math.max(lastAdded + 1, Date.now());
          const addedAt = lastAdded;
          if (!(await unchanged(file)) && (await indexFile(file, libraryId, 'folder', addedAt)) !== null) indexed++;
          else skipped++;
          // Also for unchanged files: a sidecar can appear or change next to a file indexed earlier.
          const sidecar = sidecarFor(file, jsonFiles);
          if (sidecar && !(await syncSidecar(file, sidecar, sidecarTags))) badSidecars++;
        },
        FILE_WORKERS,
      );
      refreshUsageCounts([...sidecarTags]);

      const unreachable: string[] = [];
      let withheld = 0;
      const walked = new Set(files);
      for (const folder of libFolders) {
        const nested = nestedIn(folder);
        const rootHasFiles = files.some((file) => isUnder(file, folder.path) && !nested.some((n) => isUnder(file, n)));
        const result = await pruneMissing(libraryId, folder, nested, rootHasFiles, walked, devices.get(folder.id)!);
        pruned += result.removed;
        withheld += result.withheld;
        unreachable.push(...result.unmounted);
        db.update(schema.folders)
          .set({ status: errors > 0 || result.withheld ? 'error' : 'indexed' })
          .where(eq(schema.folders.id, folder.id))
          .run();
      }

      dispatchAfterScan(libraryId);

      const summary =
        `${indexed} indexed, ${skipped} unchanged, ${pruned} removed${errors ? `, ${errors} errors` : ''}` +
        (badSidecars ? `, ${badSidecars} unreadable metadata files` : '');
      if (unreachable.length) {
        // Thrown so the job lands as an error and the UI toasts it, rather than a quiet "done".
        throw new Error(
          `${summary}. Kept ${withheld} items: their files under ${unreachable.join(', ')} are missing, ` +
            `which looks like an unmounted drive or wrong path rather than deleted files. ` +
            `If they really are gone, remove the folder from the library.`,
        );
      }
      return `Completed. ${summary}.`;
    },
    libraryId,
    `scan:${libraryId}`,
  );
}
