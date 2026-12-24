import { Router } from 'express';
import { z } from 'zod';
import { wrap, openEventStream } from '../lib/http';
import { listJobs, jobEvents } from '../services/jobQueue';
import { downloaderEvents } from '../services/downloader';
import { runAllNow } from '../services/jobScheduler';
import { SCHEDULE_JOB_TYPES, type DownloadItem, type Job } from '@sakuya/shared';

export const jobsRouter = Router();

jobsRouter.get(
  '/api/jobs',
  wrap(async (_req, res) => {
    res.json(listJobs());
  }),
);

jobsRouter.get('/api/jobs/stream', (req, res) => {
  const stream = openEventStream(req, res);
  stream.send({ type: 'snapshot', jobs: listJobs() });

  const onJob = (job: Job) => stream.send({ type: 'job', job });
  // Every page tells you when a download ends. Sent here so that only the downloader page needs its
  // own stream: see useEventSource for why each one counts.
  const onItem = (item: DownloadItem) => {
    if (item.status === 'done' || item.status === 'error') stream.send({ type: 'download', item });
  };
  jobEvents.on('job', onJob);
  downloaderEvents.on('item', onItem);
  stream.onClose(() => {
    jobEvents.off('job', onJob);
    downloaderEvents.off('item', onItem);
  });
});

jobsRouter.post(
  '/api/jobs/run-now',
  wrap(async (req, res) => {
    const body = z
      .object({
        scope: z.union([z.literal('global'), z.object({ libraryId: z.number() })]),
        jobType: z.enum(SCHEDULE_JOB_TYPES).optional(),
      })
      .parse(req.body);

    const started = runAllNow(body.scope === 'global' ? 'global' : body.scope.libraryId, body.jobType);
    res.json({ ok: true, started });
  }),
);
