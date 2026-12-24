import { expect, test } from 'bun:test';
import { inBatches, mergeTagCounts } from './api';

test('a bulk request of any size goes out in parts the server accepts, in order', async () => {
  const ids = Array.from({ length: 12_001 }, (_, i) => i);
  const sent = await inBatches(ids, async (part) => part);
  expect(sent.map((part) => part.length)).toEqual([5000, 5000, 2001]);
  expect(sent.flat()).toEqual(ids);
  // Nothing selected still asks once, so the caller gets an answer.
  expect(await inBatches([], async (part) => part.length)).toEqual([0]);
});

test('tag counts from several parts add up, most used first', () => {
  const tag = (name: string, count: number) => ({ name, count, category: 'general', displayName: null }) as const;
  const merged = mergeTagCounts([
    [tag('sky', 5), tag('cat', 2)],
    [tag('cat', 4), tag('dog', 5)],
  ]);
  expect(merged.map((t) => [t.name, t.count])).toEqual([
    ['cat', 6],
    ['dog', 5],
    ['sky', 5],
  ]);
});
