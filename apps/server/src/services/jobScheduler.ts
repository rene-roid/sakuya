import { eq, and, desc, inArray, isNull } from 'drizzle-orm';
import type { Job, JobSchedule, ScheduleJobType } from '@sakuya/shared';
import { db, schema } from '../db';
import { enqueueScanJob } from './scanner';
import { runTagJob, runHashJob, modelReady, untaggedMediaIds, unhashedImageIds } from './tagger';
import { enqueueCleanupJob } from './cleanup';
import { enqueueBackupJob, listBackups } from './backup';
import { runTranscodeJob } from './transcoder';
import { enqueueSpriteCatchUp } from './videoSprite';
import { enqueueJob, type JobHandle } from './jobQueue';
import { aiTaggingEnabled, characterDetectionEnabled, semanticSearchEnabled, videoTranscodeEnabled } from '../lib/settings';
import { runCharacterJob, unscannedMediaIds } from './characters';
import { characterModelsReady } from './characterModels';
import { runEmbeddingJob, unembeddedMediaIds } from './semantic';
import { clipModelsReady } from './semanticModels';
import { mediaIdsWhere } from '../lib/mediaByIds';

const PER_LIBRARY_TYPES: ScheduleJobType[] = ['scan', 'tag', 'hash'];
const GLOBAL_TYPES: ScheduleJobType[] = ['cleanup', 'backup'];

/** What a global schedule resolves to before anyone has saved one. */
const DEFAULT_GLOBALS: Partial<Record<ScheduleJobType, JobSchedule>> = {
  backup: { mode: 'interval', intervalMinutes: 1440 },
};

/** How often schedules are checked. The shortest interval the settings page offers is 15 minutes. */
const CHECK_MS = 60_000;

function activeJobForLibrary(libraryId: number | null, jobType: ScheduleJobType): boolean {
  const active = db
    .select({ id: schema.jobs.id })
    .from(schema.jobs)
    .where(
      and(
        libraryId === null ? isNull(schema.jobs.libraryId) : eq(schema.jobs.libraryId, libraryId),
        eq(schema.jobs.type, jobType),
        inArray(schema.jobs.status, ['queued', 'running']),
      ),
    )
    .all();
  return active.length > 0;
}

export function resolveSchedule(jobType: ScheduleJobType, libraryId: number | null): JobSchedule {
  const row = db
    .select()
    .from(schema.jobSchedules)
    .where(
      and(
        eq(schema.jobSchedules.jobType, jobType),
        libraryId ? eq(schema.jobSchedules.libraryId, libraryId) : isNull(schema.jobSchedules.libraryId),
      ),
    )
    .get();

  if (libraryId) {
    // Per-library: if no explicit row or useGlobal is set, fall through to the global default.
    if (!row || row.useGlobal) return resolveSchedule(jobType, null);
    return { mode: row.mode, intervalMinutes: row.intervalMinutes };
  }
  if (!row) return DEFAULT_GLOBALS[jobType] ?? { mode: 'off', intervalMinutes: 0 };
  return { mode: row.mode, intervalMinutes: row.intervalMinutes };
}

function libraryName(libraryId: number): string {
  const lib = db.select().from(schema.libraries).where(eq(schema.libraries.id, libraryId)).get();
  return lib?.name ?? 'Library';
}

type CatchUpType = 'tag' | 'hash' | 'transcode' | 'characters' | 'embeddings';

const CATCH_UP: Record<
  CatchUpType,
  { label: string; pending: (libraryId: number) => number[]; run: (job: JobHandle, ids: number[]) => Promise<string> }
> = {
  tag: { label: 'AI tag', pending: untaggedMediaIds, run: runTagJob },
  hash: { label: 'Compute image hashes', pending: unhashedImageIds, run: runHashJob },
  transcode: {
    label: 'Transcode',
    pending: (libraryId) =>
      mediaIdsWhere(and(eq(schema.media.type, 'video'), isNull(schema.media.transcodedAt)), libraryId),
    run: runTranscodeJob,
  },
  characters: { label: 'Find characters', pending: unscannedMediaIds, run: runCharacterJob },
  embeddings: { label: 'Index for search', pending: unembeddedMediaIds, run: runEmbeddingJob },
};

/**
 * Queue a job that brings one library up to date, or return null when nothing is pending. It reads the
 * pending ids when it starts, not when it is queued, so one still waiting covers what later scans index.
 * One per library and type runs at a time, so the next one starts after the current one has marked its
 * ids done.
 */
function enqueueCatchUp(jobType: CatchUpType, libraryId: number): Job | null {
  const { label, pending, run } = CATCH_UP[jobType];
  if (!pending(libraryId).length) return null;
  return enqueueJob(
    jobType,
    `${label}: ${libraryName(libraryId)}`,
    (job) => run(job, pending(libraryId)),
    libraryId,
    `${jobType}:${libraryId}`,
  );
}

/**
 * "Run now" from the settings page: the same per-library jobs a scan queues, so running both does each
 * file once. Returns the first job, or null when nothing is pending anywhere.
 */
export function catchUpEveryLibrary(jobType: CatchUpType): Job | null {
  const libraries = db.select({ id: schema.libraries.id }).from(schema.libraries).all();
  return libraries.map(({ id }) => enqueueCatchUp(jobType, id)).filter((job) => job !== null)[0] ?? null;
}

function dispatchTagForLibrary(libraryId: number): Job | null {
  return aiTaggingEnabled() && modelReady() ? enqueueCatchUp('tag', libraryId) : null;
}

/** Queue one scheduled job for a library (null for the global types). Returns null when there was nothing to start. */
function dispatch(jobType: ScheduleJobType, libraryId: number | null): Job | null {
  if (activeJobForLibrary(libraryId, jobType)) return null;
  try {
    if (jobType === 'cleanup') return enqueueCleanupJob();
    if (jobType === 'backup') return enqueueBackupJob();
    if (libraryId === null) return null;
    if (jobType === 'scan') return enqueueScanJob(libraryId);
    return jobType === 'tag' ? dispatchTagForLibrary(libraryId) : enqueueCatchUp('hash', libraryId);
  } catch (err) {
    console.error(`[job-scheduler] failed to dispatch ${jobType} for library ${libraryId}:`, err);
    return null;
  }
}

/**
 * Enqueue the follow-up jobs configured to run right after a scan.
 * Called from the scan handler once indexing completes.
 */
export function dispatchAfterScan(libraryId: number): void {
  const tagSchedule = resolveSchedule('tag', libraryId);
  if (tagSchedule.mode === 'after-scan') dispatchTagForLibrary(libraryId);

  const hashSchedule = resolveSchedule('hash', libraryId);
  if (hashSchedule.mode === 'after-scan') enqueueCatchUp('hash', libraryId);

  if (videoTranscodeEnabled()) enqueueCatchUp('transcode', libraryId);
  if (characterDetectionEnabled() && characterModelsReady()) enqueueCatchUp('characters', libraryId);
  enqueueSpriteCatchUp(libraryId);
  if (semanticSearchEnabled() && clipModelsReady()) enqueueCatchUp('embeddings', libraryId);
}

/**
 * Manually trigger jobs for a scope now.
 * - `jobType` omitted: run every configured job for every library in scope (matches "Run all for this library").
 * - `jobType` set: run only that job type for every library in scope (matches per-type "Run all now" on globals).
 * Semantics:
 *   - scan  → always fires unless mode is 'off' (which itself means no scan wanted).
 *   - tag/hash on 'after-scan' → chained by dispatchAfterScan when the scan completes.
 *   - tag/hash on 'interval' or triggered directly → fires now.
 *
 * Returns how many jobs it started, so the page can say when there was nothing to do.
 */
export function runAllNow(scope: 'global' | number, jobType?: ScheduleJobType): number {
  let started = 0;
  const run = (type: ScheduleJobType, libraryId: number | null) => {
    if (dispatch(type, libraryId)) started++;
  };
  const libraryIds =
    scope === 'global'
      ? db.select({ id: schema.libraries.id }).from(schema.libraries).all().map((r) => r.id)
      : [scope];

  for (const libraryId of libraryIds) {
    for (const type of PER_LIBRARY_TYPES) {
      if (jobType && jobType !== type) continue;
      const { mode } = resolveSchedule(type, libraryId);
      // A scan runs whenever it isn't switched off; tag/hash only on their own interval (on
      // 'after-scan' they ride along with the scan instead).
      if (jobType === type || (type === 'scan' ? mode !== 'off' : mode === 'interval')) {
        run(type, libraryId);
      }
    }
  }

  if (scope !== 'global') return started;
  if (jobType === 'cleanup' || (!jobType && resolveSchedule('cleanup', null).mode === 'interval')) {
    run('cleanup', null);
  }
  // A backup only runs when asked for by name: "run everything" is about the libraries.
  if (jobType === 'backup') run('backup', null);
  return started;
}

const attempts = new Map<string, number>();

/**
 * Start a scheduled job when its last run (or the last attempt, so a failing job is not retried every
 * check, nor one that finds nothing to do) is a full interval old. Keyed to what already ran rather than
 * to a timer started at boot: "every 24 hours" never came round on a computer switched off each night.
 */
export function checkSchedule(jobType: ScheduleJobType, libraryId: number | null, now: number = Date.now()): boolean {
  const { mode, intervalMinutes } = resolveSchedule(jobType, libraryId);
  if (mode !== 'interval' || intervalMinutes <= 0) return false;
  const key = `${jobType}:${libraryId}`;
  if (now - Math.max(lastRun(jobType, libraryId), attempts.get(key) ?? 0) < intervalMinutes * 60_000) return false;
  attempts.set(key, now);
  dispatch(jobType, libraryId);
  return true;
}

function lastRun(jobType: ScheduleJobType, libraryId: number | null): number {
  // By the files, not the job history: a restored or hand-copied backup counts too.
  if (jobType === 'backup') return listBackups()[0]?.createdAt ?? 0;
  const row = db
    .select({ at: schema.jobs.createdAt })
    .from(schema.jobs)
    .where(
      and(
        eq(schema.jobs.type, jobType),
        libraryId === null ? isNull(schema.jobs.libraryId) : eq(schema.jobs.libraryId, libraryId),
      ),
    )
    .orderBy(desc(schema.jobs.id))
    .limit(1)
    .get();
  return row?.at ?? 0;
}

function checkSchedules(): void {
  const libraries = db.select({ id: schema.libraries.id }).from(schema.libraries).all();
  for (const jobType of PER_LIBRARY_TYPES) for (const { id } of libraries) checkSchedule(jobType, id);
  for (const jobType of GLOBAL_TYPES) checkSchedule(jobType, null);
}

/** Schedules and libraries are read at each check, so a change to either needs nothing re-armed. */
export function startScheduler(): void {
  setInterval(() => {
    try {
      checkSchedules();
    } catch (err) {
      console.error('[job-scheduler] could not check the schedules:', err);
    }
  }, CHECK_MS);
}
