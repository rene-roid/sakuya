import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import type { Media } from '@sakuya/shared';

export interface SelectionApi {
  /** True while the grid is in multi-select mode (cards toggle instead of opening). */
  active: boolean;
  ids: Set<number>;
  enter: () => void;
  exit: () => void;
  /** Card click while in select mode. `shift` extends from the last-clicked card. */
  click: (index: number, shift: boolean) => void;
  /** Used by "select all N matching", which resolves ids on the server. */
  replace: (ids: number[]) => void;
}

/** The ids from the card `anchorId` to the one at `index`, or null when the anchor is no longer listed. */
export function idsBetween(items: Media[], anchorId: number, index: number): number[] | null {
  const anchor = items.findIndex((item) => item.id === anchorId);
  if (anchor < 0) return null;
  return items.slice(Math.min(anchor, index), Math.max(anchor, index) + 1).map((item) => item.id);
}

/**
 * Multi-select state for a media grid.
 *
 * `items` is the loaded (paginated) window, which is what index-based range selection walks.
 * Selected ids may legitimately point outside it — "select all matching" pulls ids straight
 * from the server — so consumers must resolve metadata by id rather than assuming membership.
 *
 * `resetKey` should change whenever the underlying query changes (filters, board, library):
 * ids from a previous result set would otherwise linger and get bulk-edited by accident.
 */
export function useSelection(items: Media[], resetKey: string): SelectionApi {
  const [active, setActive] = useState(false);
  const [ids, setIds] = useState<Set<number>>(new Set());
  // An id rather than an index: new files or a deletion shift the cards between two clicks.
  const anchorRef = useRef<number | null>(null);

  const clear = useCallback(() => {
    setIds(new Set());
    anchorRef.current = null;
  }, []);

  const exit = useCallback(() => {
    setActive(false);
    clear();
  }, [clear]);

  // A new query means a different result set; carrying a selection across it is never right.
  useEffect(() => {
    clear();
  }, [resetKey, clear]);

  const toggle = useCallback((id: number) => {
    setIds((prev) => {
      const next = new Set(prev);
      if (next.has(id)) next.delete(id);
      else next.add(id);
      return next;
    });
  }, []);

  const click = useCallback(
    (index: number, shift: boolean) => {
      const item = items[index];
      if (!item) return;
      const anchor = anchorRef.current;
      const range = shift && anchor !== null && anchor !== item.id && idsBetween(items, anchor, index);
      // Range extension adds rather than toggles, matching file-manager behaviour.
      if (range) return setIds((prev) => new Set([...prev, ...range]));
      anchorRef.current = item.id;
      toggle(item.id);
    },
    [items, toggle],
  );

  const selectAllLoaded = useCallback(() => {
    setIds(new Set(items.map((item) => item.id)));
  }, [items]);

  const replace = useCallback((next: number[]) => {
    setIds(new Set(next));
    anchorRef.current = null;
  }, []);

  const enter = useCallback(() => setActive(true), []);

  useEffect(() => {
    if (!active) return;
    function onKeyDown(e: KeyboardEvent) {
      const target = e.target as HTMLElement | null;
      // Don't hijack keys while the user is typing in a filter field, or anywhere in a dialog: Escape
      // there closes the dialog, not select mode.
      if (target && (target.tagName === 'INPUT' || target.tagName === 'TEXTAREA' || target.isContentEditable)) return;
      if (target?.closest('dialog')) return;
      if (e.key === 'Escape') {
        e.preventDefault();
        exit();
      } else if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'a') {
        e.preventDefault();
        selectAllLoaded();
      }
    }
    window.addEventListener('keydown', onKeyDown);
    return () => window.removeEventListener('keydown', onKeyDown);
  }, [active, exit, selectAllLoaded]);

  return useMemo(() => ({ active, ids, enter, exit, click, replace }), [active, ids, enter, exit, click, replace]);
}
