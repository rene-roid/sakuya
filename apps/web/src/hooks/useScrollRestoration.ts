import { useEffect, useLayoutEffect, useRef } from 'react';
import { useLocation, useNavigationType } from 'react-router-dom';

const STORAGE_KEY = 'sakuya:scroll';
/** How long going back waits for the page to grow tall enough to scroll to where it was. */
const RESTORE_MS = 3000;

function storedPositions(): Record<string, number> {
  try {
    return JSON.parse(sessionStorage.getItem(STORAGE_KEY) ?? '{}');
  } catch {
    return {};
  }
}

/**
 * Opening another page starts it at the top. Going back, or reloading, returns to where the page was
 * left. The browser can't do that by itself: it scrolls before the list has loaded, while the page is
 * still too short. Changes to the query alone (filters) leave the scroll where it is.
 */
export function useScrollRestoration() {
  const { key: historyKey, pathname } = useLocation();
  // Every page the browser itself loads gets the key "default", whichever page it is.
  const key = historyKey === 'default' ? pathname : historyKey;
  const type = useNavigationType();
  const positions = useRef<Record<string, number>>();
  positions.current ??= storedPositions();
  const lastPathname = useRef<string>();
  const cancel = useRef(() => {});

  // Kept as it scrolls: by the time the location changes the next page has already been laid out.
  // A layout effect, so the scroll that change itself causes counts for the new page and not the old.
  useLayoutEffect(() => {
    const onScroll = () => (positions.current![key] = window.scrollY);
    window.addEventListener('scroll', onScroll, { passive: true });
    return () => window.removeEventListener('scroll', onScroll);
  }, [key]);

  useEffect(() => {
    const previous = history.scrollRestoration;
    history.scrollRestoration = 'manual';
    const save = () => sessionStorage.setItem(STORAGE_KEY, JSON.stringify(positions.current));
    window.addEventListener('pagehide', save);
    return () => {
      history.scrollRestoration = previous;
      window.removeEventListener('pagehide', save);
    };
  }, []);

  useLayoutEffect(() => {
    const samePage = lastPathname.current === pathname;
    lastPathname.current = pathname;
    // Leaves a scroll already under way alone: Explore puts its remembered filters back right after opening.
    if (type !== 'POP' && samePage) {
      positions.current![key] = window.scrollY;
      return;
    }
    cancel.current();
    if (type !== 'POP') document.documentElement.removeAttribute('data-nav-hidden');
    const target = type === 'POP' ? (positions.current![key] ?? 0) : 0;
    const until = performance.now() + RESTORE_MS;
    let frame = 0;
    let settled = 0;
    // Checked for a few frames after it gets there: a virtual list that mounts with the page scrolls
    // it back to where the window was when the list was first rendered.
    const restore = () => {
      if (Math.abs(window.scrollY - target) <= 1) settled += 1;
      else {
        settled = 0;
        window.scrollTo(0, target);
      }
      if (settled < 3 && performance.now() < until) frame = requestAnimationFrame(restore);
    };
    restore();
    // Whoever scrolls in the meantime has moved on.
    const input = ['wheel', 'touchmove', 'pointerdown', 'keydown'];
    cancel.current = () => {
      cancelAnimationFrame(frame);
      for (const name of input) window.removeEventListener(name, cancel.current);
    };
    for (const name of input) window.addEventListener(name, cancel.current, { passive: true });
  }, [key, pathname, type]);
}
