import { expect, test } from 'bun:test';
import fs from 'node:fs';
import net from 'node:net';
import path from 'node:path';
import sharp from 'sharp';
import { useTestConfig } from './testConfig';

const PORT = 38990;
useTestConfig('uploads', { port: PORT });

const { db, schema } = await import('./db');
const { UPLOADS_DIR } = await import('./lib/config');
await import('./index');

const lib = db.insert(schema.libraries).values({ name: 'uploads', createdAt: 1 }).returning().get();
const png = await sharp({ create: { width: 4, height: 4, channels: 3, background: '#f00' } })
  .png()
  .toBuffer();

async function upload(name: string, body: Uint8Array, libraryId = lib.id) {
  const res = await fetch(
    `http://localhost:${PORT}/api/uploads/raw?${new URLSearchParams({ libraryId: String(libraryId), name })}`,
    {
      method: 'POST',
      headers: { 'Content-Type': 'application/octet-stream' },
      body,
    },
  );
  return { status: res.status, body: (await res.json()) as { mediaIds: number[]; rejected: string[] } };
}

test('a raw upload is stored byte for byte inside the uploads folder and indexed', async () => {
  const { status, body } = await upload('../../a b.png', png);
  expect(status).toBe(201);
  const row = db
    .select()
    .from(schema.media)
    .all()
    .find((m) => m.id === body.mediaIds[0])!;
  expect(path.dirname(row.path)).toBe(UPLOADS_DIR);
  expect(fs.readFileSync(row.path).equals(png)).toBe(true);
  expect(row.width).toBe(4);
});

test('a file that is no media is rejected and leaves nothing behind', async () => {
  const before = fs.readdirSync(UPLOADS_DIR);
  expect((await upload('notes.txt', png)).body).toEqual({ mediaIds: [], rejected: ['notes.txt'] });
  expect((await upload('broken.png', new Uint8Array(10))).body).toEqual({ mediaIds: [], rejected: ['broken.png'] });
  expect((await upload('a.png', png, 999)).status).toBe(404);
  expect(fs.readdirSync(UPLOADS_DIR)).toEqual(before);
});

test('an upload cut off halfway leaves no file and no media', async () => {
  const before = fs.readdirSync(UPLOADS_DIR).length;
  const socket = net.connect(PORT, 'localhost');
  socket.write(
    `POST /api/uploads/raw?libraryId=${lib.id}&name=cut.png HTTP/1.1\r\nHost: x\r\nContent-Type: application/octet-stream\r\nContent-Length: 1000000\r\n\r\n`,
  );
  socket.write(png);
  const files = () => fs.readdirSync(UPLOADS_DIR).length;
  for (let i = 0; i < 200 && files() === before; i++) await Bun.sleep(10);
  expect(files()).toBe(before + 1);
  socket.destroy();
  for (let i = 0; i < 200 && files() > before; i++) await Bun.sleep(10);
  expect(files()).toBe(before);
  expect(
    db
      .select()
      .from(schema.media)
      .all()
      .some((m) => m.filename.endsWith('cut.png')),
  ).toBe(false);
});
