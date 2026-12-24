import path from 'node:path';
import express from 'express';
import sharp from 'sharp';
import {
  CONFIG,
  CONFIG_FILE,
  DATA_DIR,
  DATA_DIR_PINNED,
  HOME_DATA_DIR,
  LIMITS,
  LIMITS_REPORT,
  LOCAL_DATA_DIR,
} from './lib/config';
import { describeLimits } from './lib/limits';
import { resetInterrupted } from './db';
import { localUrl } from './lib/http';
import { killChildren } from './lib/run';
import { clearMoveLeftovers } from './lib/storage';
import { librariesRouter } from './routes/libraries';
import { mediaRouter } from './routes/media';
import { discoverRouter } from './routes/discover';
import { tagsRouter } from './routes/tags';
import { uploadsRouter } from './routes/uploads';
import { jobsRouter } from './routes/jobs';
import { settingsRouter } from './routes/settings';
import { taggerRouter } from './routes/tagger';
import { charactersRouter } from './routes/characters';
import { semanticRouter } from './routes/semantic';
import { dashboardRouter } from './routes/dashboard';
import { downloaderRouter } from './routes/downloader';
import { savedSearchesRouter } from './routes/savedSearches';
import { boardsRouter } from './routes/boards';
import { backupsRouter } from './routes/backups';
import { trashRouter } from './routes/trash';
import { authRouter } from './routes/auth';
import { refuseCrossSiteWrites, requireAuth } from './lib/auth';
import { serveWebUi } from './webUi';
import { watchConfigFile } from './lib/authConfig';
import { startScheduler } from './services/jobScheduler';
import { resumeDownloads } from './services/downloader';
import { recoverInterruptedDeletes, recoverInterruptedRestores, startTrashPurge } from './services/trash';
import { clearStaleTranscodes } from './services/transcoder';
import { clearStaleFrames } from './services/videoFrames';

// Set once here, before any thumbnail or tagger preprocessing can touch it — sharp is a singleton
// and this is a runtime setter.
//
// Clamped so it can only ever lower the pool. sharp's own default is not always the core count:
// on glibc Linux without jemalloc it ships as 1 to limit memory fragmentation, which is what this
// deployment actually gets. Without the clamp, "limit me to 2 CPUs" would *raise* libvips from 1
// to 2 — the opposite of what was asked for.
if (LIMITS.sharpConcurrency !== null) {
  sharp.concurrency(Math.min(sharp.concurrency(), LIMITS.sharpConcurrency));
}

// libvips caches decoded files by path, so a WebP replaced on disk kept its old thumbnail, size and
// hash until a restart. Every file is decoded once or twice, so the cache has nothing to speed up.
sharp.cache(false);

const app = express();
// The Vite server and any reverse proxy here connect from loopback: take the client's address from them,
// or five wrong passwords from one device lock every device out.
app.set('trust proxy', 'loopback');
app.use(refuseCrossSiteWrites);
app.use(express.json({ limit: '2mb' }));

app.get('/api/health', (_req, res) => res.json({ ok: true }));

serveWebUi(app, path.resolve(import.meta.dir, '../../web/dist'));

app.use(authRouter);
app.use(requireAuth);

app.use(uploadsRouter); // must come before express.json would matter; multipart parsed manually
app.use(librariesRouter);
app.use(mediaRouter);
app.use(discoverRouter);
app.use(tagsRouter);
app.use(jobsRouter);
app.use(settingsRouter);
app.use(taggerRouter);
app.use(charactersRouter);
app.use(semanticRouter);
app.use(dashboardRouter);
app.use(downloaderRouter);
app.use(savedSearchesRouter);
app.use(boardsRouter);
app.use(backupsRouter);
app.use(trashRouter);

type RouteError = { status?: number; name?: string; message?: string; issues?: unknown } | null | undefined;

app.use((err: RouteError, _req: express.Request, res: express.Response, _next: express.NextFunction) => {
  const status = err?.status ?? (err?.name === 'ZodError' ? 400 : 500);
  if (status >= 500) console.error(err);
  res.status(status).json({ error: err?.message ?? 'Internal error', issues: err?.issues });
});

// ffmpeg and gallery-dl would otherwise outlive the server, and the next start runs a second copy of
// each next to them. As PID 1 in Docker, a process without a handler ignores SIGTERM altogether.
for (const signal of ['SIGINT', 'SIGTERM'] as const) {
  process.on(signal, () => {
    killChildren();
    process.exit(0);
  });
}

const { port, host } = CONFIG.server;
const server = app.listen(port, host, async () => {
  // Only once the port is ours, and before any job can start: they touch state that belongs to
  // the running server, and a second copy never gets here.
  resetInterrupted();
  clearStaleFrames();
  clearStaleTranscodes();
  if (!DATA_DIR_PINNED) clearMoveLeftovers([HOME_DATA_DIR, LOCAL_DATA_DIR]);
  // The desktop app opens the address it reads here.
  console.log(`Sakuya server listening on ${localUrl(host, port)}`);
  if (host === '127.0.0.1') console.log('Bound to loopback only. Set server.host to 0.0.0.0 to serve other machines.');
  console.log(`Config: ${CONFIG_FILE}`);
  console.log(`Data dir: ${DATA_DIR}`);
  const limits = describeLimits(LIMITS_REPORT);
  if (limits) console.log(limits);
  await recoverInterruptedRestores();
  await recoverInterruptedDeletes();
  startScheduler();
  resumeDownloads();
  startTrashPurge();
  watchConfigFile();
});

server.on('error', (err: NodeJS.ErrnoException) => {
  console.error(
    err.code === 'EADDRINUSE'
      ? `[sakuya] Port ${port} is already in use. Is Sakuya already running? Stop it, or change server.port in ${CONFIG_FILE}.`
      : `[sakuya] Could not listen on ${host}:${port}: ${err.message}`,
  );
  process.exit(1);
});
