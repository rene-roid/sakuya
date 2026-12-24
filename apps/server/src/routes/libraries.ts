import { Router } from 'express';
import fs from 'node:fs';
import fsp from 'node:fs/promises';
import path from 'node:path';
import crypto from 'node:crypto';
import { z } from 'zod';
import { eq, and, asc, ne } from 'drizzle-orm';
import { db, sqlite, schema } from '../db';
import { wrap, intParam, readFormData, sendPrivate } from '../lib/http';
import { enqueueScanJob } from '../services/scanner';
import { removeMediaRows } from '../services/mediaRemoval';
import { isUnder } from '../lib/paths';
import { IMAGE_EXTS, UPLOADS_DIR } from '../lib/config';
import { LIBRARY_TYPES, type Folder, type LibraryWithStats } from '@sakuya/shared';

export const librariesRouter = Router();

/** A folder as the API shows it, without what only the scanner needs. */
const publicFolder = ({ device: _device, ...folder }: typeof schema.folders.$inferSelect): Folder => folder;

// auto_scan_interval is a legacy column, migrated into job_schedules at boot (db/index.ts).
export function libraryWithStats({
  autoScanInterval: _legacy,
  ...row
}: typeof schema.libraries.$inferSelect): LibraryWithStats {
  const count = sqlite.query('SELECT COUNT(*) AS c FROM media WHERE library_id = ?').get(row.id) as { c: number };
  const thumb =
    row.thumbnailMediaId ??
    ((sqlite
      .query('SELECT id FROM media WHERE library_id = ? ORDER BY created_at DESC, id DESC LIMIT 1')
      .get(row.id) as { id: number } | null)?.id ?? null);
  const libFolders = db.select().from(schema.folders).where(eq(schema.folders.libraryId, row.id)).all();
  return {
    ...row,
    itemCount: count.c,
    // Cover precedence: custom uploaded image wins; otherwise a media thumbnail.
    thumbMediaId: row.customImagePath ? null : thumb,
    folders: libFolders.map(publicFolder),
  };
}

/** Libraries in user-defined display order; ties (all-zero, pre-reorder) fall back to creation order. */
export function librariesInOrder(): (typeof schema.libraries.$inferSelect)[] {
  return db.select().from(schema.libraries).orderBy(asc(schema.libraries.sortOrder), asc(schema.libraries.id)).all();
}

librariesRouter.get(
  '/api/libraries',
  wrap(async (_req, res) => {
    const rows = librariesInOrder();
    res.json(rows.map(libraryWithStats));
  }),
);

librariesRouter.get(
  '/api/libraries/:id',
  wrap(async (req, res) => {
    const row = db.select().from(schema.libraries).where(eq(schema.libraries.id, intParam(req.params.id))).get();
    if (!row) return res.status(404).json({ error: 'Not found' });
    db.update(schema.libraries).set({ lastVisitedAt: Date.now() }).where(eq(schema.libraries.id, row.id)).run();
    res.json(libraryWithStats(row));
  }),
);

// No zod default for type: the column defaults to 'mixed', and zod 4 would fill a default into the
// partial PATCH schema too, so a rename would reset the library's type.
const libraryBodySchema = z.object({
  name: z.string().min(1).max(120),
  type: z.enum(LIBRARY_TYPES).optional(),
});

const libraryPatchSchema = libraryBodySchema
  .partial()
  .extend({ thumbnailMediaId: z.number().int().nullable().optional() });

/** New libraries land at the bottom of the list. */
function nextSortOrder(): number {
  const row = sqlite.query('SELECT COALESCE(MAX(sort_order), 0) + 1 AS n FROM libraries').get() as { n: number };
  return row.n;
}

librariesRouter.post(
  '/api/libraries',
  wrap(async (req, res) => {
    const body = libraryBodySchema.parse(req.body);
    const row = db
      .insert(schema.libraries)
      .values({
        name: body.name,
        type: body.type,
        createdAt: Date.now(),
        sortOrder: nextSortOrder(),
      })
      .returning()
      .get();
    res.status(201).json(libraryWithStats(row));
  }),
);

// Persist a full display order: the client sends every library id in the order it wants.
librariesRouter.put(
  '/api/libraries/order',
  wrap(async (req, res) => {
    const { ids } = z.object({ ids: z.array(z.number().int()).min(1) }).parse(req.body);
    db.transaction((tx) => {
      ids.forEach((id, i) => tx.update(schema.libraries).set({ sortOrder: i + 1 }).where(eq(schema.libraries.id, id)).run());
    });
    res.json(librariesInOrder().map(libraryWithStats));
  }),
);

librariesRouter.patch(
  '/api/libraries/:id',
  wrap(async (req, res) => {
    const id = intParam(req.params.id);
    const body = libraryPatchSchema.parse(req.body);
    if (!Object.keys(body).length) return res.status(400).json({ error: 'Nothing to update' });
    const row = db.update(schema.libraries).set(body).where(eq(schema.libraries.id, id)).returning().get();
    if (!row) return res.status(404).json({ error: 'Not found' });
    res.json(libraryWithStats(row));
  }),
);

librariesRouter.delete(
  '/api/libraries/:id',
  wrap(async (req, res) => {
    const id = intParam(req.params.id);
    // The folders go first, so a scan running meanwhile can't add rows back (ownerExists), and the
    // library last: if the server stops halfway, it is still there to delete again.
    db.delete(schema.folders).where(eq(schema.folders.libraryId, id)).run();
    for (;;) {
      const mediaRows = db
        .select({ id: schema.media.id, path: schema.media.path, source: schema.media.source })
        .from(schema.media)
        .where(eq(schema.media.libraryId, id))
        .all();
      // Checked again after each pass: an upload can land while the rows go in steps.
      if (!mediaRows.length) break;
      await removeMediaRows(mediaRows.map((m) => m.id));
      for (const m of mediaRows) if (m.source === 'upload') fs.rm(m.path, { force: true }, () => {});
    }
    db.transaction((tx) => {
      tx.delete(schema.jobSchedules).where(eq(schema.jobSchedules.libraryId, id)).run();
      tx.delete(schema.libraries).where(eq(schema.libraries.id, id)).run();
    });
    res.json({ ok: true });
  }),
);

const folderBodySchema = z.object({ path: z.string().min(1) });

/** Attach a folder to a library, reusing an already-attached row if one exists at that exact path. */
export function attachFolder(
  libraryId: number,
  folderPath: string,
): { folder: typeof schema.folders.$inferSelect; created: boolean } {
  const existing = db
    .select()
    .from(schema.folders)
    .where(and(eq(schema.folders.libraryId, libraryId), eq(schema.folders.path, folderPath)))
    .get();
  if (existing) return { folder: existing, created: false };
  const folder = db
    .insert(schema.folders)
    .values({ libraryId, path: folderPath, status: 'pending', createdAt: Date.now() })
    .returning()
    .get();
  return { folder, created: true };
}

/**
 * Why `folderPath` can't be attached to the library, or null when it can. A file belongs to one library,
 * so a folder two of them share would stay empty in one, and deleting the other would take its likes and
 * tags along.
 */
export function sharedFolder(libraryId: number, folderPath: string): string | null {
  const shared = db
    .select({ name: schema.libraries.name, path: schema.folders.path })
    .from(schema.folders)
    .innerJoin(schema.libraries, eq(schema.libraries.id, schema.folders.libraryId))
    .where(ne(schema.folders.libraryId, libraryId))
    .all()
    .find((f) => isUnder(folderPath, f.path) || isUnder(f.path, folderPath));
  return shared ? `The library "${shared.name}" already covers ${shared.path}` : null;
}

librariesRouter.post(
  '/api/libraries/:id/folders',
  wrap(async (req, res) => {
    const libraryId = intParam(req.params.id);
    const lib = db.select().from(schema.libraries).where(eq(schema.libraries.id, libraryId)).get();
    if (!lib) return res.status(404).json({ error: 'Library not found' });
    const folderPath = path.resolve(folderBodySchema.parse(req.body).path);
    if (!fs.existsSync(folderPath) || !fs.statSync(folderPath).isDirectory()) {
      return res.status(400).json({ error: `Not a directory: ${folderPath}` });
    }
    const shared = sharedFolder(libraryId, folderPath);
    if (shared) return res.status(409).json({ error: shared });
    const { folder, created } = attachFolder(libraryId, folderPath);
    if (!created) return res.status(409).json({ error: 'Folder already attached' });
    res.status(201).json(publicFolder(folder));
  }),
);

librariesRouter.delete(
  '/api/folders/:id',
  wrap(async (req, res) => {
    const id = intParam(req.params.id);
    const folder = db.select().from(schema.folders).where(eq(schema.folders.id, id)).get();
    if (!folder) return res.status(404).json({ error: 'Not found' });
    // Remove indexed media that lives under this folder root, except what another folder of the
    // library still covers: one nested inside this one, or one this folder is nested inside.
    const others = db
      .select({ path: schema.folders.path })
      .from(schema.folders)
      .where(and(eq(schema.folders.libraryId, folder.libraryId), ne(schema.folders.id, id)))
      .all();
    const mine = () =>
      db
        .select({ id: schema.media.id, path: schema.media.path })
        .from(schema.media)
        .where(and(eq(schema.media.libraryId, folder.libraryId), eq(schema.media.source, 'folder')))
        .all()
        .filter((m) => isUnder(m.path, folder.path) && !others.some((other) => isUnder(m.path, other.path)))
        .map((m) => m.id);
    // Checked again after each pass, as a scan running meanwhile can add rows back until the folder is
    // gone. The folder goes last: if the server stops halfway, it is still there to remove again.
    for (let ids = mine(); ids.length; ids = mine()) await removeMediaRows(ids);
    db.delete(schema.folders).where(eq(schema.folders.id, id)).run();
    res.json({ ok: true });
  }),
);

librariesRouter.post(
  '/api/libraries/:id/scan',
  wrap(async (req, res) => {
    const job = enqueueScanJob(intParam(req.params.id));
    res.json({ job });
  }),
);

// Serve a library's custom cover image (if set).
librariesRouter.get(
  '/api/libraries/:id/cover',
  wrap(async (req, res) => {
    const row = db.select().from(schema.libraries).where(eq(schema.libraries.id, intParam(req.params.id))).get();
    if (!row || !row.customImagePath || !fs.existsSync(row.customImagePath)) {
      return res.status(404).json({ error: 'No custom cover' });
    }
    // Sandboxed and unsniffed, so a cover uploaded before only images were accepted (an .html or
    // .svg) can't run script on the app's origin if opened directly. <img> tags are unaffected.
    res.set({ 'X-Content-Type-Options': 'nosniff', 'Content-Security-Policy': 'sandbox' });
    sendPrivate(res, row.customImagePath, 'max-age=3600');
  }),
);

// Upload a custom cover image (multipart). Overrides the auto/media cover until removed.
librariesRouter.post(
  '/api/libraries/:id/cover',
  wrap(async (req, res) => {
    const id = intParam(req.params.id);
    const lib = db.select().from(schema.libraries).where(eq(schema.libraries.id, id)).get();
    if (!lib) return res.status(404).json({ error: 'Not found' });

    const file = (await readFormData(req)).get('file');
    if (!file || typeof file === 'string') return res.status(400).json({ error: 'No file provided' });

    // Only extensions the library itself indexes as images: the file is served back with a type
    // picked from its extension, and an .html or .svg would run script on the app's origin.
    const ext = (path.extname(file.name || '') || '.jpg').toLowerCase();
    if (!IMAGE_EXTS.has(ext)) return res.status(400).json({ error: 'The cover must be an image' });
    const dest = path.join(UPLOADS_DIR, `cover-${id}-${crypto.randomBytes(4).toString('hex')}${ext}`);
    await fsp.writeFile(dest, Buffer.from(await file.arrayBuffer()));

    // Remove any previous custom cover file.
    if (lib.customImagePath) await fsp.unlink(lib.customImagePath).catch(() => {});
    const row = db
      .update(schema.libraries)
      .set({ customImagePath: dest })
      .where(eq(schema.libraries.id, id))
      .returning()
      .get();
    res.json(libraryWithStats(row));
  }),
);

// Remove the custom cover, re-enabling the auto/media cover.
librariesRouter.delete(
  '/api/libraries/:id/cover',
  wrap(async (req, res) => {
    const id = intParam(req.params.id);
    const lib = db.select().from(schema.libraries).where(eq(schema.libraries.id, id)).get();
    if (!lib) return res.status(404).json({ error: 'Not found' });
    if (lib.customImagePath) await fsp.unlink(lib.customImagePath).catch(() => {});
    const row = db
      .update(schema.libraries)
      .set({ customImagePath: null })
      .where(eq(schema.libraries.id, id))
      .returning()
      .get();
    res.json(libraryWithStats(row));
  }),
);
