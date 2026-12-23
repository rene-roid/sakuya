import { expect, test } from 'bun:test';
import { useTestConfig, waitForJob } from './testConfig';

useTestConfig('jobqueue');

const { eachWithProgress, enqueueJob, listJobs } = await import('./services/jobQueue');

const settled = async (id: number) => (await waitForJob(id, 2_000)).status;

test('the job list is newest first and capped at the limit', () => {
  for (const label of ['first', 'second', 'third']) enqueueJob('cleanup', label, async () => {});
  expect(listJobs(2).map((job) => job.label)).toEqual(['third', 'second']);
});

test('progress counts every finished item while a long one runs', async () => {
  const seen: number[] = [];
  let finishLast = () => {};
  const last = new Promise<void>((resolve) => (finishLast = resolve));
  const run = eachWithProgress(
    { id: 0, update: (patch) => void seen.push(patch.progress!) },
    [1, 2, 3, 4],
    (done) => `${done}`,
    () => 'failed',
    (item) => (item === 4 ? last : Promise.resolve()),
  );
  await Bun.sleep(400);
  expect(seen.at(-1)).toBe(3);
  finishLast();
  expect(await run).toBe(0);
  expect(seen.at(-1)).toBe(4);
});

test('a job whose body throws before returning a promise fails and frees its key', async () => {
  // What enqueueCatchUp's body does when reading the pending ids throws: it is not async, so the
  // error is thrown from the call itself rather than through a rejected promise.
  const throwsSync = (): Promise<string> => {
    throw new Error('pending ids unavailable');
  };
  const broken = enqueueJob('tag', 'throws synchronously', throwsSync, null, 'tag:sync-throw');
  expect(await settled(broken.id)).toBe('error');

  const next = enqueueJob('tag', 'same key afterwards', async () => 'ran', null, 'tag:sync-throw');
  expect(await settled(next.id)).toBe('done');
});
