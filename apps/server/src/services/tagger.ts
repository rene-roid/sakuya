import fs from 'node:fs';
import sharp from 'sharp';
import { eq, and, isNull } from 'drizzle-orm';
import { db, sqlite, schema } from '../db';
import { MODEL_PATH, MODEL_TAGS_PATH, modelRepoBase, MODEL_REGISTRY } from '../lib/config';
import { confidenceThresholds, getSetting, setSetting, type TagThresholds } from '../lib/settings';
import { imageHash, thumbPathFor } from './thumbnailer';
import { distinctFrames, frameSignature, frameTimes, withVideoFrames } from './videoFrames';
import { enqueueJob, eachWithProgress, FILE_WORKERS, type JobHandle } from './jobQueue';
import { bumpTasteVersion } from '../lib/tasteVersion';
import { phashColumns } from '../lib/phashBands';
import { chunkIds, mediaIdsWhere } from '../lib/mediaByIds';
import { downloadFile } from '../lib/download';
import { createModelSession } from '../lib/modelSession';
import { rewritingLinks } from '../lib/searchIndex';
import { ensureTag, impliedOn, linkTag, recomputeImplied, resolveSibling } from './tagRelations';
import type { TaggerStatus, TagCategory } from '@sakuya/shared';

const INPUT_SIZE = 448;

export interface LabelEntry {
  name: string;
  category: TagCategory;
}

let labels: LabelEntry[] | null = null;
let downloading = false;

// The loaded model holds ~800 MB of native memory, freed 60 s after the last tag.
const model = createModelSession(MODEL_PATH, { label: 'tagger' });

export function modelReady(): boolean {
  return fs.existsSync(MODEL_PATH) && fs.existsSync(MODEL_TAGS_PATH);
}

export function untaggedMediaIds(libraryId?: number): number[] {
  return mediaIdsWhere(isNull(schema.media.taggedAt), libraryId);
}

/**
 * Count untagged rows without materialising their ids. taggerStatus is polled by the Settings
 * UI, and pulling every untagged id into JS just to read .length made that poll scale with the
 * size of the backlog. Callers that genuinely need the ids still use untaggedMediaIds().
 */
export function untaggedCount(): number {
  const row = sqlite.query(`SELECT COUNT(*) AS c FROM media WHERE tagged_at IS NULL`).get() as { c: number };
  return row.c;
}

export function selectedModelId(): string {
  return getSetting('tagger_model');
}

function unhashedImageCount(): number {
  const row = sqlite
    .query(`SELECT COUNT(*) AS c FROM media WHERE type = 'image' AND perceptual_hash IS NULL`)
    .get() as { c: number };
  return row.c;
}

export function taggerStatus(): TaggerStatus {
  const ready = !downloading && modelReady();
  return {
    status: downloading ? 'downloading' : ready ? 'ready' : 'absent',
    model: selectedModelId(),
    modelSizeBytes: ready ? fs.statSync(MODEL_PATH).size : null,
    tagCount: ready ? loadLabels().length : null,
    untaggedCount: untaggedCount(),
    unhashedCount: unhashedImageCount(),
  };
}

/** Switch the active tagger model. Clears cached model files/session so the new one must be downloaded. */
export function selectModel(modelId: string): void {
  if (downloading) throw new Error('Cannot switch models while a download is in progress');
  if (model.inFlight() > 0) throw new Error('Cannot switch models while images are being tagged');
  if (!MODEL_REGISTRY.some((m) => m.id === modelId)) throw new Error(`Unknown model: ${modelId}`);
  if (selectedModelId() === modelId) return;
  setSetting('tagger_model', modelId);
  // Model files are shared paths; a switch invalidates the currently-downloaded model.
  model.release();
  labels = null;
  fs.rmSync(MODEL_PATH, { force: true });
  fs.rmSync(MODEL_TAGS_PATH, { force: true });
}

/** The model's selected_tags.csv: a header, then `tag_id,name,category,count` per output. */
export function parseLabels(csv: string): LabelEntry[] {
  return csv
    .trim()
    .split('\n')
    .slice(1)
    .map((line) => {
      // names never contain commas in this dataset
      const [, name, rawCategory] = line.split(',');
      const category = Number(rawCategory);
      return { name, category: category === 9 ? 'rating' : category === 4 ? 'character' : 'general' };
    });
}

function loadLabels(): LabelEntry[] {
  labels ??= parseLabels(fs.readFileSync(MODEL_TAGS_PATH, 'utf8'));
  return labels;
}

/** Pad to square (white), resize to 448x448, RGB→BGR, float32 0-255, NHWC. */
async function preprocess(imagePath: string): Promise<Float32Array> {
  const raw = await sharp(imagePath, { animated: false })
    .rotate()
    .flatten({ background: { r: 255, g: 255, b: 255 } })
    .resize(INPUT_SIZE, INPUT_SIZE, { fit: 'contain', background: { r: 255, g: 255, b: 255 } })
    .removeAlpha()
    .raw()
    .toBuffer();
  const pixels = INPUT_SIZE * INPUT_SIZE;
  const data = new Float32Array(pixels * 3);
  for (let i = 0; i < pixels; i++) {
    data[i * 3] = raw[i * 3 + 2];
    data[i * 3 + 1] = raw[i * 3 + 1];
    data[i * 3 + 2] = raw[i * 3];
  }
  return data;
}

export interface PredictedTag {
  name: string;
  category: TagCategory;
  confidence: number;
}

/** The model's per-label probabilities for one image, in label order. */
export async function predictScores(imagePath: string): Promise<Float32Array> {
  if (!modelReady()) throw new Error('Tagger model not downloaded');
  const ort = await import('onnxruntime-node');
  const raw = await model.use(async (sess) => {
    const input = await preprocess(imagePath);
    const tensor = new ort.Tensor('float32', input, [1, INPUT_SIZE, INPUT_SIZE, 3]);
    const results = await sess.run({ [sess.inputNames[0]]: tensor });
    return results[sess.outputNames[0]].data as Float32Array;
  });
  return toProbabilities(raw);
}

export async function predictTags(imagePath: string): Promise<PredictedTag[]> {
  return selectTags(await predictScores(imagePath), loadLabels(), confidenceThresholds());
}

/** The exported model normally ends in a sigmoid; apply one ourselves if outputs are raw logits. */
function toProbabilities(scores: Float32Array): Float32Array {
  return scores.some((v) => v < -0.0001 || v > 1.0001) ? scores.map((v) => 1 / (1 + Math.exp(-v))) : scores;
}

/**
 * The tags a model output picks: every general and character tag scoring at least its category's
 * threshold, plus the single best rating whatever its score, highest confidence first.
 */
export function selectTags(scores: Float32Array, allLabels: LabelEntry[], thresholds: TagThresholds): PredictedTag[] {
  const probs = toProbabilities(scores);

  const out: PredictedTag[] = [];
  let bestRating: PredictedTag | null = null;
  for (let i = 0; i < allLabels.length && i < probs.length; i++) {
    const label = allLabels[i];
    const confidence = probs[i];
    if (label.category === 'rating') {
      if (!bestRating || confidence > bestRating.confidence) {
        bestRating = { name: label.name, category: 'rating', confidence };
      }
    } else if (confidence >= (label.category === 'character' ? thresholds.character : thresholds.general)) {
      out.push({ name: label.name, category: label.category, confidence });
    }
  }
  if (bestRating) out.push(bestRating);
  out.sort((a, b) => b.confidence - a.confidence);
  return out;
}

/** One score per label for a whole video: each label at its highest score in any of its frames. */
export function combineFrameScores(frames: Float32Array[]): Float32Array {
  const out = new Float32Array(frames[0]?.length ?? 0);
  for (const frame of frames) {
    const probs = toProbabilities(frame);
    for (let i = 0; i < out.length && i < probs.length; i++) if (probs[i] > out[i]) out[i] = probs[i];
  }
  return out;
}

/** The id a link to `name` is written under: the tag itself, or the tag it was merged into. */
export function upsertTag(name: string, category: TagCategory): number {
  return resolveSibling(ensureTag(name, category));
}

let tagLinksChanges = 0;
let linksChangedAt = 0;
/** How often caches of tag links follow a tag job, which changes them every few seconds for hours. */
const TAG_JOB_REFRESH_MS = 30_000;

/** Tell the caches built from media_tags that it changed. */
function noteLinksChanged(): void {
  linksChangedAt = Date.now();
  tagLinksChanges++;
  // Every path that changes which tags are on which media lands here, including the AI tag job,
  // so this is the one place the Discover taste profile needs invalidating for tag writes.
  bumpTasteVersion();
}

/**
 * Moves whenever a media gains or loses a tag. Every media_tags write reaches refreshUsageCounts,
 * so caches derived from media_tags compare this instead of re-reading the table.
 */
export function tagLinksVersion(): number {
  return tagLinksChanges;
}

export function refreshUsageCounts(tagIds: number[]): void {
  if (!tagIds.length) return;
  recount(tagIds);
  noteLinksChanged();
}

function recount(tagIds: number[]): void {
  // Chunked: a library delete can touch most of the tag vocabulary at once.
  for (const part of chunkIds(tagIds)) {
    const placeholders = part.map(() => '?').join(',');
    sqlite
      .query(
        `UPDATE tags SET usage_count = (SELECT COUNT(*) FROM media_tags WHERE media_tags.tag_id = tags.id) WHERE id IN (${placeholders})`,
      )
      .run(...part);
  }
}

const unlinkReturningSource = sqlite.prepare(
  'DELETE FROM media_tags WHERE media_id = ? AND tag_id = ? RETURNING source',
);
const insertVeto = sqlite.prepare(
  'INSERT INTO media_tag_vetoes (media_id, tag_id, created_at) VALUES (?, ?, ?) ON CONFLICT DO NOTHING',
);
const deleteVeto = sqlite.prepare('DELETE FROM media_tag_vetoes WHERE media_id = ? AND tag_id = ?');
const vetoedIds = sqlite.prepare('SELECT tag_id FROM media_tag_vetoes WHERE media_id = ?');
const clearKeptScores = sqlite.prepare(
  `UPDATE media_tags SET confidence = NULL WHERE media_id = ? AND source IN ('meta', 'character') AND confidence IS NOT NULL`,
);

/**
 * Take a tag off one item by hand. Removing a tag something else put there (the AI, a sidecar, an
 * implication) records a veto so that source leaves it off from now on.
 */
export function unlinkTag(mediaId: number, tagId: number): void {
  const removed = unlinkReturningSource.get(mediaId, tagId) as { source: string } | null;
  if (removed && (removed.source !== 'user' || impliedOn(mediaId, tagId))) insertVeto.run(mediaId, tagId, Date.now());
}

/** Adding a tag by hand overrides any earlier rejection of it. */
export function clearVeto(mediaId: number, tagId: number): void {
  deleteVeto.run(mediaId, tagId);
}

/** How many frames a video is tagged from. Measured in docs/video-tagging.md. */
export const VIDEO_TAG_FRAMES = 5;

/**
 * A video's tags from frames sampled across it, or null when none could be extracted. The model is
 * the expensive part (seconds per frame on a small CPU), so it runs at most VIDEO_TAG_FRAMES times
 * whatever the video's length, and only once per distinct-looking frame.
 */
async function predictVideoTags(sourcePath: string, durationSeconds: number | null): Promise<PredictedTag[] | null> {
  const times = frameTimes(durationSeconds, VIDEO_TAG_FRAMES);
  if (!times.length || !fs.existsSync(sourcePath)) return null;
  const scores = await withVideoFrames(sourcePath, times, async (frames) => {
    const signatures = await Promise.all(frames.map((frame) => frameSignature(frame)));
    const out: Float32Array[] = [];
    for (const i of distinctFrames(signatures)) out.push(await predictScores(frames[i]));
    return out;
  });
  if (!scores.length) return null;
  return selectTags(combineFrameScores(scores), loadLabels(), confidenceThresholds());
}

export async function tagOneMedia(mediaId: number): Promise<number> {
  const row = db.select().from(schema.media).where(eq(schema.media.id, mediaId)).get();
  if (!row) throw new Error(`media ${mediaId} not found`);
  if (row.type === 'video') {
    if (!modelReady()) throw new Error('Tagger model not downloaded');
    const predicted = await predictVideoTags(row.path, row.durationSeconds ?? null);
    if (predicted) return applyPredictedTags(mediaId, predicted);
  }
  // Images are tagged from the original; a video ffmpeg can't sample falls back to its thumbnail frame.
  const imagePath = row.type === 'video' ? thumbPathFor(row.id) : row.path;
  if (!fs.existsSync(imagePath)) throw new Error(`no taggable image for media ${mediaId}`);
  let predicted: PredictedTag[];
  try {
    predicted = await predictTags(imagePath);
  } catch (err) {
    // sharp couldn't decode the raw source — retry against the generated thumbnail, which is
    // always a valid webp regardless of how exotic the original format is.
    const thumb = thumbPathFor(row.id);
    if (imagePath === row.path && thumb !== imagePath && fs.existsSync(thumb)) {
      predicted = await predictTags(thumb);
    } else {
      throw err;
    }
  }
  return applyPredictedTags(mediaId, predicted);
}

/** Replace an item's AI tags with `predicted`, minus any the user vetoed on it. */
export function applyPredictedTags(mediaId: number, predicted: PredictedTag[]): number {
  const vetoed = new Set((vetoedIds.all(mediaId) as { tag_id: number }[]).map((r) => r.tag_id));
  let kept = 0;
  // One transaction for the swap: the old AI tags and the new ones commit together, so a reader
  // never sees the item momentarily untagged.
  const touched = new Set<number>();
  rewritingLinks(mediaId, () => {
    // Deleted while the model ran: media_tags has no foreign key to refuse links to a missing row.
    if (!sqlite.query('SELECT 1 FROM media WHERE id = ?').get(mediaId)) return;
    const oldAi = db
      .select({ tagId: schema.mediaTags.tagId })
      .from(schema.mediaTags)
      .where(and(eq(schema.mediaTags.mediaId, mediaId), eq(schema.mediaTags.source, 'ai')))
      .all();
    for (const r of oldAi) touched.add(r.tagId);
    db.delete(schema.mediaTags)
      .where(and(eq(schema.mediaTags.mediaId, mediaId), eq(schema.mediaTags.source, 'ai')))
      .run();
    // The AI's scores kept on sidecar and character links are re-written below for what it still predicts.
    clearKeptScores.run(mediaId);

    for (const tag of predicted) {
      // Checked by id after the sibling lookup: a veto on a merged tag covers its aliases too.
      const tagId = upsertTag(tag.name, tag.category);
      if (vetoed.has(tagId)) continue;
      kept++;
      touched.add(tagId);
      linkTag(mediaId, tagId, 'ai', tag.confidence);
    }
    for (const tagId of recomputeImplied([mediaId])) touched.add(tagId);
    db.update(schema.media).set({ taggedAt: Date.now() }).where(eq(schema.media.id, mediaId)).run();
    recount([...touched]);
  });
  // A tag job lands here every few seconds, and each notice makes the next Discover page and library
  // tag list rebuild from scratch. runTagJob sends the last one.
  if (Date.now() - linksChangedAt >= TAG_JOB_REFRESH_MS) noteLinksChanged();
  return kept;
}

export function enqueueTagJob(mediaIds: number[], label: string, libraryId: number | null = null) {
  return enqueueJob('tag', label, (job) => runTagJob(job, mediaIds), libraryId);
}

export async function runTagJob(job: JobHandle, mediaIds: number[]): Promise<string> {
  job.update({ total: mediaIds.length, log: `Tagging ${mediaIds.length} files…` });
  const errors = await eachWithProgress(
    job,
    mediaIds,
    (done, total) => `Tagged ${done}/${total} files…`,
    (id) => `tagging failed for media ${id}:`,
    tagOneMedia,
  );
  noteLinksChanged();
  const tagged = mediaIds.length - errors;
  return `Completed. ${tagged} files tagged${errors ? `, ${errors} errors` : ''}.`;
}

export function unhashedImageIds(libraryId?: number): number[] {
  return mediaIdsWhere(and(eq(schema.media.type, 'image'), isNull(schema.media.perceptualHash)), libraryId);
}

export async function runHashJob(job: JobHandle, mediaIds: number[]): Promise<string> {
  job.update({ total: mediaIds.length, log: `Hashing ${mediaIds.length} images…` });
  let hashed = 0;
  const errors = await eachWithProgress(
    job,
    mediaIds,
    (done, total) => `Hashed ${done}/${total} images…`,
    (id) => `hashing failed for media ${id}:`,
    async (id) => {
      const row = db.select().from(schema.media).where(eq(schema.media.id, id)).get();
      if (!row || row.type !== 'image' || !fs.existsSync(row.path)) return;
      const hash = await imageHash(row.path, id);
      db.update(schema.media).set(phashColumns(hash)).where(eq(schema.media.id, id)).run();
      hashed++;
    },
    FILE_WORKERS,
  );
  return `Completed. ${hashed} hashed${errors ? `, ${errors} errors` : ''}.`;
}

export function enqueueModelDownload() {
  if (downloading) throw new Error('Model download already in progress');
  downloading = true;
  const modelId = selectedModelId();
  const repoBase = modelRepoBase(modelId);
  return enqueueJob('model-download', `Download tagger model (${modelId})`, async (job: JobHandle) => {
    try {
      job.update({ total: 100, log: 'Downloading selected_tags.csv…' });
      await downloadFile(`${repoBase}/selected_tags.csv`, MODEL_TAGS_PATH, () => {});
      job.update({ progress: 2, log: 'Downloading model.onnx (~430 MB)…' });
      let lastPct = 0;
      await downloadFile(`${repoBase}/model.onnx`, MODEL_PATH, (received, total) => {
        if (!total) return;
        const pct = 2 + Math.round((received / total) * 97);
        if (pct !== lastPct) {
          lastPct = pct;
          job.update({
            progress: pct,
            log: `Downloading model.onnx: ${(received / 1e6).toFixed(0)} / ${(total / 1e6).toFixed(0)} MB`,
          });
        }
      });
      labels = null;
      model.release();
      return 'Model downloaded and ready.';
    } finally {
      downloading = false;
    }
  });
}
