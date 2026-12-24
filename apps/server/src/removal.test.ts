import { expect, test } from 'bun:test';
import fs from 'node:fs';
import path from 'node:path';
import { eq } from 'drizzle-orm';
import { useTestConfig } from './testConfig';

const dataDir = useTestConfig('removal', { port: 18779 });
const BASE = 'http://localhost:18779';

const { db, schema } = await import('./db');
await import('./index'); // starts listening on PORT

function addLibrary(name: string) {
  return db.insert(schema.libraries).values({ name, createdAt: Date.now() }).returning().get();
}

function addMedia(libraryId: number, filename: string, tagNames: string[]) {
  const item = db
    .insert(schema.media)
    .values({
      libraryId,
      source: 'upload',
      path: `/tmp/removal-${filename}`,
      filename,
      type: 'image',
      createdAt: Date.now(),
    })
    .returning()
    .get();
  for (const name of tagNames) {
    const tag =
      db.select().from(schema.tags).where(eq(schema.tags.name, name)).get() ??
      db.insert(schema.tags).values({ name }).returning().get();
    db.insert(schema.mediaTags).values({ mediaId: item.id, tagId: tag.id }).run();
  }
  db.run(`UPDATE tags SET usage_count = (SELECT COUNT(*) FROM media_tags WHERE tag_id = tags.id)`);
  return item;
}

const usage = (name: string) => db.select().from(schema.tags).where(eq(schema.tags.name, name)).get()!.usageCount;

test('deleting media updates tag usage counts and clears a library cover pointing at it', async () => {
  const lib = addLibrary('delete-one');
  const a = addMedia(lib.id, 'a.png', ['only_on_a', 'shared']);
  addMedia(lib.id, 'b.png', ['shared']);
  db.update(schema.libraries).set({ thumbnailMediaId: a.id }).where(eq(schema.libraries.id, lib.id)).run();
  expect(usage('only_on_a')).toBe(1);
  expect(usage('shared')).toBe(2);

  const res = await fetch(`${BASE}/api/media/${a.id}`, { method: 'DELETE' });
  expect(res.status).toBe(200);

  // A stale count kept "only_on_a" in the tag sidebar, leading to an empty result set.
  expect(usage('only_on_a')).toBe(0);
  expect(usage('shared')).toBe(1);
  expect(db.select().from(schema.libraries).where(eq(schema.libraries.id, lib.id)).get()!.thumbnailMediaId).toBeNull();
  const tags = (await (await fetch(`${BASE}/api/tags?q=only_on_a`)).json()) as unknown[];
  expect(tags).toHaveLength(0);
});

test('batch delete updates tag usage counts', async () => {
  const lib = addLibrary('delete-batch');
  const a = addMedia(lib.id, 'batch-a.png', ['batch_tag']);
  const b = addMedia(lib.id, 'batch-b.png', ['batch_tag']);
  expect(usage('batch_tag')).toBe(2);
  await fetch(`${BASE}/api/media/delete-batch`, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ ids: [a.id, b.id] }),
  });
  expect(usage('batch_tag')).toBe(0);
});

test('deleting a library removes its media, tag links and job schedules', async () => {
  const lib = addLibrary('delete-lib');
  const a = addMedia(lib.id, 'lib-a.png', ['lib_tag']);
  db.insert(schema.jobSchedules)
    .values({ jobType: 'scan', libraryId: lib.id, mode: 'interval', intervalMinutes: 60, useGlobal: 0 })
    .run();

  const res = await fetch(`${BASE}/api/libraries/${lib.id}`, { method: 'DELETE' });
  expect(res.status).toBe(200);

  expect(db.select().from(schema.media).where(eq(schema.media.id, a.id)).get()).toBeUndefined();
  expect(db.select().from(schema.mediaTags).where(eq(schema.mediaTags.mediaId, a.id)).all()).toHaveLength(0);
  // A leftover schedule re-armed an interval timer that tried to scan the deleted library forever.
  expect(db.select().from(schema.jobSchedules).where(eq(schema.jobSchedules.libraryId, lib.id)).all()).toHaveLength(0);
  expect(usage('lib_tag')).toBe(0);
});

test('library tag autocomplete reflects every tag edit and delete since the last keystroke', async () => {
  const lib = addLibrary('autocomplete');
  const a = addMedia(lib.id, 'auto-a.png', []);
  const b = addMedia(lib.id, 'auto-b.png', []);
  const send = (url: string, method: string, body: unknown) =>
    fetch(BASE + url, { method, headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) });
  const suggest = async () =>
    ((await (await fetch(`${BASE}/api/tags?libraryId=${lib.id}&q=auto_`)).json()) as { name: string; count: number }[]).map(
      (t) => `${t.name}:${t.count}`,
    );

  expect(await suggest()).toEqual([]);
  await send(`/api/media/${a.id}/tags`, 'PATCH', { add: ['auto_one', 'auto_two'] });
  expect(await suggest()).toEqual(['auto_one:1', 'auto_two:1']);
  await send('/api/media/tags-batch', 'POST', { ids: [a.id, b.id], add: ['auto_two'] });
  expect(await suggest()).toEqual(['auto_two:2', 'auto_one:1']);
  await send(`/api/media/${a.id}/tags`, 'PATCH', { remove: ['auto_one'] });
  expect(await suggest()).toEqual(['auto_two:2']);
  await fetch(`${BASE}/api/media/${b.id}`, { method: 'DELETE' });
  expect(await suggest()).toEqual(['auto_two:1']);
});

/** A library with `/root` and `/root/nested` attached and one indexed file in each. */
function nestedLibrary(name: string) {
  const lib = addLibrary(name);
  const root = `/tmp/removal-${name}`;
  const folder = (folderPath: string) =>
    db.insert(schema.folders).values({ libraryId: lib.id, path: folderPath, createdAt: Date.now() }).returning().get();
  const file = (filePath: string) =>
    db
      .insert(schema.media)
      .values({
        libraryId: lib.id,
        source: 'folder',
        path: filePath,
        filename: path.basename(filePath),
        type: 'image',
        createdAt: Date.now(),
      })
      .returning()
      .get();
  return {
    outer: folder(root),
    inner: folder(`${root}/nested`),
    outerFile: file(`${root}/top.png`),
    innerFile: file(`${root}/nested/deep.png`),
  };
}

const mediaExists = (id: number) => !!db.select().from(schema.media).where(eq(schema.media.id, id)).get();

test('detaching a folder keeps media under a nested folder that is still attached', async () => {
  const { outer, outerFile, innerFile } = nestedLibrary('detach-outer');
  expect((await fetch(`${BASE}/api/folders/${outer.id}`, { method: 'DELETE' })).status).toBe(200);
  expect(mediaExists(outerFile.id)).toBe(false);
  expect(mediaExists(innerFile.id)).toBe(true);
});

test('a folder that holds, or lies in, one of another library is refused by hand and by the downloader', async () => {
  const { outer } = nestedLibrary('shared');
  const other = db.insert(schema.libraries).values({ name: 'other', createdAt: Date.now() }).returning().get();
  const send = (url: string, body: object) =>
    fetch(BASE + url, { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) });
  const above = path.join(dataDir, 'shared-parent');
  fs.mkdirSync(path.join(above, 'taken'), { recursive: true });
  db.update(schema.folders).set({ path: path.join(above, 'taken') }).where(eq(schema.folders.id, outer.id)).run();
  for (const folder of [above, path.join(above, 'taken')]) {
    expect((await send(`/api/libraries/${other.id}/folders`, { path: folder })).status).toBe(409);
    const batch = { libraryId: other.id, folderPath: folder, urls: ['https://example.com/a'] };
    expect((await send('/api/downloader/batches', batch)).status).toBe(409);
  }
  expect(db.select().from(schema.folders).where(eq(schema.folders.libraryId, other.id)).all()).toEqual([]);
});

test('detaching a nested folder keeps its media, which the outer folder still covers', async () => {
  const { inner, outerFile, innerFile } = nestedLibrary('detach-inner');
  expect((await fetch(`${BASE}/api/folders/${inner.id}`, { method: 'DELETE' })).status).toBe(200);
  expect(mediaExists(outerFile.id)).toBe(true);
  expect(mediaExists(innerFile.id)).toBe(true);
});
