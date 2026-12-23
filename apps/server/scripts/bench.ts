/**
 * Performance probe for the paths people wait on: boot, the web app's first load, the pages' API
 * calls, a first scan and a rescan. Boots a throwaway server on a temp data dir seeded with a
 * synthetic library; it never touches a real database. Prints one JSON report.
 *
 *   bun apps/server/scripts/bench.ts [--root <checkout>] [--items 30000] [--port 38951] [--out file.json]
 *   bun apps/server/scripts/bench.ts --compare before.json after.json
 *
 * --root measures another checkout (master in a worktree) with this same script. Run the two one
 * after the other, never at once: they would compete for the same cores.
 */
import { Database } from 'bun:sqlite';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { parseArgs } from 'node:util';
import sharp from 'sharp';
import { seedSyntheticLibrary } from './discover-synth';

const { values: args, positionals } = parseArgs({
  args: process.argv.slice(2),
  allowPositionals: true,
  options: {
    root: { type: 'string', default: path.resolve(import.meta.dir, '../../..') },
    items: { type: 'string', default: '30000' },
    port: { type: 'string', default: '38951' },
    out: { type: 'string' },
    compare: { type: 'boolean', default: false },
  },
});

type Report = Record<string, number>;

if (args.compare) {
  const [before, after] = positionals.map((f) => JSON.parse(fs.readFileSync(f, 'utf8')) as Report);
  for (const key of new Set([...Object.keys(before), ...Object.keys(after)])) {
    const [a, b] = [before[key], after[key]];
    const change = a && b !== undefined ? `${(((b - a) / a) * 100).toFixed(0)}%` : '';
    console.log(
      `${key.padEnd(34)} ${String(a ?? '-').padStart(10)} ${String(b ?? '-').padStart(10)} ${change.padStart(7)}`,
    );
  }
  process.exit(0);
}

const ITEMS = Number(args.items);
const PORT = Number(args.port);
const BASE = `http://127.0.0.1:${PORT}`;
const SCAN_FILES = 240;
const RESCAN_FILES = 10_000;

const dataDir = fs.mkdtempSync(path.join(os.tmpdir(), 'sakuya-bench-'));
const config = path.join(dataDir, 'sakuya.config.json');
fs.writeFileSync(config, JSON.stringify({ server: { dataDir, port: PORT, host: '127.0.0.1' } }));
const freshDir = path.join(dataDir, 'media-fresh');
const knownDir = path.join(dataDir, 'media-known');

let server: ReturnType<typeof Bun.spawn> | null = null;
const report: Report = {};
const round = (n: number) => +n.toFixed(2);

/** Resolves with how long the server took to answer its first request. */
async function boot(): Promise<number> {
  const start = performance.now();
  server = Bun.spawn(['bun', path.join(args.root, 'apps/server/src/index.ts')], {
    env: { ...process.env, SAKUYA_CONFIG: config, NODE_ENV: 'production' },
    stdout: 'ignore',
    stderr: 'inherit',
  });
  for (;;) {
    const up = await fetch(`${BASE}/api/health`).then(
      (r) => r.ok,
      () => false,
    );
    if (up) return performance.now() - start;
    if (performance.now() - start > 20_000) throw new Error('server did not come up');
    await Bun.sleep(5);
  }
}

async function stop() {
  server?.kill();
  await server?.exited;
}

const procStat = (field: string) =>
  Number(new RegExp(`^${field}:\\s+(\\d+)`, 'm').exec(fs.readFileSync(`/proc/${server!.pid}/status`, 'utf8'))?.[1]);
/** utime + stime in ms; the kernel counts them in 10 ms ticks. */
const cpuMs = () => {
  const fields = fs.readFileSync(`/proc/${server!.pid}/stat`, 'utf8').split(') ')[1].split(' ');
  return (Number(fields[11]) + Number(fields[12])) * 10;
};

/** Noisy enough that decoding and encoding cost what a photo costs. */
async function writeImages() {
  fs.mkdirSync(freshDir);
  const noise = await sharp({
    create: {
      width: 2400,
      height: 1600,
      channels: 3,
      background: '#808080',
      noise: { type: 'gaussian', mean: 128, sigma: 30 },
    },
  })
    .blur(2)
    .png()
    .toBuffer();
  await Promise.all(
    Array.from({ length: SCAN_FILES }, async (_, i) => {
      const image = sharp(noise)
        .resize(1200 + (i % 7) * 150)
        .tint({ r: (i * 37) % 255, g: (i * 91) % 255, b: (i * 53) % 255 });
      const png = i % 4 === 0;
      await (png ? image.png({ compressionLevel: 1 }) : image.jpeg({ quality: 88 })).toFile(
        path.join(freshDir, `fresh${i}.${png ? 'png' : 'jpg'}`),
      );
    }),
  );
}

function seed(): { fresh: number; known: number } {
  const db = new Database(path.join(dataDir, 'tbge.db'));
  db.exec('PRAGMA busy_timeout = 5000');
  seedSyntheticLibrary(db, { items: ITEMS, seed: 7 });
  db.exec(`UPDATE media SET size_bytes = (id * 7919) % 5000000 + 1000, indexed_at = created_at`);
  const addLibrary = (name: string, dir: string) => {
    const { id } = db
      .query('INSERT INTO libraries (name, created_at) VALUES (?, ?) RETURNING id')
      .get(name, Date.now()) as {
      id: number;
    };
    db.query('INSERT INTO folders (library_id, path, created_at) VALUES (?, ?, ?)').run(id, dir, Date.now());
    return id;
  };
  const fresh = addLibrary('fresh', freshDir);
  const known = addLibrary('known', knownDir);
  // Rows that already match their files, so the scan of this library finds nothing to do.
  const insert = db.prepare(
    `INSERT INTO media (library_id, source, path, filename, type, size_bytes, mtime, created_at, content_hash,
                        perceptual_hash, phash_b0, thumbnail_path)
     VALUES (?, 'folder', ?, ?, 'image', ?, ?, ?, 'x' || ?, '0123456789abcdef', 1, 'x')`,
  );
  db.transaction(() => {
    for (let i = 0; i < RESCAN_FILES; i++) {
      const dir = path.join(knownDir, `set${Math.floor(i / 100)}`);
      if (i % 100 === 0) fs.mkdirSync(dir, { recursive: true });
      const file = path.join(dir, `known${i}.jpg`);
      fs.writeFileSync(file, 'x');
      const stat = fs.statSync(file);
      insert.run(known, file, path.basename(file), stat.size, Math.round(stat.mtimeMs), Date.now() - i * 1000, i);
    }
  })();
  db.close();
  return { fresh, known };
}

async function times(url: string, runs: number): Promise<{ sorted: number[]; bytes: number }> {
  const out: number[] = [];
  let bytes = 0;
  for (let i = 0; i < runs; i++) {
    const start = performance.now();
    const res = await fetch(BASE + url);
    bytes = (await res.arrayBuffer()).byteLength;
    if (!res.ok) throw new Error(`${url} answered ${res.status}`);
    out.push(performance.now() - start);
  }
  return { sorted: out.sort((a, b) => a - b), bytes };
}

/** Runs a scan while probing request latency, the way a grid being scrolled during one would see it. */
async function scan(name: string, libraryId: number) {
  const cpuBefore = cpuMs();
  const start = performance.now();
  const { job } = (await (await fetch(`${BASE}/api/libraries/${libraryId}/scan`, { method: 'POST' })).json()) as {
    job: { id: number };
  };
  const probes: number[] = [];
  for (;;) {
    const t = performance.now();
    const jobs = (await (await fetch(`${BASE}/api/jobs`)).json()) as { id: number; status: string; log: string }[];
    probes.push(performance.now() - t);
    const row = jobs.find((j) => j.id === job.id);
    if (row?.status === 'error') throw new Error(row.log);
    if (row?.status === 'done') break;
    await Bun.sleep(5);
  }
  report[`${name}Ms`] = Math.round(performance.now() - start);
  report[`${name}CpuMs`] = cpuMs() - cpuBefore;
  report[`${name}RequestP95Ms`] = round(probes.sort((a, b) => a - b)[Math.floor(probes.length * 0.95)]);
}

const ENDPOINTS: Record<string, string> = {
  dashboard: '/api/dashboard',
  libraries: '/api/libraries',
  settings: '/api/settings',
  listRecent: '/api/media?limit=60',
  listLibrary: '/api/media?limit=60&libraryId=1',
  listName: '/api/media?limit=60&sort=name',
  listSize: '/api/media?limit=60&sort=size',
  listRandom: '/api/media?limit=60&sort=random&seed=7',
  listVideo: '/api/media?limit=60&type=video',
  listLiked: '/api/media?limit=60&liked=1',
  listCommonTag: '/api/media?limit=60&tags=solo',
  listTwoTags: '/api/media?limit=60&tags=solo,smile',
  listSearch: '/api/media?limit=60&q=motif',
  tagsGeneral: '/api/tags?category=general,user&limit=100',
  tagsLibrary: '/api/tags?category=general,user&limit=100&libraryId=1',
  tagsQuery: '/api/tags?q=mot&limit=8',
  detail: '/api/media/1234',
  similar: '/api/media/1234/similar',
  duplicates: '/api/media/duplicates',
};

try {
  await boot();
  await stop();
  await writeImages();
  const { fresh, known } = seed();

  const boots: number[] = [];
  for (let i = 0; i < 5; i++) {
    boots.push(await boot());
    if (i < 4) await stop();
  }
  report.bootMs = Math.round(boots.sort((a, b) => a - b)[2]);
  await Bun.sleep(500);
  report.idleRssMb = Math.round(procStat('VmRSS') / 1024);

  for (const [name, url] of Object.entries(ENDPOINTS)) {
    await times(url, 3);
    const { sorted, bytes } = await times(url, 30);
    report[`${name}P50Ms`] = round(sorted[15]);
    if (name === 'listRecent') report.listRecentKb = Math.round(bytes / 1024);
  }

  await scan('rescan', known);
  await scan('scan', fresh);

  const { items } = (await (await fetch(`${BASE}/api/media?limit=60&libraryId=${fresh}`)).json()) as {
    items: { id: number }[];
  };
  const grid: number[] = [];
  for (let i = 0; i < 20; i++) {
    const start = performance.now();
    await Promise.all(items.map(async ({ id }) => (await fetch(`${BASE}/api/media/${id}/thumbnail`)).arrayBuffer()));
    grid.push(performance.now() - start);
  }
  report.thumbnails60Ms = round(grid.sort((a, b) => a - b)[10]);
  report.peakRssMb = Math.round(procStat('VmHWM') / 1024);
  // What the server keeps holding once the work is done.
  await Bun.sleep(3000);
  report.settledRssMb = Math.round(procStat('VmRSS') / 1024);

  const json = JSON.stringify(report, null, 2);
  if (args.out) fs.writeFileSync(args.out, json);
  console.log(json);
} finally {
  await stop();
  fs.rmSync(dataDir, { recursive: true, force: true });
}
