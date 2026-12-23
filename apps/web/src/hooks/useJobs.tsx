import { createContext, useContext, useRef, useState, type ReactNode } from 'react';
import { useQueryClient } from '@tanstack/react-query';
import type { DownloadItem, Job, JobType } from '@sakuya/shared';
import { toast } from '../components/Toast';
import { useEventSource } from './useEventSource';

/** The cached queries a finished job makes stale. Refetching media reloads every page scrolled so far. */
function staleKeys(type: JobType): string[] {
  switch (type) {
    case 'backup':
    case 'transcode':
    case 'hash':
    case 'downloader-install':
      return [];
    case 'embeddings':
      return ['semantic-status'];
    case 'model-download':
      return ['tagger', 'settings', 'semantic-status'];
    default:
      return ['media', 'media-detail', 'dashboard', 'libraries', 'tags', ...(type === 'tag' ? ['tagger'] : [])];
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
  const connected = useRef(false);

  const refetchAfter = (finished: Job[]) => {
    // Collected first: several jobs finish together, and refetching a list twice cancels the first try.
    const keys = new Set(finished.flatMap(({ type }) => staleKeys(type)));
    for (const key of keys) queryClient.invalidateQueries({ queryKey: [key] });
  };

  useEventSource('/api/jobs/stream', (data) => {
    if (data.type === 'snapshot') {
      const all: Job[] = data.jobs;
      setJobs(all);
      const known = knownStatus.current;
      // On the first connect everything on the page is new anyway. Later ones follow a hidden tab or a
      // lost connection, so refetch what changed meanwhile.
      if (connected.current) refetchAfter(all.filter((job) => job.status === 'done' && known.get(job.id) !== 'done'));
      connected.current = true;
      for (const job of all) known.set(job.id, job.status);
      return;
    }
    if (data.type === 'download') {
      const item: DownloadItem = data.item;
      toast(`${item.status === 'done' ? 'Downloaded' : 'Download failed'} — ${item.url}`);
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
      toast(`${job.label} — failed`);
    }
  });

  return <JobsContext.Provider value={jobs}>{children}</JobsContext.Provider>;
}
