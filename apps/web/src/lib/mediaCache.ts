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
  data: InfiniteData<MediaListResponse> | undefined,
  id: number,
  patch: Partial<Media>,
): InfiniteData<MediaListResponse> | undefined {
  if (!data?.pages) return data;
  return { ...data, pages: data.pages.map((page) => ({ ...page, items: patchList(page.items, id, patch) })) };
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
    queryClient.setQueriesData<InfiniteData<MediaListResponse>>({ queryKey: [key] }, (data) =>
      patchPages(data, id, patch),
    );
  }
  queryClient.setQueriesData<DashboardResponse>({ queryKey: ['dashboard'] }, (data) =>
    data
      ? {
          ...data,
          continueWatching: patchList(data.continueWatching, id, patch),
          recentlyViewed: patchList(data.recentlyViewed, id, patch),
          recentlyAdded: patchList(data.recentlyAdded, id, patch),
        }
      : data,
  );
  queryClient.setQueriesData<DiscoverShelvesResponse>({ queryKey: ['discover-shelves'] }, (data) =>
    data ? { shelves: data.shelves.map((s) => ({ ...s, items: patchList(s.items, id, patch) })) } : data,
  );
  queryClient.setQueriesData<DiscoverLikeResponse>({ queryKey: ['discover-like'] }, (data) =>
    data ? { ...data, items: patchList(data.items, id, patch) } : data,
  );
  queryClient.setQueriesData<SimilarResponse>({ queryKey: ['similar'] }, (data) =>
    data ? { duplicates: patchList(data.duplicates, id, patch), similar: patchList(data.similar, id, patch) } : data,
  );
}

/** Take one deleted item out of every cached media list, instead of refetching each loaded page. */
export function removeCachedMedia(queryClient: QueryClient, id: number): void {
  for (const key of ['media', 'discover']) {
    queryClient.setQueriesData<InfiniteData<MediaListResponse>>({ queryKey: [key] }, (data) => {
      if (!data?.pages?.some((page) => page.items.some((m) => m.id === id))) return data;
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
