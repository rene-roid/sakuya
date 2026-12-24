import { expect, spyOn, test } from 'bun:test';
import fs from 'node:fs';
import fsp from 'node:fs/promises';
import path from 'node:path';
import sharp from 'sharp';
import { eq } from 'drizzle-orm';
import { useTestConfig } from './testConfig';

// Throwaway data dir before anything opens the real database. No server: the scan job runs
// in-process through the job queue.
const dataDir = useTestConfig('scan');

const { db, sqlite, schema } = await import('./db');
const { run, FFMPEG_PATH } = await import('./lib/run');
(await import('sharp')).default.cache(false); // as index.ts does
const { enqueueScanJob } = await import('./services/scanner');
const { jobEvents } = await import('./services/jobQueue');
const { removeMediaRows } = await import('./services/mediaRemoval');

const root = path.join(dataDir, 'library-root');
const parked = path.join(dataDir, 'library-root-unmounted');

async function writeImage(name: string, color: string) {
  await sharp({ create: { width: 8, height: 8, channels: 3, background: color } })
    .png()
    .toFile(path.join(root, name));
}

async function scan(libraryId = lib.id) {
  const job = enqueueScanJob(libraryId);
  for (;;) {
    const row = db.select().from(schema.jobs).where(eq(schema.jobs.id, job.id)).get()!;
    if (row.status === 'done' || row.status === 'error') return row;
    await Bun.sleep(10);
  }
}

const mediaCount = () => db.select().from(schema.media).where(eq(schema.media.libraryId, lib.id)).all().length;

fs.mkdirSync(root);
await writeImage('a.png', '#ff0000');
await writeImage('b.png', '#00ff00');
// TypeScript, not an MPEG transport stream: must be skipped, not probed and logged as an error.
fs.writeFileSync(path.join(root, 'main.ts'), 'export const x = 1;\n'.repeat(20));
const lib = db.insert(schema.libraries).values({ name: 'scan', createdAt: Date.now() }).returning().get();
const folder = db
  .insert(schema.folders)
  .values({ libraryId: lib.id, path: root, createdAt: Date.now() })
  .returning()
  .get();

test('a scan indexes the folder', async () => {
  const job = await scan();
  expect(job.status).toBe('done');
  expect(job.log).not.toContain('error');
  expect(mediaCount()).toBe(2);
});

test('a scan of an unreachable folder keeps its media instead of pruning everything', async () => {
  // What an unmounted drive or a missing Docker volume looks like from here.
  fs.renameSync(root, parked);
  const job = await scan();
  expect(job.status).toBe('error');
  expect(job.log).toContain('Kept 2 items');
  expect(mediaCount()).toBe(2);
  expect(db.select().from(schema.folders).where(eq(schema.folders.id, folder.id)).get()!.status).toBe('error');

  // An empty mountpoint left behind is the same situation.
  fs.mkdirSync(root);
  expect((await scan()).status).toBe('error');
  expect(mediaCount()).toBe(2);
  fs.rmdirSync(root);
  fs.renameSync(parked, root);
});

test('files deleted from a folder that is still there are pruned', async () => {
  fs.rmSync(path.join(root, 'a.png'));
  const job = await scan();
  expect(job.status).toBe('done');
  expect(job.log).toContain('1 removed');
  expect(mediaCount()).toBe(1);
});

test('replacing every file in a folder still prunes the old ones', async () => {
  fs.rmSync(path.join(root, 'b.png'));
  await writeImage('c.png', '#0000ff');
  const job = await scan();
  expect(job.status).toBe('done');
  expect(mediaCount()).toBe(1);
  expect(db.select().from(schema.media).where(eq(schema.media.libraryId, lib.id)).get()!.filename).toBe('c.png');
});

test.skipIf(process.getuid?.() === 0)('files in a folder the server cannot read are kept', async () => {
  const locked = path.join(root, 'locked');
  fs.mkdirSync(locked);
  await writeImage('locked/d.png', '#ffff00');
  expect((await scan()).status).toBe('done');
  expect(mediaCount()).toBe(2);

  fs.chmodSync(locked, 0o000);
  try {
    await scan();
    expect(mediaCount()).toBe(2);
  } finally {
    fs.chmodSync(locked, 0o755);
  }
  fs.rmSync(locked, { recursive: true });
  await scan();
  expect(mediaCount()).toBe(1);
});

test('an unmounted folder nested inside another folder of the library keeps its media', async () => {
  const inner = path.join(root, 'inner');
  const innerParked = path.join(dataDir, 'inner-unmounted');
  fs.mkdirSync(inner);
  await writeImage('inner/e.png', '#00ffff');
  await writeImage('inner/f.png', '#ff00ff');
  const innerFolder = db
    .insert(schema.folders)
    .values({ libraryId: lib.id, path: inner, createdAt: Date.now() })
    .returning()
    .get();
  const first = await scan();
  expect(first.status).toBe('done');
  expect(first.log).toContain('2 indexed, 1 unchanged');
  expect(mediaCount()).toBe(3);

  fs.renameSync(inner, innerParked);
  fs.mkdirSync(inner);
  const job = await scan();
  expect(job.status).toBe('error');
  expect(job.log).toContain('Kept 2 items');
  expect(mediaCount()).toBe(3);
  expect(db.select().from(schema.folders).where(eq(schema.folders.id, innerFolder.id)).get()!.status).toBe('error');
  expect(db.select().from(schema.folders).where(eq(schema.folders.id, folder.id)).get()!.status).toBe('indexed');
  fs.rmdirSync(inner);
  fs.renameSync(innerParked, inner);
});

test('a folder symlinked inside another folder of the library gets its files indexed', async () => {
  const outer = path.join(dataDir, 'linked-outer');
  const share = path.join(dataDir, 'linked-share');
  fs.mkdirSync(outer);
  fs.mkdirSync(share);
  fs.symlinkSync(share, path.join(outer, 'nas'));
  await sharp({ create: { width: 8, height: 8, channels: 3, background: '#404040' } })
    .png()
    .toFile(path.join(share, 'g.png'));
  const library = db.insert(schema.libraries).values({ name: 'linked', createdAt: Date.now() }).returning().get();
  for (const folderPath of [outer, path.join(outer, 'nas')]) {
    db.insert(schema.folders).values({ libraryId: library.id, path: folderPath, createdAt: Date.now() }).run();
  }

  const job = await scan(library.id);
  expect(job.status).toBe('done');
  const indexed = db.select().from(schema.media).where(eq(schema.media.libraryId, library.id)).all();
  expect(indexed.map((m) => m.path)).toEqual([path.join(outer, 'nas', 'g.png')]);
});

test('scans of one library never run at the same time', async () => {
  for (let i = 0; i < 20; i++) await writeImage(`burst-${i}.png`, `#${(i * 12).toString(16).padStart(2, '0')}8080`);
  const queuedTwice = [enqueueScanJob(lib.id), enqueueScanJob(lib.id)];
  expect(queuedTwice[1].id).toBe(queuedTwice[0].id);

  const status = (id: number) => db.select().from(schema.jobs).where(eq(schema.jobs.id, id)).get()!;
  while (status(queuedTwice[0].id).status === 'queued') await Bun.sleep(1);
  const second = enqueueScanJob(lib.id);
  expect(second.id).not.toBe(queuedTwice[0].id);

  let overlapped = false;
  for (;;) {
    const [a, b] = [status(queuedTwice[0].id), status(second.id)];
    if (a.status === 'running' && b.status === 'running') overlapped = true;
    if (['done', 'error'].includes(a.status) && ['done', 'error'].includes(b.status)) {
      expect(a.log).not.toContain('error');
      expect(b.log).not.toContain('error');
      break;
    }
    await Bun.sleep(1);
  }
  expect(overlapped).toBe(false);
});

/**
 * Scan a fresh library, running `remove` (what the delete-library or
 * detach-folder route does) when the first files are indexed, while the scan is mid-way.
 */
async function scanWhileRemoving(name: string, remove: (libraryId: number, folderId: number) => Promise<void>) {
  const dir = path.join(dataDir, name);
  fs.mkdirSync(dir);
  const files = 24;
  for (let i = 0; i < files; i++) {
    await sharp({ create: { width: 64, height: 64, channels: 3, background: { r: i * 10, g: 0, b: 0 } } })
      .png()
      .toFile(path.join(dir, `${i}.png`));
  }
  const library = db.insert(schema.libraries).values({ name, createdAt: Date.now() }).returning().get();
  const attached = db
    .insert(schema.folders)
    .values({ libraryId: library.id, path: dir, createdAt: Date.now() })
    .returning()
    .get();
  const job = enqueueScanJob(library.id);
  let removedAt = files;
  let removing: Promise<void> | undefined;
  const onJob = (row: { id: number; progress: number }) => {
    if (row.id !== job.id || row.progress < 1) return;
    removedAt = row.progress;
    jobEvents.off('job', onJob);
    removing = remove(library.id, attached.id);
  };
  jobEvents.on('job', onJob);
  for (;;) {
    const row = db.select().from(schema.jobs).where(eq(schema.jobs.id, job.id)).get()!;
    if (row.status === 'done' || row.status === 'error') break;
    await Bun.sleep(10);
  }
  await removing;
  expect(removedAt).toBeLessThan(files);
  return db.select().from(schema.media).where(eq(schema.media.libraryId, library.id)).all().length;
}

const indexedIn = (libraryId: number) =>
  db.select({ id: schema.media.id }).from(schema.media).where(eq(schema.media.libraryId, libraryId)).all();

test('a folder detached mid-scan gets no rows back from that scan', async () => {
  const left = await scanWhileRemoving('detached-mid-scan', async (libraryId, folderId) => {
    db.delete(schema.folders).where(eq(schema.folders.id, folderId)).run();
    await removeMediaRows(indexedIn(libraryId).map((m) => m.id));
  });
  expect(left).toBe(0);
});

test('a library deleted mid-scan gets no rows back from that scan', async () => {
  const left = await scanWhileRemoving('deleted-mid-scan', async (libraryId) => {
    db.delete(schema.folders).where(eq(schema.folders.libraryId, libraryId)).run();
    await removeMediaRows(indexedIn(libraryId).map((m) => m.id));
    db.delete(schema.libraries).where(eq(schema.libraries.id, libraryId)).run();
  });
  expect(left).toBe(0);
});

test('files indexed side by side keep the order the folder lists them in', async () => {
  const dir = path.join(dataDir, 'ordered');
  fs.mkdirSync(dir);
  // Every fourth image is large, so it finishes after the ones that start behind it.
  await Promise.all(
    Array.from({ length: 16 }, (_, i) => {
      const side = i % 4 === 0 ? 2500 : 8;
      return sharp({ create: { width: side, height: side, channels: 3, background: '#123456' } })
        .png()
        .toFile(path.join(dir, `${i}.png`));
    }),
  );
  const ordered = db.insert(schema.libraries).values({ name: 'ordered', createdAt: 1 }).returning().get();
  db.insert(schema.folders).values({ libraryId: ordered.id, path: dir, createdAt: 1 }).run();

  expect((await scan(ordered.id)).log).toContain('16 indexed, 0 unchanged, 0 removed');
  const added = db
    .select()
    .from(schema.media)
    .where(eq(schema.media.libraryId, ordered.id))
    .orderBy(schema.media.createdAt)
    .all();
  expect(added.map((row) => row.filename)).toEqual(fs.readdirSync(dir));
  expect((await scan(ordered.id)).log).toContain('0 indexed, 16 unchanged, 0 removed');
});

const rowsIn = (libraryId: number) =>
  db.select().from(schema.media).where(eq(schema.media.libraryId, libraryId)).orderBy(schema.media.filename).all();

/** A library of its own on a fresh folder. */
function emptyLibrary(name: string) {
  const dir = path.join(dataDir, name);
  fs.mkdirSync(dir);
  const { id } = db.insert(schema.libraries).values({ name, createdAt: Date.now() }).returning().get();
  db.insert(schema.folders).values({ libraryId: id, path: dir, createdAt: Date.now() }).run();
  const image = (file: string, color: string) =>
    sharp({ create: { width: 8, height: 8, channels: 3, background: color } })
      .png()
      .toFile(path.join(dir, file));
  return { id, dir, image };
}

test('a file renamed or moved on disk keeps its row, and so its likes, tags and boards', async () => {
  const { id, dir, image } = emptyLibrary('moved-files');
  await image('before.png', '#abcdef');
  await image('other.png', '#123456');
  await scan(id);
  const [before] = rowsIn(id);
  db.update(schema.media).set({ likedAt: 5 }).where(eq(schema.media.id, before.id)).run();

  fs.mkdirSync(path.join(dir, 'sub'));
  fs.renameSync(path.join(dir, 'before.png'), path.join(dir, 'sub', 'after.png'));
  // A copy next to its original is a new file, not a move.
  fs.copyFileSync(path.join(dir, 'other.png'), path.join(dir, 'other copy.png'));
  expect((await scan(id)).log).toContain('0 removed');

  const rows = rowsIn(id);
  expect(rows.map((r) => r.filename)).toEqual(['after.png', 'other copy.png', 'other.png']);
  expect(rows[0]).toMatchObject({ id: before.id, likedAt: 5, path: path.join(dir, 'sub', 'after.png') });
});

test('a drive unmounted inside the folder keeps its media, and files deleted from a real folder go', async () => {
  const { id, dir, image } = emptyLibrary('nested-mount');
  await image('top.png', '#111111');
  // The mount point is there, empty, before anything is mounted on it.
  const mount = path.join(dir, 'drive');
  const real = path.join(dir, 'real');
  for (const sub of [mount, real]) fs.mkdirSync(sub);
  const long = new Date(Date.now() - 3_600_000);
  await image('drive/a.png', '#222222');
  await image('drive/b.png', '#333333');
  await image('real/c.png', '#444444');
  await scan(id);
  expect(rowsIn(id)).toHaveLength(4);

  fs.rmSync(path.join(real, 'c.png'));
  for (const file of ['a.png', 'b.png']) fs.rmSync(path.join(mount, file));
  fs.utimesSync(mount, long, long);
  const job = await scan(id);
  expect(job.status).toBe('error');
  expect(job.log).toContain('Kept 2 items');
  expect(job.log).toContain(mount);
  expect(rowsIn(id).map((r) => r.filename)).toEqual(['a.png', 'b.png', 'top.png']);
});

test('a BMP, which sharp cannot read, is indexed with its size, a thumbnail and a hash', async () => {
  const { id, dir } = emptyLibrary('bmp');
  await run(FFMPEG_PATH, ['-v', 'error', '-f', 'lavfi', '-i', 'testsrc=size=48x32', '-frames:v', '1', path.join(dir, 'a.bmp')]);
  expect((await scan(id)).status).toBe('done');
  const [row] = rowsIn(id);
  expect([row.width, row.height, row.type]).toEqual([48, 32, 'image']);
  expect(fs.existsSync(row.thumbnailPath!)).toBe(true);
  expect(row.perceptualHash).not.toBeNull();
});

test('a .ts recording is indexed with its length and a thumbnail', async () => {
  const { id, dir } = emptyLibrary('recordings');
  const file = path.join(dir, 'recording.ts');
  await run(FFMPEG_PATH, ['-v', 'error', '-f', 'lavfi', '-i', 'testsrc=size=64x48:rate=10:duration=1', '-c:v', 'mpeg2video', file]);
  await scan(id);
  const [row] = rowsIn(id);
  expect([row.type, row.width, Math.round(row.durationSeconds!)]).toEqual(['video', 64, 1]);
  expect(row.thumbnailPath && fs.existsSync(row.thumbnailPath)).toBe(true);
});

test('a picture replaced on disk is read again, not taken from a cache', async () => {
  const { id, dir } = emptyLibrary('replaced');
  const file = path.join(dir, 'a.webp');
  const webp = (size: number) =>
    sharp({ create: { width: size, height: size, channels: 3, background: '#808080' } }).webp().toBuffer();
  fs.writeFileSync(file, await webp(20));
  await scan(id);
  const [row] = rowsIn(id);
  db.insert(schema.mediaTags)
    .values({ mediaId: row.id, tagId: db.insert(schema.tags).values({ name: 'kept' }).returning().get().id })
    .run();
  sqlite.query('INSERT INTO character_scans (media_id, scanned_at, detections) VALUES (?, 1, 0)').run(row.id);

  fs.writeFileSync(file, await webp(30));
  await scan(id);
  expect(rowsIn(id)).toMatchObject([{ id: row.id, width: 30, height: 30 }]);
  // What the old picture was scanned for no longer counts.
  expect(sqlite.query('SELECT 1 FROM character_scans WHERE media_id = ?').get(row.id)).toBeNull();
});

/** Make the files of a library look last seen on a drive that is away, as other devices are out of reach here. */
const seenOnDrive = (id: number, under = '') =>
  sqlite
    .query("UPDATE media SET file_id = '1:' || substr(file_id, instr(file_id, ':') + 1) + 1 WHERE library_id = ? AND path LIKE ?")
    .run(id, `%${under}%`);

test('a file saved into the folder of an unmounted drive does not cost the library what was on it', async () => {
  const { id, dir, image } = emptyLibrary('download-into-the-gap');
  for (let i = 0; i < 4; i++) await image(`old${i}.png`, `#0000${i}0`);
  await scan(id);
  const fileId = sqlite.query('SELECT file_id AS f FROM media WHERE path = ?');
  const old0 = path.join(dir, 'old0.png');
  const { dev, ino } = fs.statSync(old0);
  expect(fileId.get(old0)).toEqual({ f: `${dev}:${ino}` });

  const drive = `${dir}-drive`;
  fs.renameSync(dir, drive);
  fs.mkdirSync(dir);
  seenOnDrive(id);
  // More of them than there were on the drive: these are not its files.
  for (let i = 0; i < 6; i++) await image(`download${i}.png`, `#ffff${i}0`);
  for (let scans = 0; scans < 2; scans++) {
    const job = await scan(id);
    expect([job.status, rowsIn(id).length]).toEqual(['error', 10]);
    expect(job.log).toContain('Kept 4 items');
  }

  // A library moved to another drive has its files with it, so there the missing one was deleted.
  fs.rmSync(dir, { recursive: true });
  fs.renameSync(drive, dir);
  fs.rmSync(path.join(dir, 'old3.png'));
  expect((await scan(id)).log).toContain('7 removed');
  expect(rowsIn(id).map((r) => r.filename)).toEqual(['old0.png', 'old1.png', 'old2.png']);
  expect(fileId.get(old0)).toEqual({ f: `${dev}:${ino}` });
});

test('a drive mounted inside the folder keeps its media when its own folder has files, or is gone', async () => {
  const { id, dir, image } = emptyLibrary('nested-drive');
  for (const sub of ['local', 'usb']) fs.mkdirSync(path.join(dir, sub));
  for (const file of ['local/a.png', 'local/b.png', 'usb/c.png', 'usb/d.png']) {
    await image(file, `#${Bun.hash(file).toString(16).slice(0, 6)}`);
  }
  await scan(id);
  seenOnDrive(id, '/usb/');
  for (const file of ['usb/c.png', 'usb/d.png', 'local/b.png']) fs.rmSync(path.join(dir, file));
  await image('usb/stray.png', '#ffffff');
  const job = await scan(id);
  expect(job.log).toContain('1 removed');
  expect(job.log).toContain(`Kept 2 items: their files under ${path.join(dir, 'usb')}`);
  fs.rmSync(path.join(dir, 'usb'), { recursive: true });
  await scan(id);
  expect(rowsIn(id).map((r) => r.filename)).toEqual(['a.png', 'c.png', 'd.png']);
});

test('files deleted from a drive that came back under another number are pruned', async () => {
  const { id, dir, image } = emptyLibrary('renumbered');
  for (let i = 0; i < 5; i++) await image(`${i}.png`, `#00${i}000`);
  await scan(id);
  // The number changes with the port it is plugged into, or on every start; the inodes stay.
  sqlite.query("UPDATE media SET file_id = '1' || substr(file_id, instr(file_id, ':')) WHERE library_id = ?").run(id);
  for (let i = 1; i < 5; i++) fs.rmSync(path.join(dir, `${i}.png`));
  const job = await scan(id);
  expect([job.status, rowsIn(id).length]).toEqual(['done', 1]);
});

test('the first scan after an update still prunes what was deleted, unless nothing it knew is left', async () => {
  const { id, dir, image } = emptyLibrary('before-file-ids');
  for (let i = 0; i < 3; i++) await image(`${i}.png`, `#0${i}0000`);
  await scan(id);
  const forget = () => sqlite.query('UPDATE media SET file_id = NULL WHERE library_id = ?').run(id);
  forget();
  fs.rmSync(path.join(dir, '2.png'));
  expect((await scan(id)).log).toContain('1 removed');
  forget();
  for (const file of ['0.png', '1.png']) fs.rmSync(path.join(dir, file));
  await image('stray.png', '#ffffff');
  for (let scans = 0; scans < 2; scans++) expect((await scan(id)).log).toContain('Kept 2 items');
});

test('a drive that goes while the scan is listing it keeps its media', async () => {
  const { id, dir, image } = emptyLibrary('gone-mid-scan');
  for (const sub of ['a', 'b', 'c']) {
    fs.mkdirSync(path.join(dir, sub));
    await image(`${sub}/${sub}.png`, `#0${sub}0`);
  }
  await scan(id);
  const readdir = fsp.readdir;
  let listed = 0;
  const spy = spyOn(fsp, 'readdir').mockImplementation((async (...args: Parameters<typeof readdir>) => {
    const entries = await readdir(...args);
    if (String(args[0]).startsWith(dir) && ++listed === 2) fs.renameSync(dir, `${dir}-away`);
    return entries;
  }) as typeof readdir);
  const job = await scan(id).finally(() => spy.mockRestore());
  expect(job.status).toBe('error');
  expect(rowsIn(id)).toHaveLength(3);
});

test('a library copied to another drive keeps its likes when the old, empty folder stays behind', async () => {
  const { id, dir, image } = emptyLibrary('moved-to-a-new-drive');
  await image('a.png', '#123456');
  await scan(id);
  const [row] = rowsIn(id);

  const newDrive = `${dir}-new`;
  fs.mkdirSync(newDrive);
  fs.renameSync(path.join(dir, 'a.png'), path.join(newDrive, 'a.png'));
  const long = new Date(Date.now() - 3_600_000);
  fs.utimesSync(dir, long, long); // the mount point, older than anything indexed from the drive
  db.insert(schema.folders).values({ libraryId: id, path: newDrive, createdAt: Date.now() }).run();
  await scan(id);
  expect(rowsIn(id).map((r) => [r.path, r.id])).toEqual([[path.join(newDrive, 'a.png'), row.id]]);
});

test('a playlist posing as a video does not make the server fetch what it points at', async () => {
  const { id, dir } = emptyLibrary('playlist');
  let hits = 0;
  const elsewhere = Bun.serve({
    port: 0,
    hostname: '127.0.0.1',
    fetch: () => {
      hits++;
      return new Response('x');
    },
  });
  fs.writeFileSync(
    path.join(dir, 'clip.mp4'),
    `<?xml version="1.0"?><MPD xmlns="urn:mpeg:dash:schema:mpd:2011" type="static" mediaPresentationDuration="PT10S"
      profiles="urn:mpeg:dash:profile:isoff-on-demand:2011"><Period><AdaptationSet mimeType="video/mp4">
      <Representation id="1" bandwidth="1000"><BaseURL>http://127.0.0.1:${elsewhere.port}/v.mp4</BaseURL>
      <SegmentBase indexRange="0-100"><Initialization range="0-50"/></SegmentBase></Representation>
      </AdaptationSet></Period></MPD>`,
  );
  await scan(id);
  void elsewhere.stop(true);
  expect(hits).toBe(0);
}, 20_000);
