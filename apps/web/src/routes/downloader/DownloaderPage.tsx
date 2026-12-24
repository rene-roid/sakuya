import { memo, useEffect, useMemo, useRef, useState, type ReactNode } from 'react';
import { keepPreviousData, useMutation, useQuery, useQueryClient } from '@tanstack/react-query';
import { ChevronDown, ChevronRight, Download, Pause, Play, RotateCcw, SkipForward, Trash2, Upload as UploadIcon, X } from 'lucide-react';
import type { DownloadBatchWithItems, DownloadItem, DownloadItemStatus } from '@sakuya/shared';
import { api } from '../../lib/api';
import { toast, toastError } from '../../components/Toast';
import { movedToTrashMessage } from '../../lib/trash';
import { Modal } from '../../components/Modal';
import { useDebounce } from '../../hooks/useDebounce';
import { usePatchSettings, useSettings } from '../../hooks/useSettings';
import { useJobs } from '../../hooks/useJobs';
import { DownloaderProvider, useDownloadBatches, useDownloadLogs } from '../../hooks/useDownloader';
import { DownloaderConsole } from './DownloaderConsole';

const STATUS_COLOR: Record<DownloadItemStatus, string> = {
  queued: 'text-zinc-500',
  running: 'text-amber-500',
  paused: 'text-sky-400',
  done: 'text-green-500',
  error: 'text-red-500',
  skipped: 'text-zinc-600',
};

export function DownloaderPage() {
  return (
    <DownloaderProvider>
      <Downloader />
    </DownloaderProvider>
  );
}

function Downloader() {
  const { data: status } = useQuery({ queryKey: ['downloader-status'], queryFn: api.downloaderStatus });
  const { data: libraries } = useQuery({ queryKey: ['libraries'], queryFn: api.libraries });
  const { data: cookies } = useQuery({ queryKey: ['downloader-cookies'], queryFn: api.listCookies });
  const settings = useSettings();
  const jobs = useJobs();
  const batches = useDownloadBatches();
  const queryClient = useQueryClient();

  const installJob = jobs.find(
    (j) => j.type === 'downloader-install' && (j.status === 'running' || j.status === 'queued'),
  );

  const installMutation = useMutation({
    mutationFn: () => api.installDownloader(),
    onSuccess: () => toast('Installing gallery-dl…'),
  });

  const [tab, setTab] = useState<'downloads' | 'console'>('downloads');
  const [urlsText, setUrlsText] = useState('');
  const [libraryId, setLibraryId] = useState<number | ''>('');
  const [folderPath, setFolderPath] = useState('');
  const [cookieFileId, setCookieFileId] = useState<number | ''>('');
  const [extraArgs, setExtraArgs] = useState('');
  const cookieInputRef = useRef<HTMLInputElement>(null);

  // A folder that already belongs to a library pins the download to that library.
  const debouncedPath = useDebounce(folderPath.trim(), 400);
  const { data: resolved, isPlaceholderData } = useQuery({
    queryKey: ['resolve-path', debouncedPath],
    queryFn: () => api.resolveDownloaderPath(debouncedPath),
    enabled: !!debouncedPath,
    placeholderData: keepPreviousData,
  });
  const lockedLibrary = folderPath.trim() ? (resolved?.library ?? null) : null;
  // Only a lookup of the current path may pick the library: placeholder data is the previous path's.
  useEffect(() => {
    if (lockedLibrary && !isPlaceholderData) setLibraryId(lockedLibrary.id);
  }, [lockedLibrary, isPlaceholderData]);

  const uploadCookiesMutation = useMutation({
    mutationFn: (files: File[]) => api.uploadCookies(files),
    onSuccess: () => {
      queryClient.invalidateQueries({ queryKey: ['downloader-cookies'] });
      toast('Cookie file(s) uploaded');
    },
  });

  const deleteCookieMutation = useMutation({
    mutationFn: (id: number) => api.deleteCookie(id),
    onSuccess: () => {
      setCookieFileId('');
      queryClient.invalidateQueries({ queryKey: ['downloader-cookies'] });
      toast('Cookie file removed');
    },
  });

  const urls = urlsText
    .split('\n')
    .map((l) => l.trim())
    .filter(Boolean);

  const createBatchMutation = useMutation({
    mutationFn: () =>
      api.createDownloadBatch({
        libraryId: Number(libraryId),
        folderPath: folderPath.trim(),
        urls,
        extraArgs: extraArgs.trim() || undefined,
        cookieFileId: cookieFileId === '' ? null : Number(cookieFileId),
      }),
    onSuccess: () => {
      setUrlsText('');
      toast('Download batch queued');
    },
  });

  const concurrencyMutation = usePatchSettings();
  const concurrency = settings?.downloader_concurrency ?? '2';

  const urlCount = urls.length;
  const canSubmit = urlCount > 0 && !!folderPath.trim() && libraryId !== '';

  return (
    <div className="fade-in mx-auto max-w-[1000px] px-4 sm:px-8 pb-16 pt-7">
      <div className="mb-6 flex flex-wrap items-center justify-between gap-x-4 gap-y-3">
        <div>
          <div className="text-[22px] font-bold">Downloader</div>
          <div className="mt-0.5 text-[13px] text-zinc-500">Batch-download media from URLs with gallery-dl.</div>
        </div>
        <label className="flex items-center gap-2" title="How many downloads run at once, 1 to 8">
          <span className="text-[12px] text-zinc-500">Parallel downloads</span>
          <input
            // The field starts over when the setting arrives or changes elsewhere.
            key={concurrency}
            type="number"
            min={1}
            max={8}
            disabled={!settings}
            defaultValue={concurrency}
            onKeyDown={(e) => e.key === 'Enter' && e.currentTarget.blur()}
            onBlur={(e) => {
              const next = String(Math.min(8, Math.max(1, Math.round(Number(e.target.value)) || Number(concurrency))));
              e.target.value = next;
              if (next !== concurrency) concurrencyMutation.mutate({ downloader_concurrency: next });
            }}
            className="w-16 rounded-field border border-line bg-zinc-900 px-2 py-1.5 text-[13px] text-zinc-100 outline-none"
          />
        </label>
      </div>

      {status && !status.installed && (
        <div className="mb-5 flex flex-wrap items-center justify-between gap-3 rounded-xl border border-amber-900/50 bg-amber-950/20 px-4 py-3">
          <div>
            <div className="text-[13px] font-semibold text-amber-400">gallery-dl isn't installed</div>
            <div className="text-[12px] text-amber-600/80">
              {installJob ? installJob.log || 'Installing…' : 'Install the bundled gallery-dl binary to start downloading.'}
            </div>
          </div>
          <button
            disabled={!!installJob || installMutation.isPending}
            onClick={() => installMutation.mutate()}
            className="cursor-pointer rounded-btn bg-accent px-3.5 py-1.5 text-[12.5px] font-semibold text-white disabled:opacity-40"
          >
            {installJob ? 'Installing…' : 'Install'}
          </button>
        </div>
      )}

      <div className="mb-6 flex gap-1 rounded-panel border border-line bg-zinc-900 p-1">
        {(['downloads', 'console'] as const).map((t) => (
          <button
            key={t}
            onClick={() => setTab(t)}
            className={`flex-1 cursor-pointer rounded-btn py-1.5 text-[12.5px] font-semibold capitalize transition-colors ${
              tab === t ? 'bg-accent text-white' : 'text-zinc-500 hover:text-zinc-300'
            }`}
          >
            {t}
          </button>
        ))}
      </div>

      {tab === 'console' && <DownloaderConsole />}

      {tab === 'downloads' && (
        <>
      <div className="mb-6 rounded-xl border border-line bg-surface p-4">
        <div className="mb-3 text-[13.5px] font-bold">New download</div>
        <textarea
          value={urlsText}
          onChange={(e) => setUrlsText(e.target.value)}
          placeholder="One URL per line…"
          aria-label="URLs to download, one per line"
          rows={4}
          className="mb-3 w-full resize-y rounded-field border border-line bg-zinc-900 px-3 py-2 font-mono text-[12.5px] text-zinc-100 outline-none placeholder:text-zinc-600"
        />
        <div className="mb-3 grid grid-cols-1 gap-2.5 sm:grid-cols-2">
          <div>
            <div className="mb-1 text-[11px] font-semibold text-zinc-500">Library</div>
            <select
              aria-label="Library"
              value={libraryId}
              onChange={(e) => {
                const id = e.target.value ? Number(e.target.value) : '';
                setLibraryId(id);
                // A folder of another library can't come along; a new one typed by hand can.
                if (!folderPath.trim() || lockedLibrary) {
                  setFolderPath(libraries?.find((l) => l.id === id)?.folders[0]?.path ?? '');
                }
              }}
              className="w-full rounded-field border border-line bg-zinc-900 px-2.5 py-[7px] text-[13px] text-zinc-100 outline-none"
            >
              <option value="">Select a library…</option>
              {(libraries ?? []).map((lib) => (
                <option key={lib.id} value={lib.id}>
                  {lib.name}
                </option>
              ))}
            </select>
          </div>
          <div>
            <div className="mb-1 text-[11px] font-semibold text-zinc-500">Destination folder</div>
            <input
              value={folderPath}
              onChange={(e) => setFolderPath(e.target.value)}
              placeholder="/absolute/path/to/folder"
              aria-label="Destination folder"
              className="w-full rounded-field border border-line bg-zinc-900 px-2.5 py-[7px] font-mono text-[12.5px] text-zinc-100 outline-none placeholder:text-zinc-600"
            />
            {lockedLibrary && (
              <div className="mt-1 text-[11px] text-zinc-500">
                Part of <span className="font-semibold text-zinc-300">{lockedLibrary.name}</span>, so downloads go to that
                library.
              </div>
            )}
          </div>
        </div>
        <div className="mb-3 grid grid-cols-1 gap-2.5 sm:grid-cols-2">
          <div>
            <div className="mb-1 text-[11px] font-semibold text-zinc-500">Cookie file (optional)</div>
            <div className="flex gap-2">
              <select
                aria-label="Cookie file"
                value={cookieFileId}
                onChange={(e) => setCookieFileId(e.target.value ? Number(e.target.value) : '')}
                className="min-w-0 flex-1 rounded-field border border-line bg-zinc-900 px-2.5 py-[7px] text-[13px] text-zinc-100 outline-none"
              >
                <option value="">None</option>
                {(cookies ?? []).map((c) => (
                  <option key={c.id} value={c.id}>
                    {c.filename}
                  </option>
                ))}
              </select>
              <input
                ref={cookieInputRef}
                type="file"
                multiple
                className="hidden"
                onChange={(e) => {
                  const files = Array.from(e.target.files ?? []);
                  if (files.length) uploadCookiesMutation.mutate(files);
                  e.target.value = '';
                }}
              />
              <button
                onClick={() => cookieInputRef.current?.click()}
                title="Upload cookie file"
                className="cursor-pointer rounded-btn border border-line px-2.5 py-[7px] text-zinc-400 hover:text-zinc-200"
              >
                <UploadIcon size={14} />
              </button>
              <button
                disabled={cookieFileId === '' || deleteCookieMutation.isPending}
                onClick={() => cookieFileId !== '' && deleteCookieMutation.mutate(Number(cookieFileId))}
                title="Delete selected cookie file"
                className="cursor-pointer rounded-btn border border-line px-2.5 py-[7px] text-zinc-400 hover:text-red-400 disabled:opacity-40"
              >
                <X size={14} />
              </button>
            </div>
          </div>
          <div>
            <div className="mb-1 text-[11px] font-semibold text-zinc-500">Custom gallery-dl args (optional)</div>
            <input
              value={extraArgs}
              onChange={(e) => setExtraArgs(e.target.value)}
              placeholder="e.g. --range 1-20 --write-metadata"
              aria-label="Custom gallery-dl args"
              className="w-full rounded-field border border-line bg-zinc-900 px-2.5 py-[7px] font-mono text-[12.5px] text-zinc-100 outline-none placeholder:text-zinc-600"
            />
          </div>
        </div>
        <div className="flex items-center justify-between">
          <div className="text-[11.5px] text-zinc-600">
            {urlCount} URL{urlCount === 1 ? '' : 's'}
          </div>
          <button
            disabled={!canSubmit || createBatchMutation.isPending || !status?.installed}
            onClick={() => createBatchMutation.mutate()}
            className="flex cursor-pointer items-center gap-1.5 rounded-field bg-accent px-4 py-[7px] text-[12.5px] font-semibold text-white disabled:opacity-40"
          >
            <Download size={14} /> Start download
          </button>
        </div>
      </div>

      <div className="mb-3 text-[13.5px] font-bold">Queue</div>
      {!batches?.length && (
        <div className="text-[12.5px] text-zinc-600">{batches ? 'No downloads yet.' : 'Loading the queue…'}</div>
      )}
      <div className="flex flex-col gap-4">
        {batches?.map((batch) => (
          <BatchCard key={batch.id} batch={batch} />
        ))}
      </div>
        </>
      )}
    </div>
  );
}

const BatchCard = memo(function BatchCard({ batch }: { batch: DownloadBatchWithItems }) {
  if (batch.items.length === 0) return null;
  return (
    <div>
      <div className="mb-1.5 truncate font-mono text-[11.5px] text-zinc-500">{batch.folderPath}</div>
      <div className="flex flex-col gap-1.5">
        {batch.items.map((item) => (
          <ItemRow key={item.id} item={item} />
        ))}
      </div>
    </div>
  );
});

const ItemRow = memo(function ItemRow({ item }: { item: DownloadItem }) {
  const [expanded, setExpanded] = useState(false);
  const [removing, setRemoving] = useState(false);
  const queryClient = useQueryClient();

  const remove = (deleteFiles: boolean) =>
    api.removeDownloadItem(item.id, deleteFiles).then((res) => {
      setRemoving(false);
      if (deleteFiles) toast(movedToTrashMessage(res.deleted, res.failed));
      queryClient.invalidateQueries({ queryKey: ['libraries'] });
    }, toastError);

  return (
    <div className="rounded-lg border border-line bg-zinc-900 [contain-intrinsic-size:auto_42px] [content-visibility:auto]">
      <div className="flex items-center gap-2.5 px-3 py-2 max-sm:flex-wrap">
        <button
          title={expanded ? 'Hide log' : 'Show log'}
          aria-expanded={expanded}
          onClick={() => setExpanded((v) => !v)}
          className="cursor-pointer text-zinc-500 hover:text-zinc-300">
          {expanded ? <ChevronDown size={14} /> : <ChevronRight size={14} />}
        </button>
        <div className="min-w-0 flex-1 max-sm:basis-[calc(100%-40px)]">
          <div className="truncate text-[12.5px] text-zinc-200" title={item.url}>
            {item.url}
          </div>
          {item.errorMessage && (
            <div className="text-[11px] text-red-500 [overflow-wrap:anywhere]">{item.errorMessage}</div>
          )}
        </div>
        <div className="shrink-0 max-sm:ml-6 text-[11.5px] text-zinc-500">
          {item.filesDownloaded} file{item.filesDownloaded === 1 ? '' : 's'}
        </div>
        <span
          className={`w-[62px] shrink-0 text-right text-[10.5px] font-bold uppercase tracking-[0.3px] ${STATUS_COLOR[item.status]}`}
        >
          {item.status}
        </span>
        <div className="flex shrink-0 items-center gap-1">
          {item.status === 'running' && (
            <IconButton title="Pause" onClick={() => api.pauseDownloadItem(item.id).catch(toastError)}>
              <Pause size={13} />
            </IconButton>
          )}
          {(item.status === 'paused' || item.status === 'error' || item.status === 'skipped') && (
            <IconButton title="Resume" onClick={() => api.resumeDownloadItem(item.id).catch(toastError)}>
              <Play size={13} />
            </IconButton>
          )}
          {(item.status === 'queued' || item.status === 'running') && (
            <IconButton title="Skip" onClick={() => api.skipDownloadItem(item.id).catch(toastError)}>
              <SkipForward size={13} />
            </IconButton>
          )}
          {item.status === 'done' && (
            <IconButton title="Redo download" onClick={() => api.redoDownloadItem(item.id).catch(toastError)}>
              <RotateCcw size={13} />
            </IconButton>
          )}
          <IconButton title="Remove" onClick={() => setRemoving(true)}>
            <Trash2 size={13} />
          </IconButton>
        </div>
      </div>
      {expanded && <ItemLog itemId={item.id} />}
      {removing && (
        <RemoveItemModal
          onKeep={() => remove(false)}
          onDelete={() => remove(true)}
          onCancel={() => setRemoving(false)}
        />
      )}
    </div>
  );
});

function ItemLog({ itemId }: { itemId: number }) {
  const liveLogs = useDownloadLogs()[itemId];
  const { data: historyLogs, error } = useQuery({
    queryKey: ['download-logs', itemId],
    queryFn: () => api.downloadItemLogs(itemId),
    staleTime: Infinity,
  });
  const merged = useMemo(() => {
    const map = new Map<number, string>();
    for (const l of historyLogs ?? []) map.set(l.id, l.line);
    for (const l of liveLogs ?? []) map.set(l.id, l.line);
    return [...map.entries()].sort((a, b) => a[0] - b[0]).map(([, line]) => line);
  }, [historyLogs, liveLogs]);

  return (
    <div className="max-h-[200px] overflow-y-auto border-t border-line bg-black/30 px-3 py-2 font-mono text-[11px] text-zinc-500">
      {merged.length === 0 ? (
        <div className="text-zinc-700">
          {error ? `The log could not be loaded: ${error.message}` : historyLogs ? 'No log output yet.' : 'Loading…'}
        </div>
      ) : (
        merged.map((line, i) => <div key={i}>{line}</div>)
      )}
    </div>
  );
}

function IconButton({ title, onClick, children }: { title: string; onClick: () => void; children: ReactNode }) {
  return (
    <button
      title={title}
      onClick={onClick}
      className="cursor-pointer rounded-md p-1.5 text-zinc-500 hover:bg-zinc-800 hover:text-zinc-200"
    >
      {children}
    </button>
  );
}

function RemoveItemModal({
  onKeep,
  onDelete,
  onCancel,
}: {
  onKeep: () => void;
  onDelete: () => void;
  onCancel: () => void;
}) {
  return (
    <Modal label="Remove download" onClose={onCancel} className="w-full max-w-[380px] rounded-xl border border-line bg-surface p-5">
      <div className="mb-2 text-[15px] font-bold">Remove download</div>
      <div className="mb-4 text-[12.5px] leading-relaxed text-zinc-400">
        Remove this item from the queue. The files already downloaded can stay, or go to the Trash.
      </div>
      <div className="flex flex-wrap justify-end gap-2">
        <button
          onClick={onCancel}
          className="cursor-pointer rounded-btn border border-line px-3.5 py-1.5 text-[12.5px] font-semibold text-zinc-300 hover:text-zinc-100"
        >
          Cancel
        </button>
        <button
          onClick={onKeep}
          className="cursor-pointer rounded-btn bg-accent px-3.5 py-1.5 text-[12.5px] font-semibold text-white hover:opacity-90"
        >
          Keep files
        </button>
        <button
          onClick={onDelete}
          className="cursor-pointer rounded-btn bg-rose-600 px-3.5 py-1.5 text-[12.5px] font-semibold text-white hover:bg-rose-500"
        >
          Move files to Trash
        </button>
      </div>
    </Modal>
  );
}
