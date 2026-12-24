import { expect, test } from 'bun:test';
import type { Media } from '@sakuya/shared';
import { idsBetween } from './useSelection';

const list = (...ids: number[]) => ids.map((id) => ({ id })) as Media[];

test('a range starts at the card that was clicked, wherever new files have pushed it since', () => {
  expect(idsBetween(list(1, 2, 3, 4, 5), 2, 3)).toEqual([2, 3, 4]);
  // Three files arrived on top. The card that was clicked is not the one in its old place.
  expect(idsBetween(list(9, 8, 7, 1, 2, 3, 4, 5), 2, 6)).toEqual([2, 3, 4]);
  expect(idsBetween(list(9, 8, 7, 1, 2, 3, 4, 5), 4, 4)).toEqual([2, 3, 4]);
  expect(idsBetween(list(1, 3), 2, 1)).toBeNull();
});
