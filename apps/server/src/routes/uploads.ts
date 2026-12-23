import { Router } from 'express';
import path from 'node:path';
import { createWriteStream } from 'node:fs';
import fs from 'node:fs/promises';
import crypto from 'node:crypto';
import { pipeline } from 'node:stream/promises';
import { eq } from 'drizzle-orm';
import { z } from 'zod';
import { db, schema } from '../db';
import { UPLOADS_DIR } from '../lib/config';
import { wrap, readFormData, formFiles, sanitizeFilename } from '../lib/http';
import { indexFile, mediaTypeForExt } from '../services/scanner';
import { aiTaggingEnabled } from '../lib/settings';
import { enqueueTagJob, modelReady } from '../services/tagger';

export const uploadsRouter = Router();

const libraryExists = (id: number) =>
  db.select().from(schema.libraries).where(eq(schema.libraries.id, id)).get() !== undefined;

const uploadPath = (name: string) =>
  path.join(
    UPLOADS_DIR,
    `${Date.now().toString(36)}-${crypto.randomBytes(3).toString('hex')}-${sanitizeFilename(name)}`,
  );

/** The new media id, or null when nothing was indexed; the copy on disk is then removed. */
async function indexUpload(dest: string, name: string, libraryId: number): Promise<number | null> {
  try {
    const id = await indexFile(dest, libraryId, 'upload');
    if (id !== null) return id;
  } catch (err) {
    console.error(`upload index failed for ${name}:`, err);
  }
  await fs.unlink(dest).catch(() => {});
  return null;
}

function tagUploads(libraryId: number, mediaIds: number[]): void {
  if (mediaIds.length && aiTaggingEnabled() && modelReady()) {
    enqueueTagJob(mediaIds, `AI tag: ${mediaIds.length} uploads`, libraryId);
  }
}

/** Longer than the gap between two files of one batch. */
const BATCH_OVER_MS = 3000;
const untagged = new Map<number, number[]>();
let receiving = 0;
let batchOver: ReturnType<typeof setTimeout> | undefined;

/** Raw uploads arrive one file per request. They are tagged as one job, once no more are coming. */
function tagWhenQuiet(): void {
  if (receiving > 0) return;
  batchOver = setTimeout(() => {
    for (const [libraryId, mediaIds] of untagged) tagUploads(libraryId, mediaIds);
    untagged.clear();
  }, BATCH_OVER_MS);
}

uploadsRouter.post(
  '/api/uploads',
  wrap(async (req, res) => {
    const form = await readFormData(req);

    const libraryId = Number(form.get('libraryId'));
    if (!Number.isInteger(libraryId) || libraryId <= 0) {
      return res.status(400).json({ error: 'libraryId is required' });
    }
    if (!libraryExists(libraryId)) {
      return res.status(404).json({ error: 'Library not found' });
    }
    const files = formFiles(form, 'files');
    if (!files.length) return res.status(400).json({ error: 'No files provided' });

    const mediaIds: number[] = [];
    const rejected: string[] = [];
    for (const file of files) {
      if (!mediaTypeForExt(path.extname(file.name))) {
        rejected.push(file.name);
        continue;
      }
      const dest = uploadPath(file.name);
      await Bun.write(dest, file);
      const id = await indexUpload(dest, file.name, libraryId);
      if (id === null) rejected.push(file.name);
      else mediaIds.push(id);
    }

    tagUploads(libraryId, mediaIds);
    res.status(201).json({ mediaIds, rejected });
  }),
);

const rawSchema = z.object({ libraryId: z.coerce.number().int().positive(), name: z.string().min(1) });

/**
 * One file, sent as the request body. It goes straight to disk, where the multipart route above holds
 * the whole form in memory about three times over: a 500 MB video took 1.5 GB.
 */
uploadsRouter.post(
  '/api/uploads/raw',
  wrap(async (req, res) => {
    const { libraryId, name } = rawSchema.parse(req.query);
    if (!libraryExists(libraryId)) return res.status(404).json({ error: 'Library not found' });
    if (!mediaTypeForExt(path.extname(name))) return res.status(201).json({ mediaIds: [], rejected: [name] });

    const dest = uploadPath(name);
    receiving++;
    clearTimeout(batchOver);
    try {
      await pipeline(req, createWriteStream(dest)).catch(async (err) => {
        await fs.unlink(dest).catch(() => {});
        throw err;
      });
      const id = await indexUpload(dest, name, libraryId);
      if (id === null) return res.status(201).json({ mediaIds: [], rejected: [name] });
      untagged.set(libraryId, [...(untagged.get(libraryId) ?? []), id]);
      res.status(201).json({ mediaIds: [id], rejected: [] });
    } finally {
      receiving--;
      tagWhenQuiet();
    }
  }),
);
