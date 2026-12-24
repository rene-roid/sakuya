import { expect, spyOn, test } from 'bun:test';
import fs from 'node:fs';
import fsp from 'node:fs/promises';
import path from 'node:path';
import sharp from 'sharp';
import type { MediaDetail, MediaListResponse, TrashPayload } from '@sakuya/shared';
import { useTestConfig, waitForJob } from './testConfig';

const PORT = 18989; // P02
const dataDir = useTestConfig('trash', { port: PORT });
const BASE = `http://localhost:${PORT}`;

const { sqlite } = await import('./db');
const { emptyTrash, finishInterrupted, moveFile, TRASH_DIR } = await import(
  './services/trash'
);
await import('./index');

const root = path.join(dataDir, 'library');
fs.mkdirSync(root);

const send = (method: string, url: string, body?: unknown) =>
  fetch(`${BASE}${url}`, {
    method,
    headers: { 'Content-Type': 'application/json' },
    body: body === undefined ? undefined : JSON.stringify(body),
  });
const getJson = async <T>(url: string): Promise<T> => (await fetch(`${BASE}${url}`)).json() as Promise<T>;

async function writeImage(name: string, color: string) {
  await sharp({ create: { width: 16, height: 16, channels: 3, background: color } })
    .png()
    .toFile(path.join(root, name));
}

const lib = (await (await send('POST', '/api/libraries', { name: 'Trash test' })).json()) as { id: number };
await send('POST', `/api/libraries/${lib.id}/folders`, { path: root });

async function scan() {
  const { job } = (await (await send('POST', `/api/libraries/${lib.id}/scan`)).json()) as { job: { id: number } };
  expect((await waitForJob(job.id)).status).toBe('done');
}

async function listed(): Promise<string[]> {
  const res = await getJson<MediaListResponse>(`/api/media?libraryId=${lib.id}&sort=name&dir=asc`);
  return res.items.map((m) => m.filename);
}

const idOf = (filename: string) =>
  (sqlite.query('SELECT id FROM media WHERE filename = ?').get(filename) as { id: number } | null)?.id;

await writeImage('red.png', '#ff0000');
await writeImage('green.png', '#00ff00');
await writeImage('blue.png', '#0000ff');
await writeImage('grey.png', '#808080');
await scan();

test('the library starts with four scanned images', async () => {
  expect(await listed()).toEqual(['blue.png', 'green.png', 'grey.png', 'red.png']);
});

test('delete moves the file into the trash and restore brings it back with its tags, like and board', async () => {
  const id = idOf('red.png')!;
  await send('PATCH', `/api/media/${id}/tags`, { add: ['crimson', 'sunset'] });
  await send('PATCH', `/api/media/${id}/like`, { liked: true });
  const board = (await (await send('POST', '/api/boards', { name: 'Reds' })).json()) as { id: number };
  await send('POST', `/api/boards/${board.id}/media`, { mediaIds: [id] });
  const thumb = path.join(dataDir, 'thumbnails', `${id}.webp`);
  expect(fs.existsSync(thumb)).toBe(true);
  const transcode = path.join(dataDir, 'transcodes', `${id}.mp4`);
  fs.writeFileSync(transcode, 'transcoded');

  expect((await send('DELETE', `/api/media/${id}`)).status).toBe(200);
  expect(fs.existsSync(transcode)).toBe(false);

  expect(fs.existsSync(path.join(root, 'red.png'))).toBe(false);
  expect(fs.existsSync(thumb)).toBe(false);
  expect(await listed()).toEqual(['blue.png', 'green.png', 'grey.png']);
  const trash = await getJson<TrashPayload>('/api/trash');
  expect(trash.count).toBe(1);
  expect(trash.retentionDays).toBe(30);
  const [item] = trash.items;
  expect(item).toMatchObject({
    mediaId: id,
    filename: 'red.png',
    type: 'image',
    libraryName: 'Trash test',
    originalPath: path.join(root, 'red.png'),
  });
  expect(item.expiresAt - item.trashedAt).toBe(30 * 86_400_000);
  expect(trash.totalBytes).toBe(item.sizeBytes);
  expect(item.sizeBytes).toBe(fs.statSync(path.join(TRASH_DIR, fs.readdirSync(TRASH_DIR)[0], 'red.png')).size);
  expect((await fetch(`${BASE}/api/trash/${item.id}/thumb`)).headers.get('content-type')).toContain('image/webp');

  const restored = await (await send('POST', `/api/trash/${item.id}/restore`)).json();
  expect(restored).toEqual({ ok: true, mediaId: id, path: path.join(root, 'red.png'), renamed: false });

  expect(fs.existsSync(path.join(root, 'red.png'))).toBe(true);
  expect(fs.existsSync(thumb)).toBe(true);
  expect(fs.readFileSync(transcode, 'utf8')).toBe('transcoded');
  expect(await listed()).toEqual(['blue.png', 'green.png', 'grey.png', 'red.png']);
  const detail = await getJson<MediaDetail>(`/api/media/${id}`);
  expect(detail.tags.map((t) => t.name).sort()).toEqual(['crimson', 'sunset']);
  expect(detail.liked).toBe(true);
  expect(detail.boards.map((b) => b.name)).toEqual(['Reds']);
  expect(sqlite.query('SELECT thumbnail_path AS t FROM media WHERE id = ?').get(id)).toEqual({ t: thumb });
  const usage = sqlite.query(`SELECT usage_count AS c FROM tags WHERE name = 'crimson'`).get() as { c: number };
  expect(usage.c).toBe(1);
  expect((await getJson<TrashPayload>('/api/trash')).count).toBe(0);
  expect(fs.readdirSync(TRASH_DIR)).toEqual([]);
});

test('a rescan does not re-add a trashed file', async () => {
  const id = idOf('blue.png')!;
  await send('POST', '/api/media/delete-batch', { ids: [id] });
  await scan();
  expect(await listed()).toEqual(['green.png', 'grey.png', 'red.png']);
  const [item] = (await getJson<TrashPayload>('/api/trash')).items;
  expect(item.filename).toBe('blue.png');
});

test('a file now at the original path makes restore bring the item back under a new name', async () => {
  const [item] = (await getJson<TrashPayload>('/api/trash')).items;
  await writeImage('blue.png', '#0000aa');

  const res = await send('POST', `/api/trash/${item.id}/restore`);
  expect(await res.json()).toEqual({
    ok: true,
    mediaId: item.mediaId,
    path: path.join(root, 'blue (restored).png'),
    renamed: true,
  });
  expect(fs.existsSync(path.join(root, 'blue.png'))).toBe(true);
  expect(fs.existsSync(path.join(root, 'blue (restored).png'))).toBe(true);
  await scan();
  expect(await listed()).toEqual(['blue (restored).png', 'blue.png', 'green.png', 'grey.png', 'red.png']);
});

test('restore answers 409 with the path when the original folder is gone, and the item stays', async () => {
  const sub = path.join(root, 'sub');
  fs.mkdirSync(sub);
  await sharp({ create: { width: 16, height: 16, channels: 3, background: '#ffff00' } })
    .png()
    .toFile(path.join(sub, 'yellow.png'));
  await scan();
  await send('DELETE', `/api/media/${idOf('yellow.png')}`);
  fs.rmdirSync(sub);
  const [item] = (await getJson<TrashPayload>('/api/trash')).items;

  const res = await send('POST', `/api/trash/${item.id}/restore`);
  expect(res.status).toBe(409);
  expect(await res.json()).toEqual({ error: `The folder ${sub} no longer exists` });
  expect((await getJson<TrashPayload>('/api/trash')).items.map((i) => i.filename)).toEqual(['yellow.png']);

  const gone = await (await send('DELETE', `/api/trash/${item.id}`)).json();
  expect(gone).toEqual({ ok: true, removed: 1, freedBytes: item.sizeBytes });
  expect((await getJson<TrashPayload>('/api/trash')).count).toBe(0);
});

test('a file that cannot be moved keeps its row and is reported as failed', async () => {
  if (process.getuid?.() === 0) return; // root ignores the read-only bit
  const locked = path.join(root, 'locked');
  fs.mkdirSync(locked);
  await sharp({ create: { width: 16, height: 16, channels: 3, background: '#00ffff' } })
    .png()
    .toFile(path.join(locked, 'cyan.png'));
  await scan();
  const id = idOf('cyan.png')!;
  fs.chmodSync(locked, 0o555);
  try {
    const res = (await (await send('POST', '/api/media/delete-batch', { ids: [id] })).json()) as {
      deleted: number;
      failed: { id: number; error: string }[];
    };
    expect(res.deleted).toBe(0);
    expect(res.failed).toHaveLength(1);
    expect(res.failed[0].id).toBe(id);
    expect(res.failed[0].error).toStartWith('Could not move to trash: ');
    expect(idOf('cyan.png')).toBe(id);
    expect(fs.existsSync(path.join(locked, 'cyan.png'))).toBe(true);
    expect((await getJson<TrashPayload>('/api/trash')).count).toBe(0);
  } finally {
    fs.chmodSync(locked, 0o755);
  }
});

test('cleanup purges only items trashed more than 30 days ago', async () => {
  await send('POST', '/api/media/delete-batch', { ids: [idOf('green.png'), idOf('grey.png')] });
  const DAY = 86_400_000;
  sqlite.query(`UPDATE trash SET trashed_at = ? WHERE filename = 'green.png'`).run(Date.now() - 31 * DAY);
  sqlite.query(`UPDATE trash SET trashed_at = ? WHERE filename = 'grey.png'`).run(Date.now() - 29 * DAY);

  const result = (await (await send('POST', '/api/system/cleanup')).json()) as { purgedTrash: number };
  expect(result.purgedTrash).toBe(1);
  const trash = await getJson<TrashPayload>('/api/trash');
  expect(trash.items.map((i) => i.filename)).toEqual(['grey.png']);
  expect(fs.readdirSync(TRASH_DIR)).toHaveLength(1);
});

test('empty trash deletes every item and its files', async () => {
  await send('POST', '/api/media/delete-batch', { ids: [idOf('red.png'), idOf('blue.png')] });
  const before = await getJson<TrashPayload>('/api/trash');
  expect(before.items.map((i) => i.filename).sort()).toEqual(['blue.png', 'grey.png', 'red.png']);

  const res = await (await send('DELETE', '/api/trash')).json();
  expect(res).toEqual({ ok: true, removed: 3, freedBytes: before.totalBytes });
  expect(await getJson<TrashPayload>('/api/trash')).toEqual({ items: [], count: 0, totalBytes: 0, retentionDays: 30 });
  expect(fs.readdirSync(TRASH_DIR)).toEqual([]);
  expect(fs.existsSync(path.join(root, 'red.png'))).toBe(false);
});

const exdev = async () => {
  throw Object.assign(new Error('cross-device link not permitted'), { code: 'EXDEV' });
};

test('moveFile copies then unlinks when rename crosses filesystems, keeping the mtime', async () => {
  const from = path.join(dataDir, 'cross-src.bin');
  const to = path.join(dataDir, 'cross-dst.bin');
  fs.writeFileSync(from, 'payload');
  const mtime = new Date('2024-05-01T12:00:00Z');
  fs.utimesSync(from, mtime, mtime);

  await moveFile(from, to, exdev);

  expect(fs.existsSync(from)).toBe(false);
  expect(fs.readFileSync(to, 'utf8')).toBe('payload');
  expect(fs.statSync(to).mtimeMs).toBe(mtime.getTime());
});

test('moveFile leaves the source alone on any other rename error', async () => {
  const from = path.join(dataDir, 'perm-src.bin');
  fs.writeFileSync(from, 'payload');
  const eacces = async () => {
    throw Object.assign(new Error('permission denied'), { code: 'EACCES' });
  };

  await expect(moveFile(from, path.join(dataDir, 'perm-dst.bin'), eacces)).rejects.toThrow('permission denied');
  expect(fs.readFileSync(from, 'utf8')).toBe('payload');
  expect(fs.existsSync(path.join(dataDir, 'perm-dst.bin'))).toBe(false);
});

test('emptying the trash while a bulk delete is still moving files leaves that delete whole', async () => {
  const bulk = path.join(root, 'bulk');
  fs.mkdirSync(bulk);
  const names = Array.from({ length: 120 }, (_, i) => `bulk/b${i}.png`);
  for (const name of names) await writeImage(name, '#445566');
  await scan();
  const ids = names.map((n) => idOf(path.basename(n))!);

  const deleting = send('POST', '/api/media/delete-batch', { ids }).then((r) => r.json());
  const landed = () =>
    fs.existsSync(TRASH_DIR) &&
    fs.readdirSync(TRASH_DIR).some((d) => fs.readdirSync(path.join(TRASH_DIR, d)).some((f) => f.endsWith('.png')));
  while (!landed()) await new Promise((resolve) => setImmediate(resolve));
  expect(sqlite.query('SELECT COUNT(*) AS c FROM trash').get()).toEqual({ c: 0 });
  emptyTrash();

  expect(await deleting).toEqual({ ok: true, deleted: 120, failed: [] });
  const rows = sqlite.query('SELECT trashed_path AS dir, filename FROM trash').all() as { dir: string; filename: string }[];
  expect(rows).toHaveLength(120);
  expect(rows.filter((r) => !fs.existsSync(path.join(TRASH_DIR, r.dir, r.filename)))).toEqual([]);
  const [item] = (await getJson<TrashPayload>('/api/trash')).items;
  expect((await send('POST', `/api/trash/${item.id}/restore`)).status).toBe(200);
  expect(fs.existsSync(path.join(bulk, item.filename))).toBe(true);
  await send('DELETE', '/api/trash');
  // 120 thumbnails take longer than the default 5 s on a busy machine.
}, 30_000);

test('a delete whose database write fails puts the file and its thumbnail and transcode back', async () => {
  await writeImage('orange.png', '#ff8800');
  await scan();
  const id = idOf('orange.png')!;
  const thumb = path.join(dataDir, 'thumbnails', `${id}.webp`);
  const transcode = path.join(dataDir, 'transcodes', `${id}.mp4`);
  fs.writeFileSync(transcode, 'transcoded');
  expect(fs.existsSync(thumb)).toBe(true);
  sqlite.exec(`CREATE TEMP TRIGGER trash_fails BEFORE INSERT ON trash BEGIN SELECT RAISE(ABORT, 'disk full'); END`);
  try {
    expect((await send('DELETE', `/api/media/${id}`)).status).toBe(500);
  } finally {
    sqlite.exec('DROP TRIGGER temp.trash_fails');
  }
  expect(idOf('orange.png')).toBe(id);
  expect(fs.existsSync(path.join(root, 'orange.png'))).toBe(true);
  expect(fs.existsSync(thumb)).toBe(true);
  expect(fs.readFileSync(transcode, 'utf8')).toBe('transcoded');
  expect(fs.readdirSync(TRASH_DIR)).toEqual([]);
});

test('a gallery-dl sidecar goes to the trash with its file and comes back on restore', async () => {
  await writeImage('post.png', '#123456');
  const sidecar = path.join(root, 'post.png.json');
  fs.writeFileSync(sidecar, JSON.stringify({ category: 'danbooru', id: 7, tag_string_artist: 'david_revoy' }));
  await scan();
  const id = idOf('post.png')!;
  expect((await getJson<MediaDetail>(`/api/media/${id}`)).tags.map((t) => `${t.name}:${t.source}`)).toEqual([
    'david_revoy:meta',
  ]);

  expect((await send('DELETE', `/api/media/${id}`)).status).toBe(200);
  expect(fs.existsSync(sidecar)).toBe(false);
  const [item] = (await getJson<TrashPayload>('/api/trash')).items;
  await send('POST', `/api/trash/${item.id}/restore`);
  expect(JSON.parse(fs.readFileSync(sidecar, 'utf8')).tag_string_artist).toBe('david_revoy');
  await scan();
  expect((await getJson<MediaDetail>(`/api/media/${id}`)).tags.map((t) => `${t.name}:${t.source}`)).toEqual([
    'david_revoy:meta',
  ]);
});

test('a delete killed after moving the files is finished at the next start, and can be undone', async () => {
  await writeImage('killed.png', '#0a0b0c');
  fs.writeFileSync(path.join(root, 'killed.png.json'), '{"category":"x"}');
  await scan();
  const id = idOf('killed.png')!;
  await send('PATCH', `/api/media/${id}/tags`, { add: ['kept_tag'] });
  // The state between moving the file and writing its trash row.
  const at = Date.now() - 60_000;
  const entry = path.join(TRASH_DIR, `${at.toString(36)}-${id}`);
  fs.mkdirSync(entry, { recursive: true });
  fs.renameSync(path.join(root, 'killed.png'), path.join(entry, 'killed.png'));
  const leftover = path.join(TRASH_DIR, 'abc123-999999');
  fs.mkdirSync(leftover);

  // Not even a scan that starts first drops the row, and its tags with it.
  await scan();
  expect(idOf('killed.png')).toBeUndefined();
  const [item] = (await getJson<TrashPayload>('/api/trash')).items.filter((i) => i.mediaId === id);
  expect(item.trashedAt).toBe(at);
  expect(fs.existsSync(path.join(root, 'killed.png.json'))).toBe(false);
  expect((await send('POST', `/api/trash/${item.id}/restore`)).status).toBe(200);
  expect(fs.existsSync(path.join(root, 'killed.png.json'))).toBe(true);
  expect((await getJson<MediaDetail>(`/api/media/${id}`)).tags.map((t) => t.name)).toEqual(['kept_tag']);
  expect(fs.existsSync(path.join(dataDir, 'thumbnails', `${id}.webp`))).toBe(true);
  // Nothing in the library claims this one, so it is left for "Empty trash".
  expect(fs.existsSync(leftover)).toBe(true);
  fs.rmdirSync(leftover);
});

test('a tag merged away while its item was in the trash comes back as the tag it was merged into', async () => {
  await writeImage('merged.png', '#0d0e0f');
  await scan();
  const id = idOf('merged.png')!;
  await send('PATCH', `/api/media/${id}/tags`, { add: ['old_name'] });
  await send('DELETE', `/api/media/${id}`);
  expect((await send('POST', '/api/tag-relations/siblings', { from: 'old_name', to: 'new_name' })).status).toBeLessThan(300);
  const item = (await getJson<TrashPayload>('/api/trash')).items.find((i) => i.mediaId === id)!;
  await send('POST', `/api/trash/${item.id}/restore`);
  expect((await getJson<MediaDetail>(`/api/media/${id}`)).tags.map((t) => t.name)).toEqual(['new_name']);
});

test('a copy to another drive only takes the name of the file once it is whole', async () => {
  const from = path.join(dataDir, 'whole-src.bin');
  const to = path.join(dataDir, 'whole-dst.bin');
  fs.writeFileSync(from, 'payload');
  // What a killed server leaves behind: whatever was written so far, under the name it was written to.
  const copyFile = fsp.copyFile;
  const duringCopy: string[] = [];
  const spy = spyOn(fsp, 'copyFile').mockImplementation(async (...args) => {
    await copyFile(...args);
    duringCopy.push(...fs.readdirSync(dataDir).filter((name) => /whole-dst|partial/.test(name)));
  });
  try {
    await moveFile(from, to, exdev);
  } finally {
    spy.mockRestore();
  }
  expect(duringCopy).toHaveLength(1);
  // Hidden, so a scan passes over it.
  expect(duringCopy[0]).toStartWith('.');
  expect(fs.readFileSync(to, 'utf8')).toBe('payload');
  expect(fs.readdirSync(dataDir).filter((name) => /partial/.test(name))).toEqual([]);
});

test('a delete killed while it copied to another drive leaves nothing behind in the trash', async () => {
  await send('DELETE', '/api/trash');
  await writeImage('copying.png', '#0b0c0d');
  await scan();
  const id = idOf('copying.png')!;
  const bytes = fs.readFileSync(path.join(root, 'copying.png'));
  const thumb = path.join(dataDir, 'thumbnails', `${id}.webp`);
  const entry = path.join(TRASH_DIR, `abc124-${id}`);

  // Killed before the copy was whole, by this version or by one that copied under the final name.
  for (const name of ['.unfinished.sakuya-partial', 'copying.png']) {
    fs.mkdirSync(entry);
    fs.writeFileSync(path.join(entry, name), bytes.subarray(0, 20));
    await finishInterrupted();
    expect(fs.existsSync(entry)).toBe(false);
  }

  // Killed by a restore that had yet to tidy up: the thumbnail is still in the entry.
  fs.mkdirSync(path.join(entry, '.derived'), { recursive: true });
  fs.renameSync(thumb, path.join(entry, '.derived', 'thumb.webp'));
  await finishInterrupted();
  expect(fs.existsSync(entry)).toBe(false);
  expect(fs.existsSync(thumb)).toBe(true);

  // Another file has taken the name since: the trashed one is the only copy, so it stays.
  fs.mkdirSync(entry);
  fs.writeFileSync(path.join(entry, 'copying.png'), Buffer.concat([bytes, bytes]));
  await finishInterrupted();
  expect(fs.existsSync(path.join(entry, 'copying.png'))).toBe(true);
  await send('DELETE', '/api/trash');
});

test('a restore killed after moving the file is finished at the next start, tags and all', async () => {
  for (const [name, taken] of [
    ['cut-short.png', false],
    ['cut-taken.png', true],
  ] as const) {
    await writeImage(name, taken ? '#1a2b3c' : '#3c2b1a');
    await scan();
    const id = idOf(name)!;
    await send('PATCH', `/api/media/${id}/tags`, { add: ['kept_tag'] });
    await send('DELETE', `/api/media/${id}`);
    if (taken) await writeImage(name, '#ffffff');
    const item = (await getJson<TrashPayload>('/api/trash')).items.find((i) => i.mediaId === id)!;

    // Nothing after the move gets to run, as when the server is killed right there.
    const restoring = path.join(root, taken ? 'cut-taken (restored).png' : name);
    const rename = fsp.rename;
    const spy = spyOn(fsp, 'rename').mockImplementation(async (from, to) => {
      await rename(from, to);
      if (to === restoring) throw new Error('killed');
    });
    expect((await send('POST', `/api/trash/${item.id}/restore`)).status).toBe(500);
    spy.mockRestore();
    expect(fs.existsSync(restoring)).toBe(true);

    await finishInterrupted();
    expect((await getJson<TrashPayload>('/api/trash')).items.map((i) => i.id)).not.toContain(item.id);
    expect(idOf(path.basename(restoring))).toBe(id);
    expect((await getJson<MediaDetail>(`/api/media/${id}`)).tags.map((t) => t.name)).toEqual(['kept_tag']);
    expect(fs.existsSync(path.join(dataDir, 'thumbnails', `${id}.webp`))).toBe(true);
  }
});

test('a restore killed while it copied back to another drive leaves no half file there', async () => {
  await writeImage('half.png', '#4c5b6a');
  await scan();
  const id = idOf('half.png')!;
  await send('DELETE', `/api/media/${id}`);
  const item = (await getJson<TrashPayload>('/api/trash')).items.find((i) => i.mediaId === id)!;
  const spies = [
    spyOn(fsp, 'rename').mockImplementation(exdev),
    // Nothing gets to clean up after a kill.
    spyOn(fsp, 'copyFile').mockImplementation(async (_from, to) => {
      fs.writeFileSync(String(to), 'half');
      throw new Error('killed');
    }),
    spyOn(fsp, 'rm').mockResolvedValue(undefined),
  ];
  expect((await send('POST', `/api/trash/${item.id}/restore`)).status).toBe(500);
  for (const spy of spies) spy.mockRestore();
  const partials = () => fs.readdirSync(root).filter((name) => name.endsWith('.sakuya-partial'));
  expect(partials()).toHaveLength(1);
  await finishInterrupted();
  expect(partials()).toEqual([]);
  expect((await send('POST', `/api/trash/${item.id}/restore`)).status).toBe(200);
  expect(idOf('half.png')).toBe(id);
});

test('a file whose original is gone by the time its copy is done keeps the copy', async () => {
  const from = path.join(dataDir, 'vanish-src.bin');
  const to = path.join(dataDir, 'vanish-dst.bin');
  fs.writeFileSync(from, 'payload');
  const spy = spyOn(fsp, 'unlink').mockImplementation(async (file) => {
    fs.rmSync(String(file));
    throw Object.assign(new Error('gone'), { code: 'ENOENT' });
  });
  await moveFile(from, to, exdev).finally(() => spy.mockRestore());
  expect(fs.readFileSync(to, 'utf8')).toBe('payload');
});

test('deleting the same item twice in one request makes one trash entry', async () => {
  await send('DELETE', '/api/trash');
  await writeImage('twice.png', '#717273');
  await scan();
  const id = idOf('twice.png')!;
  const res = await (await send('POST', '/api/media/delete-batch', { ids: [id, id] })).json();
  expect(res).toEqual({ ok: true, deleted: 1, failed: [] });
  expect((await getJson<TrashPayload>('/api/trash')).items.map((i) => i.filename)).toEqual(['twice.png']);
});

test.skipIf(process.getuid?.() === 0)('a file the server cannot reach right now is not dropped from the library', async () => {
  const locked = path.join(root, 'unreachable');
  fs.mkdirSync(locked);
  await writeImage('unreachable/far.png', '#818283');
  await scan();
  const id = idOf('far.png')!;
  fs.chmodSync(locked, 0o000);
  try {
    const res = (await (await send('POST', '/api/media/delete-batch', { ids: [id] })).json()) as { failed: { id: number }[] };
    expect(res.failed.map((f) => f.id)).toEqual([id]);
    expect(idOf('far.png')).toBe(id);
  } finally {
    fs.chmodSync(locked, 0o755);
  }
});
