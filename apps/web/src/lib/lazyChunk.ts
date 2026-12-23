import { lazy, type ComponentType } from 'react';

const RELOADED_AT = 'sakuya:chunk-reload';

/**
 * `lazy`, for a tab that outlives its build. An update replaces the hashed chunks, so a tab opened before
 * it asks for one that is gone. Reloading picks up the new build; at most once a minute, so a chunk that
 * stays missing can't loop. Only something being shown reloads: a failed preload is left for later.
 */
// eslint-disable-next-line @typescript-eslint/no-explicit-any -- the same constraint as React's own `lazy`
export function lazyChunk<T extends ComponentType<any>>(load: () => Promise<{ default: T }>) {
  return lazy(async () => {
    try {
      return await load();
    } catch (err) {
      if (Date.now() - Number(sessionStorage.getItem(RELOADED_AT)) < 60_000) throw err;
      sessionStorage.setItem(RELOADED_AT, String(Date.now()));
      window.location.reload();
      return new Promise<never>(() => {});
    }
  });
}
