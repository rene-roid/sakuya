/**
 * Starts the server stage.sh assembled, with the Bun it ships, and scans a picture and a video. Fails if a
 * file the app needs on this system was left out. Run after stage.sh: `bun desktop/smoke.ts`.
 */
import { copyFileSync, mkdirSync, mkdtempSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import path from 'node:path';

const app = path.join(import.meta.dir, 'stage/sakuya');
const exe = process.platform === 'win32' ? '.exe' : '';
const bun = path.join(app, `bin/bun${exe}`);
const dataDir = mkdtempSync(path.join(tmpdir(), 'sakuya-smoke-'));
const media = path.join(dataDir, 'media');
const config = path.join(dataDir, 'sakuya.config.json');
const base = 'http://127.0.0.1:38999';

function run(...cmd: string[]) {
  if (!Bun.spawnSync(cmd, { cwd: app, stdout: 'inherit', stderr: 'inherit' }).success)
    throw new Error(`Failed: ${cmd}`);
}
async function api(route: string, body?: object) {
  const init = body && { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify(body) };
  const res = await fetch(base + route, init);
  if (!res.ok) throw new Error(`${route}: ${res.status} ${await res.text()}`);
  return res;
}
async function until<T>(what: string, check: () => Promise<T | false>): Promise<T> {
  for (const end = Date.now() + 30_000; Date.now() < end; await Bun.sleep(250)) {
    const value = await check().catch(() => false as const);
    if (value) return value;
  }
  throw new Error(`Timed out: ${what}`);
}

mkdirSync(media);
copyFileSync(path.join(import.meta.dir, '../apps/web/public/icon.png'), path.join(media, 'picture.png'));
const ffmpeg = path.join(app, `node_modules/ffmpeg-static/ffmpeg${exe}`);
run(
  ffmpeg,
  '-v',
  'error',
  '-f',
  'lavfi',
  '-i',
  'testsrc=duration=2',
  '-pix_fmt',
  'yuv420p',
  path.join(media, 'video.mp4'),
);
// The tagger loads this only once it is turned on.
run(bun, '-e', "await import('onnxruntime-node')");
writeFileSync(config, JSON.stringify({ server: { dataDir, port: 38999, host: '127.0.0.1' } }));

const server = Bun.spawn([bun, 'apps/server/src/launch.ts'], {
  cwd: app,
  env: { ...process.env, SAKUYA_CONFIG: config },
  stdout: 'inherit',
  stderr: 'inherit',
});
let failure: unknown;
try {
  await until('server start', () => api('/api/health'));
  const { id } = await (await api('/api/libraries', { name: 'Smoke', type: 'mixed' })).json();
  await api(`/api/libraries/${id}/folders`, { path: media });
  await api(`/api/libraries/${id}/scan`, {});
  const items = await until('scan', async () => {
    const list = await (await api('/api/media?limit=60&sort=name&dir=asc&seed=1')).json();
    return list.items.length === 2 && list.items;
  });
  // The duration comes from ffprobe.
  if (!items.some((item: { durationSeconds: number | null }) => item.durationSeconds))
    throw new Error('No video duration');
  for (const item of items) await api(`/api/media/${item.id}/thumbnail`);
  await api('/');
  console.log('Smoke test passed');
} catch (err) {
  failure = err;
}
server.kill();
if (failure) console.error(failure);
process.exit(failure ? 1 : 0);
