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

function patchList<T extends Media>(items: T[], id: number, patch: Partial<Media>): T[] {
  return items.some((m) => m.id === id) ? items.map((m) => (m.id === id ? { ...m, ...patch } : m)) : items;
}

function patchPages(
  data: InfiniteData<MediaListResponse>,
  id: number,
  patch: Partial<Media>,
): InfiniteData<MediaListResponse> {
  if (!data.pages) return data;
  return { ...data, pages: data.pages.map((page) => ({ ...page, items: patchList(page.items, id, patch) })) };
}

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

/**
 * Apply a change to one media item everywhere it's cached, in place.
 *
 * The alternative, invalidating ['media'], refetches every page of every media list the user has
 * scrolled through — dozens of requests for one heart click — and never reached the Discover
 * feed at all, whose cards kept showing the old state.
 */
export function patchCachedMedia(queryClient: QueryClient, id: number, patch: Partial<Media>): void {
  for (const key of ['media', 'discover', 'character-media']) {
    editCached<InfiniteData<MediaListResponse>>(queryClient, key, (data) => patchPages(data, id, patch));
  }
  editCached<DashboardResponse>(queryClient, 'dashboard', (data) => ({
    ...data,
    continueWatching: patchList(data.continueWatching, id, patch),
    recentlyViewed: patchList(data.recentlyViewed, id, patch),
    recentlyAdded: patchList(data.recentlyAdded, id, patch),
  }));
  editCached<DiscoverShelvesResponse>(queryClient, 'discover-shelves', (data) => ({
    shelves: data.shelves.map((s) => ({ ...s, items: patchList(s.items, id, patch) })),
  }));
  editCached<DiscoverLikeResponse>(queryClient, 'discover-like', (data) => ({
    ...data,
    items: patchList(data.items, id, patch),
  }));
  editCached<SimilarResponse>(queryClient, 'similar', (data) => ({
    duplicates: patchList(data.duplicates, id, patch),
    similar: patchList(data.similar, id, patch),
  }));
}

/** Take one deleted item out of every cached media list, instead of refetching each loaded page. */
export function removeCachedMedia(queryClient: QueryClient, id: number): void {
  for (const key of ['media', 'discover']) {
    editCached<InfiniteData<MediaListResponse>>(queryClient, key, (data) => {
      if (!data.pages?.some((page) => page.items.some((m) => m.id === id))) return data;
      return {
        ...data,
        pages: data.pages.map((page) => ({
          ...page,
          items: page.items.filter((m) => m.id !== id),
          total: page.total === null ? null : page.total - 1,
        })),
      };
    });
  }
  // Paged by offset, so a row missing here but not on the server would make the next page skip one.
  queryClient.invalidateQueries({ queryKey: ['character-media'] });
}

/** Refetch only the media lists whose filters match: a change that adds, removes or reorders their rows. */
export function refetchMediaLists(queryClient: QueryClient, affected: (filters: MediaFilters) => boolean): void {
  queryClient.invalidateQueries({
    // The cover picker keeps its list under a name instead of filters.
    predicate: ({ queryKey: [root, filters] }) =>
      root === 'media' && typeof filters === 'object' && affected(filters as MediaFilters),
  });
}
