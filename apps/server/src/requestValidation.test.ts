import { expect, test } from 'bun:test';
import fs from 'node:fs';
import path from 'node:path';
import sharp from 'sharp';
import { useTestConfig } from './testConfig';

useTestConfig('validation', { port: 18780 });
const BASE = 'http://localhost:18780';

const { db, sqlite, schema } = await import('./db');
const { DOWNLOADER_COOKIES_DIR, DOWNLOADER_DIR } = await import('./lib/config');
await import('./index');

const send = (method: string, url: string, body: unknown) =>
  fetch(BASE + url, { method, headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) });

test('an uploaded cookie file cannot be written outside the cookies folder', async () => {
  const form = new FormData();
  form.append('files', new File(['# Netscape HTTP Cookie File'], '../../../escaped.txt'));
  const res = await fetch(BASE + '/api/downloader/cookies', { method: 'POST', body: form });
  expect(res.status).toBe(201);

  const row = db.select().from(schema.downloadCookies).get()!;
  expect(path.dirname(row.storedPath)).toBe(DOWNLOADER_COOKIES_DIR);
  expect(fs.existsSync(row.storedPath)).toBe(true);
  expect(fs.existsSync(path.join(DOWNLOADER_DIR, 'escaped.txt'))).toBe(false);
});

test('adding a deleted media id to a board skips it instead of failing the whole add', async () => {
  const lib = db.insert(schema.libraries).values({ name: 'lib', createdAt: Date.now() }).returning().get();
  const media = db
    .insert(schema.media)
    .values({
      libraryId: lib.id,
      source: 'upload',
      path: '/tmp/kept.png',
      filename: 'kept.png',
      type: 'image',
      createdAt: Date.now(),
    })
    .returning()
    .get();
  const board = (await (await send('POST', '/api/boards', { name: 'b' })).json()) as { id: number };

  const res = await send('POST', `/api/boards/${board.id}/media`, { mediaIds: [media.id, 999_999] });
  expect(res.status).toBe(200);
  expect(((await res.json()) as { itemCount: number }).itemCount).toBe(1);

  const removed = await send('POST', `/api/boards/${board.id}/media/remove-batch`, { mediaIds: [media.id, 999_999] });
  expect(((await removed.json()) as { itemCount: number }).itemCount).toBe(0);
});

test('a settings patch with one unknown key changes nothing', async () => {
  const before = sqlite.query(`SELECT value FROM settings WHERE key = 'accent_color'`).get() as {
    value: string;
  } | null;
  const res = await send('PATCH', '/api/settings', { accent_color: '#123456', not_a_setting: '1' });
  expect(res.status).toBe(400);
  const after = sqlite.query(`SELECT value FROM settings WHERE key = 'accent_color'`).get() as { value: string } | null;
  expect(after?.value).toBe(before?.value);
});

test('tag search treats _ and % as literal characters', async () => {
  const lib = db.insert(schema.libraries).values({ name: 'tags', createdAt: Date.now() }).returning().get();
  const media = db
    .insert(schema.media)
    .values({
      libraryId: lib.id,
      source: 'upload',
      path: '/tmp/tagged.png',
      filename: 'tagged.png',
      type: 'image',
      createdAt: Date.now(),
    })
    .returning()
    .get();
  await send('PATCH', `/api/media/${media.id}/tags`, { add: ['long_hair', 'longxhair', '100%_done'] });

  const names = async (url: string) =>
    ((await (await fetch(BASE + url)).json()) as { name: string }[]).map((t) => t.name).sort();
  for (const scope of ['', `&libraryId=${lib.id}`]) {
    expect(await names(`/api/tags?q=long_h${scope}`)).toEqual(['long_hair']);
    expect(await names(`/api/tags?q=${encodeURIComponent('0%_')}${scope}`)).toEqual(['100%_done']);
  }
});

test('attaching the same folder twice is refused', async () => {
  const lib = db.insert(schema.libraries).values({ name: 'folders', createdAt: Date.now() }).returning().get();
  const dir = fs.mkdtempSync(path.join(DOWNLOADER_DIR, 'folder-'));
  expect((await send('POST', `/api/libraries/${lib.id}/folders`, { path: dir })).status).toBe(201);
  expect((await send('POST', `/api/libraries/${lib.id}/folders`, { path: dir })).status).toBe(409);
});

test('system info reports the thumbnail folder size', async () => {
  const { THUMBS_DIR } = await import('./lib/config');
  fs.writeFileSync(path.join(THUMBS_DIR, 'size-probe.webp'), Buffer.alloc(1234));
  const info = (await (await fetch(BASE + '/api/system')).json()) as { thumbBytes: number };
  expect(info.thumbBytes).toBeGreaterThanOrEqual(1234);
});

test('an upload into a library that does not exist is a 404 and indexes nothing', async () => {
  const png = await sharp({ create: { width: 2, height: 2, channels: 3, background: '#f00' } }).png().toBuffer();
  const form = new FormData();
  form.append('libraryId', '999999');
  form.append('files', new File([png], 'orphan.png'));
  const res = await fetch(BASE + '/api/uploads', { method: 'POST', body: form });
  expect(res.status).toBe(404);
  expect(sqlite.query(`SELECT COUNT(*) AS c FROM media WHERE library_id = 999999`).get()).toEqual({ c: 0 });
});

test('a library patch with nothing to change, or a fractional cover id, is a 400', async () => {
  const lib = db.insert(schema.libraries).values({ name: 'patch-me', createdAt: Date.now() }).returning().get();
  expect((await send('PATCH', `/api/libraries/${lib.id}`, {})).status).toBe(400);
  expect((await send('PATCH', `/api/libraries/${lib.id}`, { thumbnailMediaId: 1.5 })).status).toBe(400);
  const renamed = await send('PATCH', `/api/libraries/${lib.id}`, { name: 'patched' });
  expect(((await renamed.json()) as { name: string }).name).toBe('patched');
});

test('a new library is mixed unless it says otherwise', async () => {
  expect(await (await send('POST', '/api/libraries', { name: 'plain' })).json()).toMatchObject({ type: 'mixed' });
  expect(await (await send('POST', '/api/libraries', { name: 'vids', type: 'video' })).json()).toMatchObject({
    type: 'video',
  });
});

test('renaming a library leaves its type alone', async () => {
  const lib = db
    .insert(schema.libraries)
    .values({ name: 'videos', type: 'video', createdAt: Date.now() })
    .returning()
    .get();
  const res = await send('PATCH', `/api/libraries/${lib.id}`, { name: 'clips' });
  expect(await res.json()).toMatchObject({ name: 'clips', type: 'video' });
});

test('a cursor that is not a list of plain values is a 400', async () => {
  const cursor = (value: unknown) => Buffer.from(JSON.stringify(value)).toString('base64url');
  const list = (c: string) => fetch(`${BASE}/api/media?cursor=${c}`);
  expect((await list(cursor([{ a: 1 }, 1]))).status).toBe(400);
  expect((await list(cursor('ab'))).status).toBe(400);
  expect((await list(cursor([0, 0]))).status).toBe(200);
  expect((await fetch(`${BASE}/api/discover?cursor=${cursor(['a', 1, 1])}`)).status).toBe(400);
});

test('a library cover must be an image, so nothing active is served from the app origin', async () => {
  const lib = db.insert(schema.libraries).values({ name: 'cover', createdAt: Date.now() }).returning().get();
  const upload = (file: File) => {
    const form = new FormData();
    form.append('file', file);
    return fetch(`${BASE}/api/libraries/${lib.id}/cover`, { method: 'POST', body: form });
  };

  for (const name of ['cover.html', 'cover.svg']) {
    expect((await upload(new File(['<script>alert(1)</script>'], name))).status).toBe(400);
  }
  expect((await fetch(`${BASE}/api/libraries/${lib.id}/cover`)).status).toBe(404);

  const png = await sharp({ create: { width: 4, height: 4, channels: 3, background: '#000' } }).png().toBuffer();
  expect((await upload(new File([png], 'cover.png'))).status).toBe(200);
  const served = await fetch(`${BASE}/api/libraries/${lib.id}/cover`);
  expect(served.headers.get('content-type')).toBe('image/png');
  expect(served.headers.get('content-security-policy')).toBe('sandbox');
});

test('a folder inside or around one of another library is refused, naming it', async () => {
  const [a, b] = ['holder', 'newcomer'].map((name) =>
    db.insert(schema.libraries).values({ name, createdAt: Date.now() }).returning().get(),
  );
  const dir = fs.mkdtempSync(path.join(DOWNLOADER_DIR, 'shared-'));
  const inner = path.join(dir, 'inner');
  fs.mkdirSync(inner);
  expect((await send('POST', `/api/libraries/${a.id}/folders`, { path: inner })).status).toBe(201);
  for (const taken of [inner, dir]) {
    const res = await send('POST', `/api/libraries/${b.id}/folders`, { path: taken });
    expect(res.status).toBe(409);
    expect(((await res.json()) as { error: string }).error).toContain('"holder"');
  }
  // Inside the same library it is fine.
  expect((await send('POST', `/api/libraries/${a.id}/folders`, { path: dir })).status).toBe(201);
});

test('a settings value its setting cannot use is refused, and nothing in the request is saved', async () => {
  const before = await (await fetch(BASE + '/api/settings')).json();
  for (const [key, value] of [
    ['accent_color', 'red'],
    ['downloader_concurrency', '99'],
    ['backup_keep', '0'],
    ['gif_as_video', 'yes'],
  ]) {
    const res = await send('PATCH', '/api/settings', { dashboard_hero: '0', [key]: value });
    expect(res.status).toBe(400);
    expect(((await res.json()) as { error: string }).error).toContain(key);
  }
  expect(await (await fetch(BASE + '/api/settings')).json()).toEqual(before);
});

test('another website cannot write, the app and other clients can', async () => {
  const post = (site?: string) =>
    fetch(`${BASE}/api/boards`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json', ...(site ? { 'Sec-Fetch-Site': site } : {}) },
      body: JSON.stringify({ name: `from ${site}` }),
    });
  expect((await post('cross-site')).status).toBe(403);
  for (const site of ['same-origin', 'none', undefined]) expect((await post(site)).status).toBe(201);
  expect((await fetch(`${BASE}/api/health`, { headers: { 'Sec-Fetch-Site': 'cross-site' } })).status).toBe(200);

  // Another app on this machine, on a port of its own: it can send a form, not JSON.
  const neighbour = (headers: Record<string, string>) =>
    fetch(`${BASE}/api/system/cleanup`, { method: 'POST', headers: { 'Sec-Fetch-Site': 'same-site', ...headers } });
  expect((await neighbour({ 'Content-Type': 'text/plain' })).status).toBe(403);
  expect((await neighbour({ 'X-Sakuya': '1' })).status).toBe(200);

  // Over plain http on a network address browsers send an Origin and no Sec-Fetch-Site.
  const plain = (headers: Record<string, string>) =>
    fetch(`${BASE}/api/system/clear-thumbnails`, { method: 'POST', headers }).then((r) => r.status);
  expect(await plain({ Origin: 'http://elsewhere.example', 'Content-Type': 'text/plain' })).toBe(403);
  expect(await plain({ Origin: 'http://192.168.1.5:3777', 'X-Sakuya': '1' })).toBe(200);
  expect(await plain({})).toBe(200);
});

test('asking for something that is not there, or in a shape that makes no sense, is never a server error', async () => {
  for (const [method, url, body, status] of [
    ['POST', '/api/libraries/999999/scan', {}, 404],
    ['POST', '/api/downloader/items/999999/pause', {}, 404],
    ['DELETE', '/api/downloader/items/999999', undefined, 404],
    ['POST', '/api/uploads', { not: 'a form' }, 400],
  ] as const) {
    expect([url, (await send(method, url, body)).status]).toEqual([url, status]);
  }
});
