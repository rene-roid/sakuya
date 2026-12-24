import { expect, test } from 'bun:test';
import { QueryClient, type InfiniteData } from '@tanstack/react-query';
import type {
  DashboardResponse,
  DiscoverShelvesResponse,
  Media,
  MediaListResponse,
  SimilarResponse,
} from '@sakuya/shared';
import { mediaRemoved, patchCachedMedia, refetchMediaLists, removeCachedMedia } from './mediaCache';

const media = (id: number, liked = false) => ({ id, liked }) as unknown as Media;
const pages = (...ids: number[][]): InfiniteData<MediaListResponse> => ({
  pages: ids.map((page) => ({ items: page.map((id) => media(id)), nextCursor: null, total: 0 }) as MediaListResponse),
  pageParams: ids.map(() => null),
});
const liked = (items: Media[]) => items.filter((m) => m.liked).map((m) => m.id);

test('a patch reaches the item in every cached list, and nothing else', () => {
  const client = new QueryClient();
  client.setQueryData(['media', { libraryId: 1 }], pages([1, 2], [3]));
  client.setQueryData(['media', { libraryId: 2 }], pages([4]));
  client.setQueryData(['discover', {}], pages([3, 5]));
  client.setQueryData<DashboardResponse>(['dashboard'], {
    continueWatching: [media(3)],
    recentlyViewed: [media(6)],
    recentlyAdded: [media(3), media(7)],
  } as unknown as DashboardResponse);
  client.setQueryData<SimilarResponse>(['similar', 9], { duplicates: [media(3)], similar: [media(8)] });
  const untouched = client.getQueryData(['media', { libraryId: 2 }]);

  patchCachedMedia(client, 3, { liked: true });

  const list = client.getQueryData<InfiniteData<MediaListResponse>>(['media', { libraryId: 1 }])!;
  expect(list.pages.map((page) => liked(page.items))).toEqual([[], [3]]);
  expect(liked(client.getQueryData<InfiniteData<MediaListResponse>>(['discover', {}])!.pages[0].items)).toEqual([3]);
  const dashboard = client.getQueryData<DashboardResponse>(['dashboard'])!;
  expect([dashboard.continueWatching, dashboard.recentlyViewed, dashboard.recentlyAdded].map(liked)).toEqual([
    [3],
    [],
    [3],
  ]);
  const similar = client.getQueryData<SimilarResponse>(['similar', 9])!;
  expect([liked(similar.duplicates), liked(similar.similar)]).toEqual([[3], []]);
  // A list that doesn't hold the item keeps its identity, so nothing subscribed to it re-renders.
  expect(client.getQueryData(['media', { libraryId: 2 }])).toBe(untouched);
});

test('a list that has not loaded yet is left alone', () => {
  const client = new QueryClient();
  client.setQueryData(['media', { libraryId: 1 }], undefined);
  expect(() => patchCachedMedia(client, 1, { liked: true })).not.toThrow();
});

test('a deleted item leaves every list that held it, and their totals', () => {
  const client = new QueryClient();
  const list = pages([1, 2], [3]);
  list.pages[0].total = 3;
  list.pages[1].total = null;
  client.setQueryData(['media', { libraryId: 1 }], list);
  client.setQueryData(['media', { libraryId: 2 }], pages([4]));
  const untouched = client.getQueryData(['media', { libraryId: 2 }]);

  removeCachedMedia(client, 3);

  const { pages: left } = client.getQueryData<InfiniteData<MediaListResponse>>(['media', { libraryId: 1 }])!;
  expect(left.map((page) => page.items.map((m) => m.id))).toEqual([[1, 2], []]);
  expect(left.map((page) => page.total)).toEqual([2, null]);
  expect(client.getQueryData(['media', { libraryId: 2 }])).toBe(untouched);
});

test('only the media lists a change affects are refetched', () => {
  const client = new QueryClient();
  const keys = [
    ['media', { tags: ['sky'] }],
    ['media', { tags: [] }],
    ['discover', { tags: ['sky'] }],
    // The cover picker keeps its list under a name instead of filters.
    ['media', 'thumb-picker', 1],
  ];
  for (const key of keys) client.setQueryData(key, pages([1]));
  refetchMediaLists(client, (filters) => filters.tags.length > 0);
  expect(keys.map((key) => client.getQueryState(key)!.isInvalidated)).toEqual([true, false, false, false]);
});

test('an edit leaves a list as old, and as due for a refetch, as it was', () => {
  const client = new QueryClient();
  const board = ['media', { boardId: 1, tags: [] }];
  client.setQueryData(board, pages([1, 2]), { updatedAt: 1000 });
  client.invalidateQueries({ queryKey: board });
  patchCachedMedia(client, 2, { liked: true });
  removeCachedMedia(client, 1);
  expect(client.getQueryState(board)).toMatchObject({ dataUpdatedAt: 1000, isInvalidated: true });
});

test('a bulk delete leaves every kind of list at once, and refetches what counts files', () => {
  const client = new QueryClient();
  const list = pages([1, 2], [3, 4]);
  for (const page of list.pages) page.total = 4;
  client.setQueryData(['media', { libraryId: 1 }], list);
  client.setQueryData(['discover', {}], pages([2, 5]));
  client.setQueryData(['discover-shelves', {}], { shelves: [{ id: 'new', items: [media(3), media(5)] }] });
  client.setQueryData(['boards'], []);

  mediaRemoved(client, [2, 3]);

  const { pages: left } = client.getQueryData<InfiniteData<MediaListResponse>>(['media', { libraryId: 1 }])!;
  expect(left.map((page) => [page.items.map((m) => m.id), page.total])).toEqual([
    [[1], 2],
    [[4], 2],
  ]);
  const feed = client.getQueryData<InfiniteData<MediaListResponse>>(['discover', {}])!;
  expect(feed.pages[0].items.map((m) => m.id)).toEqual([5]);
  const { shelves } = client.getQueryData<DiscoverShelvesResponse>(['discover-shelves', {}])!;
  expect(shelves[0].items.map((m) => m.id)).toEqual([5]);
  expect(client.getQueryState(['boards'])!.isInvalidated).toBe(true);
  expect(client.getQueryState(['media', { libraryId: 1 }])!.isInvalidated).toBe(false);
});
