import { useSyncExternalStore } from 'react';
import type { QueryClient } from '@tanstack/react-query';
import { toast } from '../components/Toast';

export interface UploadRow {
  id: string;
  label: string;
  libraryName: string;
  status: 'uploading' | 'done' | 'error';
  progress: number;
}

// Uploads live outside any page so they keep going, and keep reporting, after you navigate away.
let rows: UploadRow[] = [];
const listeners = new Set<() => void>();

function set(next: UploadRow[]) {
  rows = next;
  for (const listener of listeners) listener();
}

function update(id: string, patch: Partial<UploadRow>) {
  set(rows.map((r) => (r.id === id ? { ...r, ...patch } : r)));
}

export function dismissUpload(id: string) {
  set(rows.filter((r) => r.id !== id));
}

export function useUploads(): UploadRow[] {
  return useSyncExternalStore(
    (listener) => {
      listeners.add(listener);
      return () => listeners.delete(listener);
    },
    () => rows,
  );
}

const DONE_LINGER_MS = 4000;

interface UploadResult {
  mediaIds?: number[];
  rejected?: string[];
  error?: string;
}

/** Sends one file as the request body, which the server streams to disk. Never rejects. */
function send(file: File, libraryId: number, onProgress: (sentBytes: number) => void): Promise<UploadResult> {
  return new Promise((resolve) => {
    const xhr = new XMLHttpRequest();
    xhr.open('POST', `/api/uploads/raw?${new URLSearchParams({ libraryId: String(libraryId), name: file.name })}`);
    xhr.setRequestHeader('Content-Type', 'application/octet-stream');
    xhr.setRequestHeader('X-Sakuya', '1');
    xhr.upload.onprogress = (e) => onProgress(e.loaded);
    xhr.onload = () => {
      let body: UploadResult = {};
      try {
        body = JSON.parse(xhr.responseText);
      } catch {
        // A proxy error page isn't JSON; the status code still says what happened.
      }
      const ok = xhr.status >= 200 && xhr.status < 300;
      resolve(ok ? body : { error: body.error ?? `error ${xhr.status}` });
    };
    xhr.onerror = () => resolve({ error: 'the server could not be reached' });
    xhr.send(file);
  });
}

const names = (list: string[]) =>
  list.length > 3 ? `${list.slice(0, 3).join(', ')} and ${list.length - 3} more` : list.join(', ');

/** Uploads files into a library, tracked in the upload tray. */
export async function startUpload(
  files: FileList | File[],
  library: { id: number; name: string },
  queryClient: QueryClient,
): Promise<void> {
  const list = Array.from(files);
  if (!list.length) return;
  const id = `${Date.now()}-${Math.random().toString(36).slice(2)}`;
  const label = list.length === 1 ? list[0].name : `${list.length} files`;
  set([{ id, label, libraryName: library.name, status: 'uploading', progress: 0 }, ...rows]);

  const totalBytes = list.reduce((sum, file) => sum + file.size, 0) || 1;
  let sentBytes = 0;
  let added = 0;
  const rejected: string[] = [];
  const failed: string[] = [];
  let reason = '';
  for (const file of list) {
    const result = await send(file, library.id, (sent) =>
      update(id, { progress: Math.min(100, Math.round(((sentBytes + sent) / totalBytes) * 100)) }),
    );
    sentBytes += file.size;
    added += result.mediaIds?.length ?? 0;
    rejected.push(...(result.rejected ?? []));
    if (result.error) {
      failed.push(file.name);
      reason = result.error;
    }
  }

  const ok = added > 0 && failed.length === 0;
  update(id, { status: ok ? 'done' : 'error', progress: ok ? 100 : 0 });
  // One message: the toaster shows one at a time. The names matter, because the rest did arrive.
  const problems = [
    rejected.length && `Skipped ${names(rejected)}: not a supported image or video`,
    failed.length && `Upload failed for ${names(failed)}: ${reason}`,
  ].filter(Boolean);
  if (problems.length) toast(problems.join('. '));
  if (added > 0) {
    queryClient.invalidateQueries({ queryKey: ['media'] });
    queryClient.invalidateQueries({ queryKey: ['dashboard'] });
    queryClient.invalidateQueries({ queryKey: ['libraries'] });
  }
  if (ok) setTimeout(() => dismissUpload(id), DONE_LINGER_MS);
}
