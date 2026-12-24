import type { InfiniteData, QueryClient } from '@tanstack/react-query';
import type {
  DashboardResponse,
  DiscoverLikeResponse,
  DiscoverShelvesResponse,
  Media,
  MediaListResponse,
  SimilarResponse,
} from '@sakuya/shared';
import type { MediaFilters } from './api';

/** What to do to the items of one cached list. A list it doesn't touch comes back as the same array. */
type EditItems = <T extends Media>(items: T[]) => T[];

/**
 * Change what is cached under a key without making it look freshly fetched: setQueriesData would mark
 * every list as new, so one waiting to be refetched when next opened would show without its changes.
 */
function editCached<T>(queryClient: QueryClient, key: string, edit: (data: T) => T): void {
  for (const query of queryClient.getQueryCache().findAll({ queryKey: [key] })) {
    const { data, dataUpdatedAt, isInvalidated } = query.state;
    if (data === undefined) continue;
    queryClient.setQueryData(query.queryKey, edit(data as T), { updatedAt: dataUpdatedAt });
    if (isInvalidated) query.invalidate();
  }
}

function editPaged(queryClient: QueryClient, key: string, edit: EditItems): void {
  editCached<InfiniteData<MediaListResponse>>(queryClient, key, (data) => {
    if (!data.pages) return data;
    const pages = data.pages.map((page) => {
      const items = edit(page.items);
      return items === page.items ? page : { ...page, items };
    });
    const gone = data.pages.reduce((sum, page, i) => sum + page.items.length - pages[i].items.length, 0);
    if (!gone) return pages.every((page, i) => page === data.pages[i]) ? data : { ...data, pages };
    return {
      ...data,
      pages: pages.map((page) => ({ ...page, total: page.total === null ? null : page.total - gone })),
    };
  });
}

/** Every cached list that isn't paged. */
function editShortLists(queryClient: QueryClient, edit: EditItems): void {
  editCached<DashboardResponse>(queryClient, 'dashboard', (data) => ({
    ...data,
    continueWatching: edit(data.continueWatching),
    recentlyViewed: edit(data.recentlyViewed),
    recentlyAdded: edit(data.recentlyAdded),
  }));
  editCached<DiscoverShelvesResponse>(queryClient, 'discover-shelves', (data) => ({
    shelves: data.shelves.map((s) => ({ ...s, items: edit(s.items) })),
  }));
  editCached<DiscoverLikeResponse>(queryClient, 'discover-like', (data) => ({ ...data, items: edit(data.items) }));
  editCached<SimilarResponse>(queryClient, 'similar', (data) => ({
    duplicates: edit(data.duplicates),
    similar: edit(data.similar),
  }));
}

/**
 * Apply a change to one or more media items everywhere they're cached, in place.
 *
 * The alternative, invalidating ['media'], refetches every page of every media list the user has
 * scrolled through — dozens of requests for one heart click — and never reached the Discover
 * feed at all, whose cards kept showing the old state.
 */
export function patchCachedMedia(queryClient: QueryClient, id: number | number[], patch: Partial<Media>): void {
  const ids = new Set([id].flat());
  const edit: EditItems = (items) =>
    items.some((m) => ids.has(m.id)) ? items.map((m) => (ids.has(m.id) ? { ...m, ...patch } : m)) : items;
  for (const key of ['media', 'discover', 'character-media']) editPaged(queryClient, key, edit);
  editShortLists(queryClient, edit);
}

/** Take deleted items out of every cached media list, instead of refetching each loaded page. */
export function removeCachedMedia(queryClient: QueryClient, id: number | number[]): void {
  const ids = new Set([id].flat());
  const edit: EditItems = (items) => (items.some((m) => ids.has(m.id)) ? items.filter((m) => !ids.has(m.id)) : items);
  for (const key of ['media', 'discover']) editPaged(queryClient, key, edit);
  editShortLists(queryClient, edit);
  // Paged by offset, so a row missing here but not on the server would make the next page skip one.
  queryClient.invalidateQueries({ queryKey: ['character-media'] });
}

/** Everything that counts files, or lists them some other way than the media lists do. */
const DERIVED_FROM_MEDIA = [
  'dashboard',
  'trash',
  'libraries',
  'boards',
  'tags',
  'tags-summary',
  'duplicates',
  'characters',
  'system',
];

function refetchDerived(queryClient: QueryClient): void {
  for (const key of DERIVED_FROM_MEDIA) queryClient.invalidateQueries({ queryKey: [key] });
}

/** Files went to the Trash: drop them from what is on screen and refetch the counts they were part of. */
export function mediaRemoved(queryClient: QueryClient, id: number | number[]): void {
  removeCachedMedia(queryClient, id);
  refetchDerived(queryClient);
}

/** Files came or went and only the server knows which lists they belong in: a restore, a folder removed. */
export function refetchAllMedia(queryClient: QueryClient): void {
  for (const key of ['media', 'discover', 'discover-shelves', 'character-media']) {
    queryClient.invalidateQueries({ queryKey: [key] });
  }
  refetchDerived(queryClient);
}

/** Refetch only the media lists whose filters match: a change that adds, removes or reorders their rows. */
export function refetchMediaLists(queryClient: QueryClient, affected: (filters: MediaFilters) => boolean): void {
  queryClient.invalidateQueries({
    // The cover picker keeps its list under a name instead of filters.
    predicate: ({ queryKey: [root, filters] }) =>
      root === 'media' && typeof filters === 'object' && affected(filters as MediaFilters),
  });
}
