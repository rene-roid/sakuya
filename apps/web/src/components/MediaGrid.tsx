import { useCallback, useEffect, useLayoutEffect, useRef, useState, type ReactNode } from 'react';
import { useWindowVirtualizer } from '@tanstack/react-virtual';
import type { Media } from '@sakuya/shared';
import type { Press } from '../lib/pressable';
import { MediaCard } from './MediaCard';
import { LoadError } from './LoadError';
import type { SelectionApi } from '../hooks/useSelection';

const GAP = 14;
const MIN_COL = 190;

interface MediaGridProps {
  items: Media[];
  hasNextPage: boolean;
  isFetchingNextPage: boolean;
  fetchNextPage: () => void;
  isLoading: boolean;
  /** Why the feed, or its next page, could not be loaded. */
  error?: Error | null;
  onRetry?: () => void;
  onOpen: (index: number) => void;
  /** When passed, the grid supports multi-select: click toggles, shift extends, ctrl/cmd enters. */
  selection?: SelectionApi;
  /** Cards get Discover's feedback menu. */
  discoverMenu?: boolean;
  /** Shown instead of the default when there are no items. */
  empty?: ReactNode;
}

export function MediaGrid({
  items,
  hasNextPage,
  isFetchingNextPage,
  fetchNextPage,
  isLoading,
  error,
  onRetry,
  onOpen,
  selection,
  discoverMenu,
  empty,
}: MediaGridProps) {
  // State rather than a ref: the container goes away with the last item and comes back as another element.
  const [container, setContainer] = useState<HTMLDivElement | null>(null);
  const [width, setWidth] = useState(0);
  const [scrollMargin, setScrollMargin] = useState(0);

  useLayoutEffect(() => {
    if (!container) return;
    const measure = () => {
      setWidth(container.clientWidth);
      setScrollMargin(container.getBoundingClientRect().top + window.scrollY);
    };
    // Now as well, so the first thing painted already has the right columns.
    measure();
    const observer = new ResizeObserver(measure);
    observer.observe(container);
    return () => observer.disconnect();
  }, [container]);

  // MediaCard is memoized, so this handler has to keep one identity for the life of the grid.
  // It can't close over `selection` directly: that object carries `ids`, so it changes on every
  // click and would invalidate all visible cards. Reading both through a ref keeps the callback
  // stable while still acting on the current selection.
  const latest = useRef({ selection, onOpen });
  latest.current = { selection, onOpen };

  const handleActivate = useCallback((index: number, e: Press) => {
    const { selection, onOpen } = latest.current;
    if (selection?.active) return selection.click(index, e.shiftKey);
    // Ctrl/Cmd-click is the shortcut into select mode from a normal grid.
    if (selection && (e.ctrlKey || e.metaKey)) {
      selection.enter();
      return selection.click(index, false);
    }
    onOpen(index);
  }, []);

  const cols = Math.max(2, Math.floor((width + GAP) / (MIN_COL + GAP)));
  const colWidth = width > 0 ? (width - GAP * (cols - 1)) / cols : MIN_COL;
  const rowHeight = colWidth + GAP;
  const rowCount = Math.ceil(items.length / cols);

  const virtualizer = useWindowVirtualizer({
    count: rowCount,
    estimateSize: () => rowHeight,
    overscan: 4,
    scrollMargin,
  });
  const virtualRows = virtualizer.getVirtualItems();

  useEffect(() => {
    virtualizer.measure();
  }, [rowHeight, virtualizer]);

  useEffect(() => {
    const lastRow = virtualRows[virtualRows.length - 1];
    // No rows with more to come: everything loaded so far was deleted.
    const nearEnd = lastRow ? lastRow.index >= rowCount - 3 : rowCount === 0;
    if (nearEnd && hasNextPage && !isFetchingNextPage) fetchNextPage();
  }, [virtualRows, rowCount, hasNextPage, isFetchingNextPage, fetchNextPage]);

  if (error && items.length === 0) return <LoadError error={error} onRetry={onRetry} />;
  if (!isLoading && items.length === 0 && !hasNextPage) {
    if (empty) return <>{empty}</>;
    return (
      <div className="flex flex-col items-center justify-center py-20 text-zinc-500">
        <div className="mb-2.5 text-[34px]">◌</div>
        <div className="text-sm font-semibold text-zinc-400">No media matches these filters</div>
        <div className="mt-1 text-[12.5px]">Try removing a tag or switching the type filter.</div>
      </div>
    );
  }

  return (
    <div ref={setContainer}>
      <div className="relative w-full" style={{ height: virtualizer.getTotalSize() }}>
        {virtualRows.map((row) => {
          const start = row.index * cols;
          const rowItems = items.slice(start, start + cols);
          return (
            <div
              key={row.key}
              className="absolute left-0 top-0 flex w-full"
              style={{ transform: `translateY(${row.start - scrollMargin}px)`, gap: GAP }}
            >
              {rowItems.map((item, i) => (
                <div key={item.id} style={{ width: colWidth }}>
                  <MediaCard
                    item={item}
                    index={start + i}
                    selectMode={selection?.active}
                    selected={selection?.ids.has(item.id)}
                    onActivate={handleActivate}
                    discoverMenu={discoverMenu}
                  />
                </div>
              ))}
            </div>
          );
        })}
      </div>
      {(isFetchingNextPage || isLoading) && (
        <div role="status" className="py-6 text-center text-[12.5px] text-zinc-500">
          Loading…
        </div>
      )}
      {error && !isFetchingNextPage && <LoadError error={error} onRetry={onRetry} />}
    </div>
  );
}
