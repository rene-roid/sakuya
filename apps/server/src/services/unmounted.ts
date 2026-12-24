import fs from 'node:fs';
import path from 'node:path';
import { isUnder } from '../lib/paths';

/** The filesystem a folder is on, or null when it can't be read. A drive that isn't mounted changes it. */
export function deviceOf(dir: string): number | null {
  try {
    return fs.statSync(dir).dev;
  } catch {
    return null;
  }
}

/** When an empty folder last changed, null for one with something in it. Throws when it isn't there. */
function emptySince(dir: string): number | null {
  const entries = fs.opendirSync(dir);
  try {
    if (entries.readSync()) return null;
  } finally {
    entries.closeSync();
  }
  return fs.statSync(dir).mtimeMs;
}

/**
 * The empty folder a missing file seems to have been mounted over, or null when it was simply deleted
 * or moved. An unmounted drive leaves its mount point behind, empty and last changed before the file was
 * ever indexed there. Taking files out of a real folder changes that folder's time instead.
 *
 * `seen` remembers each folder looked at, for a caller with many files to ask about.
 */
export function unmountedFolder(
  file: { path: string; indexedAt: number | null },
  rootPath: string,
  seen = new Map<string, number | null>(),
): string | null {
  for (let dir = path.dirname(file.path); isUnder(dir, rootPath); dir = path.dirname(dir)) {
    let since = seen.get(dir);
    if (since === undefined) {
      try {
        since = emptySince(dir);
      } catch {
        if (dir === rootPath) return null;
        continue; // gone as well: the nearest folder still there decides
      }
      seen.set(dir, since);
    }
    return since !== null && file.indexedAt !== null && since < file.indexedAt ? dir : null;
  }
  return null;
}
