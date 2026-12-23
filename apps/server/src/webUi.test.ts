import { afterAll, beforeAll, expect, test } from 'bun:test';
import fs from 'node:fs';
import type { Server } from 'node:http';
import type { AddressInfo } from 'node:net';
import os from 'node:os';
import path from 'node:path';
import express from 'express';
import { serveWebUi } from './webUi';

const dist = fs.mkdtempSync(path.join(os.tmpdir(), 'sakuya-web-'));
const script = 'console.log(1);'.repeat(200);
let server: Server;
let base: string;

beforeAll(async () => {
  fs.mkdirSync(path.join(dist, 'assets'));
  fs.writeFileSync(path.join(dist, 'index.html'), '<title>app</title>');
  fs.writeFileSync(path.join(dist, 'assets/page-abc.js'), script);
  const app = express();
  serveWebUi(app, dist);
  await new Promise<void>((resolve) => (server = app.listen(0, '127.0.0.1', resolve)));
  base = `http://127.0.0.1:${(server.address() as AddressInfo).port}`;
});

afterAll(() => {
  server.close();
  fs.rmSync(dist, { recursive: true, force: true });
});

test.each(['gzip', 'identity'])('a hashed script is sent as %s and cached for good', async (encoding) => {
  const res = await fetch(`${base}/assets/page-abc.js`, { headers: { 'Accept-Encoding': encoding } });
  expect(res.headers.get('content-encoding')).toBe(encoding === 'gzip' ? 'gzip' : null);
  expect(res.headers.get('content-type')).toContain('javascript');
  expect(res.headers.get('cache-control')).toContain('immutable');
  expect(await res.text()).toBe(script);
});

test('a chunk from an older build is a 404, while a page address gets the app', async () => {
  expect((await fetch(`${base}/assets/page-old.js`)).status).toBe(404);
  const page = await fetch(`${base}/library/some-id`);
  expect(await page.text()).toBe('<title>app</title>');
  expect(page.headers.get('cache-control')).not.toContain('immutable');
});
