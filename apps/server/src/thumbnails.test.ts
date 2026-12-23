import { expect, test } from 'bun:test';
import path from 'node:path';
import sharp from 'sharp';
import type { MediaDetail } from '@sakuya/shared';
import { useTestConfig } from './testConfig';

const PORT = 38991;
const dataDir = useTestConfig('thumbnails', { port: PORT });
const BASE = `http://localhost:${PORT}`;

const { db, schema } = await import('./db');
await import('./index');

const file = path.join(dataDir, 'a.png');
await sharp({ create: { width: 8, height: 8, channels: 3, background: '#f00' } }).png().toFile(file);
const { id } = db
  .insert(schema.media)
  .values({ libraryId: 1, source: 'folder', path: file, filename: 'a.png', type: 'image', createdAt: 1 })
  .returning()
  .get();

const cacheControl = async (query = '') =>
  (await fetch(`${BASE}/api/media/${id}/thumbnail${query}`)).headers.get('cache-control');
const thumbAt = async () => ((await (await fetch(`${BASE}/api/media/${id}`)).json()) as MediaDetail).thumbAt;

test('a thumbnail is kept for good only under the version it has now', async () => {
  await cacheControl(); // the first request makes it
  const made = await thumbAt();
  expect(made).toBeGreaterThan(0);
  expect(await cacheControl(`?v=${made}`)).toBe('private, max-age=31536000, immutable');
  expect(await cacheControl()).toBe('private, no-cache');

  await Bun.sleep(2);
  await fetch(`${BASE}/api/media/${id}/thumbnail/regenerate`, { method: 'POST' });
  expect(await thumbAt()).toBeGreaterThan(made!);
  expect(await cacheControl(`?v=${made}`)).toBe('private, no-cache');
});
