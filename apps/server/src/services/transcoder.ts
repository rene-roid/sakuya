import path from 'node:path';
import fs from 'node:fs';
import { eq } from 'drizzle-orm';
import { TRANSCODES_DIR, LIMITS } from '../lib/config';
import { db, schema } from '../db';
import { probeVideo } from './scanner';
import { enqueueJob, eachWithProgress, type JobHandle } from './jobQueue';
import { run, FFMPEG_PATH, LOCAL_ONLY } from '../lib/run';

const SAFE_CONTAINERS = new Set(['.mp4', '.webm', '.m4v']);
const SAFE_VIDEO_CODECS = new Set(['h264', 'vp8', 'vp9', 'av1']);
const SAFE_AUDIO_CODECS = new Set(['aac', 'mp3', 'opus', 'vorbis']);

export function transcodePathFor(mediaId: number): string {
  return path.join(TRANSCODES_DIR, `${mediaId}.mp4`);
}

/** The path the browser should actually be served: the transcoded file if one exists, else the original. */
export function playablePathFor(mediaId: number, sourcePath: string): string {
  const transcoded = transcodePathFor(mediaId);
  return fs.existsSync(transcoded) ? transcoded : sourcePath;
}

/** Drop what a transcode left behind when the server stopped halfway. Only while none can be running. */
export function clearStaleTranscodes(): void {
  if (!fs.existsSync(TRANSCODES_DIR)) return;
  for (const name of fs.readdirSync(TRANSCODES_DIR)) {
    if (name.endsWith('.part')) fs.rmSync(path.join(TRANSCODES_DIR, name), { force: true });
  }
}

// ponytail: extension+codec allowlist, not real container introspection; widen if a real file trips a false negative.
async function needsTranscode(filePath: string): Promise<boolean> {
  if (!SAFE_CONTAINERS.has(path.extname(filePath).toLowerCase())) return true;
  const { videoCodec, audioCodec } = await probeVideo(filePath);
  if (videoCodec && !SAFE_VIDEO_CODECS.has(videoCodec)) return true;
  if (audioCodec && !SAFE_AUDIO_CODECS.has(audioCodec)) return true;
  return false;
}

async function transcodeVideo(sourcePath: string, mediaId: number): Promise<string> {
  const dest = transcodePathFor(mediaId);
  // The pid keeps an encoder left over from a killed server from writing into this one's file.
  const tmp = `${dest}.${process.pid}.part`;
  await run(FFMPEG_PATH, [
    '-y',
    // Unset, this stays absent and libx264 keeps taking a thread per core, which is what it
    // did before these were configurable. Under a CPU budget it is the single biggest thing
    // to bound: a transcode is the longest-running job here and the only one that scales
    // itself across every core it can see.
    ...(LIMITS.ffmpegThreads ? ['-threads', String(LIMITS.ffmpegThreads)] : []),
    ...LOCAL_ONLY,
    '-i', sourcePath,
    // H.264 in 4:2:0 needs even dimensions, and 8-bit 4:2:0 is the only form every browser plays.
    '-vf', 'scale=trunc(iw/2)*2:trunc(ih/2)*2',
    '-pix_fmt', 'yuv420p',
    '-c:v', 'libx264',
    '-preset', 'veryfast',
    '-crf', '23',
    '-c:a', 'aac',
    '-movflags', '+faststart',
    // ffmpeg picks the muxer from the extension and has none for ".part".
    '-f', 'mp4',
    tmp,
  ]).catch((err) => {
    fs.rmSync(tmp, { force: true });
    throw err;
  });
  fs.renameSync(tmp, dest);
  return dest;
}

const inFlight = new Map<number, Promise<string>>();

/**
 * Concurrent transcodes of one media id share a single ffmpeg run. The bulk "check all videos" job
 * has its own queue key, so it can overlap a library's after-scan transcode, and two encoders writing
 * one .part file renamed a mix of both into place.
 */
function transcodeOnce(sourcePath: string, mediaId: number): Promise<string> {
  const pending = inFlight.get(mediaId);
  if (pending) return pending;
  const work = transcodeVideo(sourcePath, mediaId).finally(() => inFlight.delete(mediaId));
  inFlight.set(mediaId, work);
  return work;
}

/** A transcode written after the source last changed. A scan that sees new content deletes it. */
function hasCurrentTranscode(mediaId: number, sourcePath: string): boolean {
  try {
    return fs.statSync(transcodePathFor(mediaId)).mtimeMs >= fs.statSync(sourcePath).mtimeMs;
  } catch {
    return false;
  }
}

async function processOne(mediaId: number): Promise<'transcoded' | 'skipped'> {
  const row = db.select().from(schema.media).where(eq(schema.media.id, mediaId)).get();
  try {
    if (
      row &&
      row.type === 'video' &&
      fs.existsSync(row.path) &&
      // Before the probe, so an already transcoded library costs a stat per video, not an ffprobe.
      !hasCurrentTranscode(row.id, row.path) &&
      (await needsTranscode(row.path))
    ) {
      // A video another job is encoding right now joins that encode.
      await transcodeOnce(row.path, row.id);
      return 'transcoded';
    }
    return 'skipped';
  } finally {
    // Also after a failure: every scan retried a broken video, hours into the encode in the worst case.
    // "Transcode all videos" still tries it again.
    db.update(schema.media).set({ transcodedAt: Date.now() }).where(eq(schema.media.id, mediaId)).run();
  }
}

export function enqueueTranscodeJob(mediaIds: number[], label: string) {
  return enqueueJob('transcode', label, (job) => runTranscodeJob(job, mediaIds), null, 'transcode-all');
}

export async function runTranscodeJob(job: JobHandle, mediaIds: number[]): Promise<string> {
  job.update({ total: mediaIds.length, log: `Checking ${mediaIds.length} videos…` });
  let transcoded = 0;
  let skipped = 0;
  const errors = await eachWithProgress(
    job,
    mediaIds,
    (done, total) => `Processed ${done}/${total}…`,
    (id) => `transcode failed for media ${id}:`,
    async (id) => {
      if ((await processOne(id)) === 'transcoded') transcoded++;
      else skipped++;
    },
  );
  return `Completed. ${transcoded} transcoded, ${skipped} already playable${errors ? `, ${errors} errors` : ''}.`;
}

export function enqueueBulkTranscodeCheck() {
  const ids = db.select({ id: schema.media.id }).from(schema.media).where(eq(schema.media.type, 'video')).all();
  return enqueueTranscodeJob(
    ids.map((r) => r.id),
    'Check all videos for playback compatibility',
  );
}
