import { useInfiniteQuery, type UseInfiniteQueryResult } from '@tanstack/react-query';
import { useMemo } from 'react';
import { api, type DiscoverFilters, type MediaFilters } from '../lib/api';
import type { Media, MediaListResponse } from '@sakuya/shared';

/** The paging half of <MediaGrid>'s props, from the query that feeds it. */
export function gridFeed(query: UseInfiniteQueryResult) {
  return {
    hasNextPage: query.hasNextPage,
    isFetchingNextPage: query.isFetchingNextPage,
    isLoading: query.isLoading,
    error: query.error,
    // Asked for on every scroll near the end. Fetching the next page while the list is refetching would
    // cancel that, and one that failed waits for Retry instead of being asked for over and over.
    fetchNextPage: () => {
      if (query.hasNextPage && !query.isFetching && !query.isFetchNextPageError) void query.fetchNextPage();
    },
    onRetry: () => void (query.isFetchNextPageError ? query.fetchNextPage() : query.refetch()),
  };
}

/** A cursor-paged media feed, flattened into one list. */
function useInfiniteMedia<F>(
  key: string,
  filters: F,
  fetchPage: (filters: F, cursor?: string) => Promise<MediaListResponse>,
  enabled = true,
) {
  const query = useInfiniteQuery({
    enabled,
    queryKey: [key, filters],
    queryFn: ({ pageParam }) => fetchPage(filters, pageParam || undefined),
    initialPageParam: '',
    getNextPageParam: (last) => last.nextCursor ?? undefined,
    staleTime: 15_000,
  });

  const items = useMemo<Media[]>(() => query.data?.pages.flatMap((p) => p.items) ?? [], [query.data]);
  const total = query.data?.pages[0]?.total ?? 0;

  return { ...query, items, total, grid: gridFeed(query) };
}

export const useMediaInfinite = (filters: MediaFilters) => useInfiniteMedia('media', filters, api.mediaList);
export const useDiscoverInfinite = (filters: DiscoverFilters, enabled = true) =>
  useInfiniteMedia('discover', filters, api.discover, enabled);
