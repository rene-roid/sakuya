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

/**
 * Names the file a row stands for as '<device>:<inode>'. The device is its folder's: some layered
 * filesystems report another one for the files in it, and a missing file has only a folder to ask.
 *
 * `folders` saves asking again for every file of a folder, for as long as the files say it is the same one.
 */
export function fileIdOf(
  file: string,
  stat: { dev: number; ino: number },
  folders = new Map<string, { file: number; folder: number }>(),
): string | null {
  const dir = path.dirname(file);
  let known = folders.get(dir);
  if (known?.file !== stat.dev) {
    const folder = deviceOf(dir);
    if (folder === null) return null;
    known = { file: stat.dev, folder };
    folders.set(dir, known);
  }
  return `${known.folder}:${stat.ino}`;
}

/** The device part of a `fileIdOf`, null for a row no scan has seen since the id was added. */
export const deviceIn = (fileId: string | null) => (fileId === null ? null : Number(fileId.split(':')[0]));

/** The closest folder above a missing file that is still there, or null when even the root is gone. */
export function nearestFolder(file: string, rootPath: string): string | null {
  for (let dir = path.dirname(file); isUnder(dir, rootPath); dir = path.dirname(dir)) {
    if (fs.existsSync(dir)) return dir;
    if (dir === rootPath) return null;
  }
  return null;
}

/** Whether a drive is mounted at `dir` or above it, over the device a file there was on. */
export function hiddenUnderMount(dir: string, device: number | null): boolean {
  if (device === null) return false;
  for (let up = path.dirname(dir); ; up = path.dirname(up)) {
    if (deviceOf(up) === device) return true;
    if (up === path.dirname(up)) return false;
  }
}

/** When an empty folder last changed, null for one with something in it or that can't be read. */
function emptySince(dir: string): number | null {
  try {
    const entries = fs.opendirSync(dir);
    try {
      if (entries.readSync()) return null;
    } finally {
      entries.closeSync();
    }
    return fs.statSync(dir).mtimeMs;
  } catch {
    return null;
  }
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
  const dir = nearestFolder(file.path, rootPath);
  if (dir === null || file.indexedAt === null) return null;
  let since = seen.get(dir);
  if (since === undefined) {
    since = emptySince(dir);
    seen.set(dir, since);
  }
  return since !== null && since < file.indexedAt ? dir : null;
}
