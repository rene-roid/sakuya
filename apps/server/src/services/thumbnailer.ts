import path from 'node:path';
import fs from 'node:fs';
import sharp from 'sharp';
import { THUMBS_DIR } from '../lib/config';
import { db, sqlite, schema } from '../db';
import { enqueueJob, eachWithProgress, FILE_WORKERS, type JobHandle } from './jobQueue';
import { mediaRowsByIds, type MediaRow } from '../lib/mediaByIds';
import { run, FFMPEG_PATH, LOCAL_ONLY } from '../lib/run';
import { computeDHash } from './perceptualHash';
import { thumbnailCacheEnabled } from '../lib/settings';
import { generateSprite } from './videoSprite';

export function thumbPathFor(mediaId: number): string {
  return path.join(THUMBS_DIR, `${mediaId}.webp`);
}

/** Extract a single frame as a webp — used for video thumbnails, and as a fallback for images sharp can't decode. */
async function ffmpegFrameToWebp(sourcePath: string, dest: string, seekSeconds: number): Promise<void> {
  await run(FFMPEG_PATH, [
    '-y',
    // Extracting a single frame doesn't benefit from multi-threaded decode;
    // capping this keeps bulk regeneration from eating every core and
    // starving request handling / other services on the host.
    '-threads', '1',
    '-ss', seekSeconds.toFixed(2),
    ...LOCAL_ONLY,
    '-i', sourcePath,
    '-frames:v', '1',
    '-vf', 'scale=512:-2',
    '-f', 'webp',
    dest,
  ]);
  if (!fs.existsSync(dest)) throw new Error('ffmpeg did not produce an output file');
}

async function generateImageThumbnail(sourcePath: string, dest: string): Promise<void> {
  try {
    await sharp(sourcePath, { animated: false })
      .rotate()
      .resize(512, 512, { fit: 'inside', withoutEnlargement: true })
      .webp({ quality: 80 })
      .toFile(dest);
  } catch {
    // sharp/libvips can't decode this format — fall back to ffmpeg, which reads far more formats.
    await ffmpegFrameToWebp(sourcePath, dest, 0);
  }
}

async function generateVideoThumbnail(sourcePath: string, dest: string, durationSeconds: number | null): Promise<void> {
  const seek = durationSeconds && durationSeconds > 1 ? durationSeconds * 0.3 : 0;
  await ffmpegFrameToWebp(sourcePath, dest, seek);
}

/** An image's perceptual hash. A format sharp can't read (BMP) is hashed from its thumbnail. */
export function imageHash(sourcePath: string, mediaId: number): Promise<string> {
  return computeDHash(sourcePath).catch(() => computeDHash(thumbPathFor(mediaId)));
}

const inFlight = new Map<number, Promise<string>>();
const thumbnailWritten = sqlite.prepare('UPDATE media SET thumbnail_path = ?, thumb_at = ? WHERE id = ?');

/**
 * Concurrent calls for one media id share a single generation. A grid and a dashboard row asking
 * for the same missing thumbnail used to start two encoders writing the same file, and whichever
 * request finished first could send the other's half-written output.
 *
 * The media row records where the thumbnail is and when it was made.
 *
 * Output goes to a temp name and is renamed into place, so a request serving the thumbnail
 * mid-regeneration sends the old file or the new one, never a truncated mix.
 */
export function generateThumbnail(
  sourcePath: string,
  mediaId: number,
  type: 'image' | 'video',
  durationSeconds: number | null,
): Promise<string> {
  const pending = inFlight.get(mediaId);
  if (pending) return pending;
  const dest = thumbPathFor(mediaId);
  const tmp = `${dest}.${process.pid}.part`;
  const work = (async () => {
    try {
      if (type === 'video') await generateVideoThumbnail(sourcePath, tmp, durationSeconds);
      else await generateImageThumbnail(sourcePath, tmp);
      await fs.promises.rename(tmp, dest);
      thumbnailWritten.run(dest, Date.now(), mediaId);
      return dest;
    } catch (err) {
      await fs.promises.rm(tmp, { force: true });
      throw err;
    } finally {
      inFlight.delete(mediaId);
    }
  })();
  inFlight.set(mediaId, work);
  return work;
}

/** Shared worker for both "regenerate everything" and "regenerate this selection". */
function regenerateJob(label: string, rows: (typeof schema.media.$inferSelect)[], libraryId: number | null = null) {
  // Keyed on what it covers, so asking twice while the first waits doesn't regenerate everything twice.
  const key = `thumbnail:${rows.length}:${Bun.hash(rows.map((r) => r.id).join())}`;
  return enqueueJob('thumbnail', label, async (job: JobHandle) => {
    job.update({ total: rows.length, log: `Regenerating ${rows.length} thumbnails…` });
    let regenerated = 0;
    // One preview at a time: they share a few slots with the cards someone is hovering right now.
    let previews: Promise<unknown> = Promise.resolve();
    const errors = await eachWithProgress(
      job,
      rows,
      (done, total) => `Regenerated ${done}/${total} thumbnails…`,
      (row) => `thumbnail regeneration failed for media ${row.id}:`,
      async (row) => {
        if (!fs.existsSync(row.path)) return;
        await generateThumbnail(row.path, row.id, row.type, row.durationSeconds ?? null);
        if (row.type === 'video' && thumbnailCacheEnabled()) {
          const mine = previews.then(() => generateSprite(row));
          previews = mine.catch(() => {});
          await mine;
        }
        regenerated++;
      },
      FILE_WORKERS,
    );
    return `Completed. ${regenerated} regenerated${errors ? `, ${errors} errors` : ''}.`;
  }, libraryId, key);
}

export function enqueueBulkThumbnailRegenerate() {
  return regenerateJob('Regenerate all thumbnails', db.select().from(schema.media).all());
}

/** Regenerate thumbnails for an explicit selection (bulk action in the grid). */
export function enqueueThumbnailRegenerate(mediaIds: number[], libraryId: number | null = null) {
  // One query per chunk rather than one per id: bulk regeneration is routinely handed
  // thousands of ids, and the per-id lookup dominated the enqueue.
  const byId = mediaRowsByIds(mediaIds);
  const rows = mediaIds.map((id) => byId.get(id)).filter((row): row is MediaRow => !!row);
  return regenerateJob(`Regenerate ${rows.length} thumbnail${rows.length === 1 ? '' : 's'}`, rows, libraryId);
}
