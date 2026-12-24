import { createContext, useContext, useRef, useState, type ReactNode } from 'react';
import { useQueryClient } from '@tanstack/react-query';
import type { DownloadItem, Job, JobType } from '@sakuya/shared';
import { toast, toastError } from '../components/Toast';
import { refetchMediaLists } from '../lib/mediaCache';
import { useEventSource } from './useEventSource';

/** The cached queries a finished job makes stale. Refetching media reloads every page scrolled so far. */
function staleKeys(type: JobType): string[] {
  switch (type) {
    case 'transcode':
      return [];
    case 'backup':
      return ['backups'];
    case 'downloader-install':
      return ['downloader-status'];
    case 'hash':
      return ['tagger', 'similar', 'duplicates'];
    case 'cleanup':
      return ['system', 'tags', 'trash'];
    case 'embeddings':
      return ['semantic-status'];
    case 'model-download':
      return ['tagger', 'settings', 'semantic-status', 'character-status'];
    default:
      return [
        'media',
        'media-detail',
        'dashboard',
        'libraries',
        'tags',
        'tags-summary',
        'system',
        // How many files each kind of indexing still has to do.
        'tagger',
        'semantic-status',
        'character-status',
        ...(type === 'characters' ? ['characters', 'character', 'character-media', 'character-faces', 'media-detections'] : []),
      ];
  }
}

const JobsContext = createContext<Job[]>([]);

export function useJobs() {
  return useContext(JobsContext);
}

export function JobsProvider({ children }: { children: ReactNode }) {
  const [jobs, setJobs] = useState<Job[]>([]);
  const queryClient = useQueryClient();
  const knownStatus = useRef(new Map<number, string>());
  // Whether the page may have loaded something before the stream's next snapshot. The first one comes right
  // after the page loads, unless the tab was opened in the background.
  const catchUp = useRef(document.hidden);

  const refetchAfter = (finished: Job[]) => {
    // Collected first: several jobs finish together, and refetching a list twice cancels the first try.
    const keys = new Set(finished.flatMap(({ type }) => staleKeys(type)));
    for (const key of keys) queryClient.invalidateQueries({ queryKey: [key] });
    // Search by description also says whether it can run: the model is there, and files are indexed.
    if (keys.has('semantic-status') && !keys.has('media')) refetchMediaLists(queryClient, (f) => !!f.describe);
  };

  useEventSource('/api/jobs/stream', (data) => {
    if (data.type === 'snapshot') {
      const all: Job[] = data.jobs;
      setJobs(all);
      const known = knownStatus.current;
      if (catchUp.current) refetchAfter(all.filter((job) => job.status === 'done' && known.get(job.id) !== 'done'));
      catchUp.current = true;
      for (const job of all) known.set(job.id, job.status);
      return;
    }
    if (data.type === 'download') {
      const item: DownloadItem = data.item;
      if (item.status === 'done') toast(`Downloaded — ${item.url}`);
      else toastError(`Download failed — ${item.url}`);
      return;
    }
    const job: Job = data.job;
    setJobs((prev) => {
      const idx = prev.findIndex((j) => j.id === job.id);
      if (idx === -1) return [job, ...prev].slice(0, 50);
      const next = [...prev];
      next[idx] = job;
      return next;
    });
    const prevStatus = knownStatus.current.get(job.id);
    knownStatus.current.set(job.id, job.status);
    if (prevStatus !== 'done' && job.status === 'done') {
      toast(`${job.label} — done`);
      refetchAfter([job]);
    }
    if (prevStatus !== 'error' && job.status === 'error') {
      toastError(`${job.label} — failed`);
    }
  });

  return <JobsContext.Provider value={jobs}>{children}</JobsContext.Provider>;
}
