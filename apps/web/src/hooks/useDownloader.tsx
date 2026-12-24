import { createContext, useContext, useState, type ReactNode } from 'react';
import { useQueryClient } from '@tanstack/react-query';
import type { DownloadBatchWithItems, DownloadItem, DownloadLogLine } from '@sakuya/shared';
import { useEventSource } from './useEventSource';

/** Null until the server has sent the queue. */
const BatchesContext = createContext<DownloadBatchWithItems[] | null>(null);
/** Apart from the queue: gallery-dl writes a line per file, and each one would redraw every download. */
const LogsContext = createContext<Record<number, DownloadLogLine[]>>({});

export const useDownloadBatches = () => useContext(BatchesContext);
export const useDownloadLogs = () => useContext(LogsContext);

const MAX_LOG_LINES = 500;

export function DownloaderProvider({ children }: { children: ReactNode }) {
  const [batches, setBatches] = useState<DownloadBatchWithItems[] | null>(null);
  const [logs, setLogs] = useState<Record<number, DownloadLogLine[]>>({});
  const queryClient = useQueryClient();

  useEventSource('/api/downloader/stream', (data) => {
    if (data.type === 'snapshot') {
      setBatches(data.batches);
      // Lines written while the stream was closed are only in the stored log.
      queryClient.invalidateQueries({ queryKey: ['download-logs'] });
      return;
    }

    if (data.type === 'batch') {
      const batch: DownloadBatchWithItems = data.batch;
      setBatches((prev) =>
        prev?.some((b) => b.id === batch.id)
          ? prev.map((b) => (b.id === batch.id ? batch : b))
          : [batch, ...(prev ?? [])],
      );
      return;
    }

    if (data.type === 'item') {
      const item: DownloadItem = data.item;
      setBatches((prev) =>
        (prev ?? []).map((batch) =>
          batch.id === item.batchId
            ? {
                ...batch,
                items: batch.items.some((i) => i.id === item.id)
                  ? batch.items.map((i) => (i.id === item.id ? item : i))
                  : [...batch.items, item],
              }
            : batch,
        ),
      );
      return;
    }

    if (data.type === 'log') {
      const log: DownloadLogLine = data.log;
      setLogs((prev) => {
        const existing = prev[log.itemId] ?? [];
        return { ...prev, [log.itemId]: [...existing, log].slice(-MAX_LOG_LINES) };
      });
      return;
    }

    if (data.type === 'removed') {
      const { id, batchId } = data as { id: number; batchId: number };
      setBatches((prev) =>
        (prev ?? []).map((batch) =>
          batch.id === batchId ? { ...batch, items: batch.items.filter((i) => i.id !== id) } : batch,
        ),
      );
      setLogs((prev) => {
        const next = { ...prev };
        delete next[id];
        return next;
      });
    }
  });

  return (
    <BatchesContext.Provider value={batches}>
      <LogsContext.Provider value={logs}>{children}</LogsContext.Provider>
    </BatchesContext.Provider>
  );
}
