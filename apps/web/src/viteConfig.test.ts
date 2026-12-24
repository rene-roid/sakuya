import { afterAll, expect, test } from 'bun:test';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { createServer } from 'vite';

const repo = path.resolve(import.meta.dir, '../../..');
const scratch = fs.mkdtempSync(path.join(os.tmpdir(), 'sakuya-vite-'));
process.env.SAKUYA_CONFIG = path.join(scratch, 'sakuya.config.json');

const server = await createServer({
  root: path.join(repo, 'apps/web'),
  configFile: path.join(repo, 'apps/web/vite.config.ts'),
  cacheDir: path.join(scratch, 'cache'),
  logLevel: 'silent',
  optimizeDeps: { noDiscovery: true, include: [] },
  server: { host: '127.0.0.1', port: 18997, strictPort: true },
});
await server.listen();
afterAll(async () => {
  await server.close();
  fs.rmSync(scratch, { recursive: true, force: true });
});

const status = async (file: string, query = '') =>
  (await fetch(`http://127.0.0.1:18997/@fs${path.join(repo, file)}${query}`)).status;

test('the web server run.sh starts opens the app on every page', async () => {
  for (const page of ['/', '/index.html', '/favorites', '/libraries/1']) {
    const answer = await fetch(`http://127.0.0.1:18997${page}`, { headers: { accept: 'text/html' } });
    expect([page, answer.status]).toEqual([page, 200]);
    expect(await answer.text()).toContain('/src/main.tsx');
  }
}, 30_000);

test('a page on another port of this machine is not let in to read answers', async () => {
  const headers = { origin: 'http://localhost:9999', 'access-control-request-method': 'DELETE' };
  for (const method of ['GET', 'OPTIONS']) {
    const answer = await fetch('http://127.0.0.1:18997/src/lib/pressable.ts', { method, headers });
    expect([method, answer.headers.get('access-control-allow-origin')]).toEqual([method, null]);
  }
}, 30_000);

test('the web server run.sh starts hands out the app and nothing else of the repository', async () => {
  expect(await status('apps/web/src/lib/pressable.ts')).toBe(200);
  expect(await status('packages/shared/src/index.ts')).toBe(200);
  // Stand-ins for sakuya.config.json and apps/server/data, which a checkout has only once it is in use.
  for (const query of ['', '?raw', '?import', '?url']) {
    expect([query, await status('sakuya.config.example.json', query)]).toEqual([query, 403]);
    expect([query, await status('apps/server/package.json', query)]).toEqual([query, 403]);
  }
}, 30_000);
