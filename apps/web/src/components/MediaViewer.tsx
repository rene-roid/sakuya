import { useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState } from 'react';
import { useMutation, useQuery, useQueryClient } from '@tanstack/react-query';
import { Link, useLocation, useNavigate } from 'react-router-dom';
import {
  X,
  RotateCw,
  ChevronLeft,
  ChevronRight,
  ChevronDown,
  FolderOpen,
  Copy,
  Pencil,
  Trash2,
  Sparkles,
  ExternalLink,
  Merge,
  ArrowRight,
} from 'lucide-react';
import type { Board, Media, MediaTag, TagCategory } from '@sakuya/shared';
import { api, fileUrl, mediaThumbUrl } from '../lib/api';
import { CATEGORIES, categoryLabel, formatBytes, formatDuration, timeAgo } from '../lib/format';
import { mediaRemoved, patchCachedMedia, refetchMediaLists } from '../lib/mediaCache';
import { copyText } from '../lib/clipboard';
import { TRASH_DAYS } from '../lib/trash';
import { toast, toastError } from './Toast';
import { useDebounce } from '../hooks/useDebounce';
import { useSettings } from '../hooks/useSettings';
import { HeartButton } from './HeartButton';
import { ConfirmDialog } from './ConfirmDialog';
import { MenuItem, MenuLabel, MenuPanel } from './Menu';
import { useModalDialog } from './Modal';
import { TagName, TagRenameInput } from './TagName';
import { TagRelationDialog, type TagRelationKind } from './TagRelationDialog';
import { CharacterBoxes, CharacterBoxesButton, useCharacterBoxesToggle } from './characters/CharacterOverlay';

const MUTE_STORAGE_KEY = 'sakuya:videoMuted';
const VOLUME_STORAGE_KEY = 'sakuya:videoVolume';
/** Flipping past an image with the arrow keys isn't interest — anything shorter is discarded. */
const MIN_DWELL_SECONDS = 1;
/** Matches the server's MIN_VIEW_SECONDS. */
const VIEW_AFTER_SECONDS = 2;
/**
 * Watched seconds are batched to this many before a progress write. At 1s, playing a video sent
 * a PATCH (and a database write) every second for as long as it played.
 */
const WATCHED_FLUSH_SECONDS = 10;

interface MediaViewerProps {
  items: Media[];
  itemId: number;
  onItemChange: (id: number) => void;
  onClose: () => void;
  /** Asked for the next page while the open item is near the end of `items`. */
  onNearEnd?: () => void;
  /** There is a next page: the last item waits for it instead of going round to the first. */
  hasMore?: boolean;
}

// Actual .gif files can't be decoded by an HTML5 <video> element even when classified as a video
// (see the "Detect GIFs as videos" setting), so they render as an <img> and dwell like an image.
function isGifName(filename: string): boolean {
  return filename.toLowerCase().endsWith('.gif');
}

/**
 * Scale media to fit the viewer pane, upscaling small files instead of leaving them
 * stranded at native size in the middle of a large screen.
 *
 * The obvious `h-full w-full object-contain` doesn't work for <video>: the native control bar
 * spans the element box, not the letterboxed picture, so a portrait video in a wide pane gets a
 * control bar far wider than the video. Computing the fitted box here and applying it as an
 * explicit width/height keeps the element and the picture the same size.
 *
 * Returns null when the dimensions are unknown (e.g. rows whose ffprobe failed), letting the
 * caller fall back to the CSS max-* caps.
 */
function useFitSize(width: number | null, height: number | null) {
  const paneRef = useRef<HTMLDivElement>(null);
  const [size, setSize] = useState<{ width: number; height: number } | null>(null);

  useLayoutEffect(() => {
    const el = paneRef.current;
    if (!el || !width || !height) {
      setSize(null);
      return;
    }
    const measure = () => {
      const style = getComputedStyle(el);
      const padX = parseFloat(style.paddingLeft) + parseFloat(style.paddingRight);
      const padY = parseFloat(style.paddingTop) + parseFloat(style.paddingBottom);
      // Mirror the old Tailwind caps so the nav chevrons keep their gutter.
      const wide = window.matchMedia('(min-width: 640px)').matches;
      const availW = (el.clientWidth - padX) * (wide ? 0.92 : 0.98);
      const availH = (el.clientHeight - padY) * (wide ? 0.85 : 0.95);
      if (availW <= 0 || availH <= 0) return;
      const scale = Math.min(availW / width, availH / height); // may exceed 1 → upscales
      // Floor, not round: rounding up past the max-* caps would let CSS clamp the element and
      // reintroduce the letterboxing the explicit size exists to avoid.
      setSize({ width: Math.floor(width * scale), height: Math.floor(height * scale) });
    };
    measure();
    const observer = new ResizeObserver(measure);
    observer.observe(el);
    return () => observer.disconnect();
  }, [width, height]);

  return { paneRef, size };
}

/** How long an item stays open before its details are fetched. */
const SETTLE_MS = 150;

export function MediaViewer({ items, itemId, onItemChange, onClose, onNearEnd, hasMore }: MediaViewerProps) {
  const queryClient = useQueryClient();
  const navigate = useNavigate();
  const location = useLocation();
  const [tagInput, setTagInput] = useState('');
  const [addCategory, setAddCategory] = useState<TagCategory>('general');
  const [relation, setRelation] = useState<{ tag: MediaTag; kind: TagRelationKind } | null>(null);
  // Lets the viewer jump to a duplicate/similar item that isn't in the parent list.
  const [jumpItem, setJumpItem] = useState<Media | null>(null);
  // Tracks the item we jumped from via the similar/duplicates panel, so it can be
  // highlighted and pinned first in that panel for the newly viewed item.
  const [previousPanelId, setPreviousPanelId] = useState<number | null>(null);
  // Tracked by id: a refetch of the list (a tag removed here, a finished scan) shifts indexes.
  // If the open item drops out of the list, it stays on screen and stepping resumes from its slot.
  const index = items.findIndex((m) => m.id === itemId);
  const [lastListed, setLastListed] = useState({ item: items[index], index });
  if (index >= 0 && (items[index] !== lastListed.item || index !== lastListed.index)) {
    setLastListed({ item: items[index], index });
  }
  const item = jumpItem ?? (index >= 0 ? items[index] : lastListed.item);
  const [renaming, setRenaming] = useState(false);
  const [renameValue, setRenameValue] = useState('');
  const [showDeleteConfirm, setShowDeleteConfirm] = useState(false);
  const lastSavedProgress = useRef(0);
  // How far each video got in this viewer. The rows it was given may not be a cached list, and then
  // stepping back to one would resume from where it was before.
  const progressById = useRef(new Map<number, number>());
  const completedRef = useRef(false);
  const videoRef = useRef<HTMLVideoElement>(null);
  const imgRef = useRef<HTMLImageElement>(null);
  const [loadedId, setLoadedId] = useState<number | null>(null);
  const [showCharacters, toggleCharacters] = useCharacterBoxesToggle();
  // Watch-time tracking: accumulates real seconds played between flushes (see saveProgress).
  const lastPlayedTime = useRef(0);
  const pendingWatchedSeconds = useRef(0);

  // Holding an arrow key passes dozens of items; only the one it stops on loads its details.
  const settled = useDebounce(item?.id, SETTLE_MS) === item?.id && !!item;

  const { data: detail } = useQuery({
    queryKey: ['media-detail', item?.id],
    queryFn: () => api.mediaDetail(item.id),
    enabled: settled,
  });

  const nextImageId = items[index + 1]?.type === 'image' ? items[index + 1].id : undefined;
  useEffect(() => {
    if (!settled || !nextImageId) return;
    const next = new Image();
    next.fetchPriority = 'low';
    next.src = fileUrl(nextImageId);
    return () => next.removeAttribute('src');
  }, [settled, nextImageId]);

  // A removed <img> keeps downloading. Clearing its src is what stops a skipped original.
  useEffect(() => {
    const img = imgRef.current;
    if (!img) return;
    // StrictMode runs the cleanup once on an image that stays.
    if (!img.hasAttribute('src')) img.src = fileUrl(item.id);
    return () => img.removeAttribute('src');
    // eslint-disable-next-line react-hooks/exhaustive-deps -- the element changes with the id alone
  }, [item?.id]);

  const settings = useSettings();
  const rememberMute = settings?.remember_mute_state === '1';
  const rememberVolume = settings?.remember_volume_level !== '0';
  const resumeEnabled = settings?.continue_where_left !== '0';

  const { data: similar } = useQuery({
    queryKey: ['similar', item?.id],
    queryFn: () => api.similar(item.id),
    enabled: settled,
    staleTime: 30_000,
  });

  const initialMuted = useMemo(() => {
    if (!rememberMute) return true;
    return localStorage.getItem(MUTE_STORAGE_KEY) !== '0';
  }, [rememberMute, item?.id]);

  const handleVolumeChange = useCallback(
    (e: React.SyntheticEvent<HTMLVideoElement>) => {
      if (rememberMute) localStorage.setItem(MUTE_STORAGE_KEY, e.currentTarget.muted ? '1' : '0');
      if (rememberVolume) localStorage.setItem(VOLUME_STORAGE_KEY, String(e.currentTarget.volume));
    },
    [rememberMute, rememberVolume],
  );

  const saveProgress = useCallback(
    (force = false) => {
      const video = videoRef.current;
      if (!video || !video.duration || !item) return;
      // Only count forward playback as watched; seeks/loops reset the clock instead of adding a jump.
      const delta = video.currentTime - lastPlayedTime.current;
      lastPlayedTime.current = video.currentTime;
      if (delta > 0 && delta < 2) pendingWatchedSeconds.current += delta;
      // Once the video has been watched to the end, stop tracking for this mount so that
      // the autoloop restarting at 0 doesn't re-add it to Continue Watching.
      if (completedRef.current) return;
      const progress = Math.min(video.currentTime / video.duration, 1);
      const shouldSend =
        force ||
        progress >= 0.98 ||
        Math.abs(progress - lastSavedProgress.current) >= 0.03 ||
        pendingWatchedSeconds.current >= WATCHED_FLUSH_SECONDS;
      if (!shouldSend) return;
      if (progress >= 0.98) completedRef.current = true;
      lastSavedProgress.current = progress;
      const watchedDelta = pendingWatchedSeconds.current;
      pendingWatchedSeconds.current = 0;
      api.saveProgress(item.id, { progress, watchedDelta }).catch(() => {});
    },
    [item],
  );

  // Mark viewed (updates lastViewedAt + viewCount for both images and videos) once an item has
  // stayed open VIEW_AFTER_SECONDS; stepping past it sooner is a skip and records nothing.
  useEffect(() => {
    if (!item) return;
    completedRef.current = false;
    lastSavedProgress.current = progressById.current.get(item.id) ?? item.viewProgress ?? 0;
    lastPlayedTime.current = 0;
    pendingWatchedSeconds.current = 0;
    const mediaId = item.id;
    const timer = setTimeout(() => {
      api.saveProgress(mediaId, { view: true, openSeconds: VIEW_AFTER_SECONDS }).catch(() => {});
    }, VIEW_AFTER_SECONDS * 1000);
    return () => clearTimeout(timer);
  }, [item?.id]);

  // Dwell time: the still-image counterpart to a video's watched seconds. Counts only while the
  // tab is actually in the foreground, and flushes on hide so closing the tab doesn't lose it.
  useEffect(() => {
    if (!item || (item.type === 'video' && !isGifName(item.filename))) return;
    const mediaId = item.id;
    let startedAt = document.visibilityState === 'visible' ? Date.now() : 0;
    let pending = 0;

    const flush = () => {
      if (startedAt) pending += Date.now() - startedAt;
      startedAt = document.visibilityState === 'visible' ? Date.now() : 0;
      const seconds = pending / 1000;
      if (seconds < MIN_DWELL_SECONDS) return;
      pending = 0;
      api.saveProgress(mediaId, { dwellDelta: Math.min(seconds, 3600) }).catch(() => {});
    };

    const onVisibility = () => {
      if (document.visibilityState === 'visible') startedAt = Date.now();
      else flush();
    };
    document.addEventListener('visibilitychange', onVisibility);
    return () => {
      document.removeEventListener('visibilitychange', onVisibility);
      flush();
    };
  }, [item?.id, item?.type, item?.filename]);

  // Tear the player down by hand when the item changes or the viewer closes. The <video> is keyed
  // by id, so React just drops the old element — but a detached media element that was never
  // paused stays "potentially playing", which keeps its decoder, its buffered media and its
  // request for /file alive and uncollectable. With `loop` it never even reaches an end event to
  // settle on its own, so stepping through a folder of large videos strands one downloading
  // player per item and the tab grows by the bitrate of everything ever opened.
  // removeAttribute + load() is what actually aborts the fetch and frees the buffer; pause alone
  // leaves the download running.
  useEffect(() => {
    const video = videoRef.current;
    if (!video || !item) return;
    // StrictMode runs setup → cleanup → setup in dev, which would leave a player the teardown
    // below just emptied. Re-assert the src instead of trusting the JSX attribute: the prop
    // hasn't changed from React's side, so it won't rewrite it for us.
    const src = fileUrl(item.id);
    if (video.getAttribute('src') !== src) {
      video.setAttribute('src', src);
      video.load();
    }
    const mediaId = item.id;
    return () => {
      // Send watch time the batching in saveProgress hasn't flushed yet; stepping to the next item
      // would otherwise drop up to WATCHED_FLUSH_SECONDS of it. This can't go through
      // saveProgress: by cleanup time videoRef already points at the next item's element.
      // Gated on pending seconds so StrictMode's mount-time cleanup (nothing played) can't write
      // progress 0 over the resume point.
      const delta = video.currentTime - lastPlayedTime.current;
      if (delta > 0 && delta < 2) pendingWatchedSeconds.current += delta;
      if (!completedRef.current && pendingWatchedSeconds.current > 0 && video.duration) {
        lastSavedProgress.current = Math.min(video.currentTime / video.duration, 1);
        api
          .saveProgress(mediaId, { progress: lastSavedProgress.current, watchedDelta: pendingWatchedSeconds.current })
          .catch(() => {});
        pendingWatchedSeconds.current = 0;
      }
      progressById.current.set(mediaId, lastSavedProgress.current);
      // Reopening resumes from the cached list row, which still holds the progress it was fetched with.
      patchCachedMedia(queryClient, mediaId, { viewProgress: lastSavedProgress.current });
      video.pause();
      video.removeAttribute('src');
      video.load();
    };
  }, [item?.id, queryClient]);

  useEffect(() => {
    setRenaming(false);
    setShowDeleteConfirm(false);
  }, [item?.id]);

  const handleClose = useCallback(() => {
    saveProgress(true);
    queryClient.invalidateQueries({ queryKey: ['dashboard'] });
    onClose();
  }, [saveProgress, queryClient, onClose]);

  const dialogRef = useModalDialog(handleClose);
  // Opening a dialog focuses its first button, here the heart, and then Space would like the item.
  useLayoutEffect(() => dialogRef.current?.focus(), [dialogRef]);

  // A link in here, or going back, can lead to the same page with other contents behind the viewer.
  const openedAt = useRef(location.key);
  useEffect(() => {
    if (location.key !== openedAt.current) handleClose();
  }, [location.key, handleClose]);

  const step = useCallback(
    (dir: number) => {
      if (!items.length) return;
      // Once the open item has left the list, its successor has slid into its old slot.
      let next = index >= 0 ? index + dir : dir > 0 ? lastListed.index : lastListed.index - 1;
      if (next >= items.length && hasMore) return;
      setJumpItem(null);
      setPreviousPanelId(null);
      if (next < 0) next = items.length - 1;
      if (next >= items.length) next = 0;
      onItemChange(items[next].id);
    },
    [index, lastListed.index, items, onItemChange, hasMore],
  );

  // Not only on a step: the last item can be the one opened, or a held arrow key can outrun the reply.
  const nearEnd = items.length - (index >= 0 ? index : lastListed.index) <= 10;
  useEffect(() => {
    if (nearEnd) onNearEnd?.();
  }, [nearEnd, onNearEnd]);

  useEffect(() => {
    // A dialog opened from the viewer handles its own keys.
    const covered = () => !!dialogRef.current?.querySelector('dialog[open]');
    // The browser closes the dialog on Escape by itself, also when it was meant for a field in it.
    const keepOpen = (e: KeyboardEvent) => {
      if (e.key === 'Escape' && !covered()) e.preventDefault();
    };
    const onKey = (e: KeyboardEvent) => {
      if (covered()) return;
      const target = e.target as HTMLElement | null;
      // Alt+Arrow is browser history; keys typed into a field (Escape included) are the field's.
      if (e.altKey || e.metaKey || e.ctrlKey || target?.closest('input, textarea, [contenteditable]')) return;
      // On the board picker the arrows choose a board, and the step would leave it pointed at the next item.
      const inSelect = target?.tagName === 'SELECT';
      if (e.key === 'Escape') handleClose();
      else if (!inSelect && e.key === 'ArrowRight') step(1);
      else if (!inSelect && e.key === 'ArrowLeft') step(-1);
    };
    window.addEventListener('keydown', keepOpen, true);
    window.addEventListener('keydown', onKey);
    return () => {
      window.removeEventListener('keydown', keepOpen, true);
      window.removeEventListener('keydown', onKey);
    };
  }, [handleClose, step, dialogRef]);

  const onLoadedMetadata = useCallback(
    (e: React.SyntheticEvent<HTMLVideoElement>) => {
      const video = e.currentTarget;
      if (rememberVolume) {
        const saved = localStorage.getItem(VOLUME_STORAGE_KEY);
        if (saved !== null) {
          const vol = Number(saved);
          if (Number.isFinite(vol)) video.volume = Math.min(Math.max(vol, 0), 1);
        }
      }
      if (!resumeEnabled || !item) return;
      const p = progressById.current.get(item.id) ?? item.viewProgress;
      if (p > 0.01 && p < 0.98 && video.duration) {
        video.currentTime = p * video.duration;
        lastPlayedTime.current = video.currentTime;
      }
    },
    [resumeEnabled, rememberVolume, item],
  );

  const tagMutation = useMutation({
    mutationFn: (body: {
      add?: string[];
      remove?: string[];
      category?: TagCategory;
      setCategory?: Record<string, TagCategory>;
    }) => api.patchTags(item.id, body),
    onSuccess: (updated) => {
      queryClient.setQueryData(['media-detail', updated.id], updated);
      patchCachedMedia(queryClient, updated.id, { tagCount: updated.tagCount, taggedAt: updated.taggedAt });
      queryClient.invalidateQueries({ queryKey: ['tags'] });
      // Text search covers tags too.
      refetchMediaLists(queryClient, (filters) => filters.tags.length > 0 || filters.q.length > 0);
      toast('Tags saved');
    },
  });

  const renameMutation = useMutation({
    mutationFn: (filename: string) => api.renameMedia(item.id, filename),
    onSuccess: (updated) => {
      queryClient.setQueryData(['media-detail', updated.id], updated);
      patchCachedMedia(queryClient, updated.id, { filename: updated.filename, path: updated.path });
      refetchMediaLists(queryClient, (filters) => filters.sort === 'name' || filters.q.length > 0);
      setRenaming(false);
      toast('Renamed');
    },
  });

  const deleteMutation = useMutation({
    // The id is passed in: an arrow key can move on to the next item before the reply.
    mutationFn: (id: number) => api.deleteMedia(id),
    onSuccess: (_reply, id) => {
      mediaRemoved(queryClient, id);
      toast('Moved to Trash');
      if (id === item.id) onClose();
    },
    onError: (err: Error) => {
      setShowDeleteConfirm(false);
      toastError(err);
    },
  });

  const openTag = useCallback(
    (tag: string) => {
      handleClose();
      navigate(`/explore?tags=${encodeURIComponent(tag)}`);
    },
    [handleClose, navigate],
  );

  const { paneRef, size } = useFitSize(item?.width ?? null, item?.height ?? null);

  if (!item) return null;

  const hasSimilar = (similar?.duplicates.length ?? 0) > 0 || (similar?.similar.length ?? 0) > 0;
  // The parent's list can be older than the details: a rename, a view or a like it hasn't heard of.
  const shown = detail?.id === item.id ? detail : item;
  const isGif = isGifName(item.filename);

  return (
    <dialog
      ref={dialogRef}
      tabIndex={-1}
      aria-label={shown.filename}
      // Escape is handled above; what is left is Android's back gesture.
      onCancel={(e) => {
        if (e.target !== e.currentTarget) return;
        e.preventDefault();
        handleClose();
      }}
      className="fade-in m-0 h-full max-h-none w-full max-w-none flex-col overflow-y-auto bg-zinc-950/92 text-inherit outline-none backdrop-blur backdrop:bg-transparent open:flex max-sm:pt-(--frame-h) sm:flex-row sm:overflow-hidden"
    >
      <div
        ref={paneRef}
        data-window-drag
        className="relative flex min-h-[65vh] min-w-0 flex-1 items-center justify-center p-2 sm:min-h-0 sm:p-10"
      >
        <div className="absolute right-4 top-4 z-10 flex items-center gap-2">
          {item.type === 'image' && (
            <CharacterBoxesButton mediaId={item.id} on={showCharacters} onToggle={toggleCharacters} />
          )}
          <HeartButton mediaId={item.id} liked={shown.liked} size="lg" />
          <button
            className="flex h-9 w-9 cursor-pointer items-center justify-center rounded-lg bg-white/5 text-zinc-100 hover:bg-white/10"
            title="Close (Esc)"
            aria-label="Close"
            onClick={handleClose}
          >
            <X size={20} />
          </button>
        </div>
        <button
          className="absolute left-4 top-1/2 z-10 flex h-11 w-11 -translate-y-1/2 cursor-pointer items-center justify-center rounded-full bg-white/5 text-zinc-100 hover:bg-white/10"
          title="Previous (←)"
          aria-label="Previous"
          onClick={() => step(-1)}
        >
          <ChevronLeft size={24} />
        </button>
        <button
          className="absolute right-4 top-1/2 z-10 flex h-11 w-11 -translate-y-1/2 cursor-pointer items-center justify-center rounded-full bg-white/5 text-zinc-100 hover:bg-white/10"
          title="Next (→)"
          aria-label="Next"
          onClick={() => step(1)}
        >
          <ChevronRight size={24} />
        </button>
        {item.type === 'video' && !isGif ? (
          <video
            key={item.id}
            ref={videoRef}
            src={fileUrl(item.id)}
            autoPlay
            muted={initialMuted}
            loop
            controls
            onLoadedMetadata={onLoadedMetadata}
            onTimeUpdate={() => saveProgress()}
            onVolumeChange={handleVolumeChange}
            // The max-* caps stay as the fallback for rows with no stored dimensions.
            style={size ? { width: size.width, height: size.height } : undefined}
            className="max-h-[95%] max-w-[98%] rounded-xl object-contain shadow-[0_20px_60px_rgba(0,0,0,0.6)] sm:max-h-[85%] sm:max-w-[92%]"
          />
        ) : (
          <img
            key={item.id}
            ref={imgRef}
            src={fileUrl(item.id)}
            alt={shown.filename}
            // The thumbnail, already loaded by the grid, stands in until the original is there. With the
            // thumbnail cache off it is the original again, so there is nothing to gain.
            style={
              size
                ? {
                    width: size.width,
                    height: size.height,
                    background:
                      settings?.thumbnail_cache_enabled !== '0' && loadedId !== item.id
                        ? `url(${mediaThumbUrl(item)}) center / 100% 100% no-repeat`
                        : undefined,
                  }
                : undefined
            }
            onLoad={() => setLoadedId(item.id)}
            className="max-h-[95%] max-w-[98%] rounded-xl object-contain shadow-[0_20px_60px_rgba(0,0,0,0.6)] sm:max-h-[85%] sm:max-w-[92%]"
          />
        )}
        {showCharacters && item.type === 'image' && <CharacterBoxes mediaId={item.id} imgRef={imgRef} />}

        {hasSimilar && (
          <SimilarPanel
            duplicates={similar?.duplicates ?? []}
            similar={similar?.similar ?? []}
            previousId={previousPanelId}
            onPick={(m) => {
              setPreviousPanelId(item.id);
              setJumpItem(m);
            }}
          />
        )}
      </div>
      <div
        data-window-drag
        className="w-full flex-none overflow-y-auto border-t border-line bg-surface p-[18px] sm:w-[340px] sm:border-l sm:border-t-0 sm:p-[22px] sm:pt-[max(22px,var(--frame-h))]"
      >
        <div className="mb-0.5 flex items-center gap-1.5 [@media(hover:none)]:-mr-2">
          {renaming ? (
            <input
              autoFocus
              value={renameValue}
              aria-label="File name"
              disabled={renameMutation.isPending}
              onChange={(e) => setRenameValue(e.target.value)}
              onKeyDown={(e) => {
                if (e.key === 'Enter' && renameValue.trim()) renameMutation.mutate(renameValue.trim());
                else if (e.key === 'Escape') setRenaming(false);
              }}
              onBlur={() => setRenaming(false)}
              className="min-w-0 flex-1 rounded-md border border-line-strong bg-zinc-900 px-1.5 py-0.5 text-base font-bold text-zinc-100 outline-none focus:border-accent"
            />
          ) : (
            <span className="min-w-0 flex-1 truncate break-all text-base font-bold" title={shown.filename}>
              {shown.filename}
            </span>
          )}
          <button
            className="flex h-[18px] w-[18px] flex-none cursor-pointer items-center justify-center rounded text-zinc-500 [@media(hover:none)]:h-8 [@media(hover:none)]:w-8 hover:bg-white/10 hover:text-zinc-200"
            onClick={() => {
              setRenameValue(shown.filename);
              setRenaming(true);
            }}
            title="Rename file"
          >
            <Pencil size={12} />
          </button>
          <button
            className="flex h-[18px] w-[18px] flex-none cursor-pointer items-center justify-center rounded text-zinc-500 [@media(hover:none)]:h-8 [@media(hover:none)]:w-8 hover:bg-rose-500/20 hover:text-rose-400"
            onClick={() => setShowDeleteConfirm(true)}
            title="Move to Trash"
          >
            <Trash2 size={12} />
          </button>
        </div>
        <div className="mb-[18px] text-xs text-zinc-500">{item.libraryName}</div>
        <div className="mb-[22px] flex flex-col gap-[9px]">
          <div className="flex items-center justify-between gap-3 text-[12.5px]">
            <span className="flex-none text-zinc-500">Path</span>
            <span className="flex min-w-0 items-center gap-1.5 [@media(hover:none)]:-my-1.5 [@media(hover:none)]:-mr-2">
              <span className="truncate text-right font-mono text-[11.5px] text-zinc-300" title={shown.path}>
                {shown.path}
              </span>
              <button
                className="flex h-[18px] w-[18px] flex-none cursor-pointer items-center justify-center rounded text-zinc-500 [@media(hover:none)]:h-8 [@media(hover:none)]:w-8 hover:bg-white/10 hover:text-zinc-200"
                onClick={() => copyText(shown.path).then(() => toast('Path copied'), toastError)}
                title="Copy path"
              >
                <Copy size={13} />
              </button>
              <button
                className="flex h-[18px] w-[18px] flex-none cursor-pointer items-center justify-center rounded text-zinc-500 [@media(hover:none)]:h-8 [@media(hover:none)]:w-8 hover:bg-white/10 hover:text-zinc-200"
                onClick={() => api.revealMedia(item.id).catch(toastError)}
                title="Show in file explorer"
              >
                <FolderOpen size={13} />
              </button>
            </span>
          </div>
          {detail?.id === item.id && detail.sourceUrl && <SourceRow url={detail.sourceUrl} />}
          <MetaRow label="Size" value={formatBytes(shown.sizeBytes)} />
          <MetaRow label="Dimensions" value={shown.width && shown.height ? `${shown.width}×${shown.height}` : '—'} />
          <MetaRow
            label="Type"
            value={item.type === 'video' ? `Video · ${formatDuration(item.durationSeconds) ?? ''}` : 'Image'}
          />
          <MetaRow label="Added" value={timeAgo(item.createdAt)} />
          <MetaRow label="Views" value={`${shown.viewCount} · last ${timeAgo(shown.lastViewedAt)}`} />
          {item.type === 'video' && shown.watchedSeconds > 0 && (
            <MetaRow label="Watched" value={formatDuration(shown.watchedSeconds) ?? '—'} />
          )}
        </div>
        <div className="mb-2 flex items-center gap-3">
          <div className="mr-auto text-xs font-bold tracking-[0.4px] text-zinc-500">TAGS</div>
          <button
            className="flex items-center gap-1 cursor-pointer text-[11.5px] font-semibold [@media(hover:none)]:-my-2 [@media(hover:none)]:py-2 text-zinc-400 hover:text-zinc-100"
            title="Items that look like this one or share its tags"
            onClick={() => {
              handleClose();
              navigate(`/discover?like=${item.id}`);
            }}
          >
            <Sparkles size={13} />
            More like this
          </button>
          <button
            className="flex items-center gap-1 cursor-pointer text-[11.5px] font-semibold [@media(hover:none)]:-my-2 [@media(hover:none)]:py-2 text-accent hover:opacity-80"
            onClick={() => api.retag(item.id).then(() => toast('Re-tagging with AI…'), toastError)}
          >
            <RotateCw size={13} />
            AI re-tag
          </button>
        </div>
        {TAG_GROUPS.map((group) => {
          const tags = (detail?.tags ?? []).filter((t) => group.categories.includes(t.category));
          if (!tags.length) return null;
          const pills = tags.map((tag) => (
            <TagPill
              key={tag.name}
              tag={tag}
              onOpen={() => openTag(tag.name)}
              onRemove={() => tagMutation.mutate({ remove: [tag.name] })}
              onSetCategory={(category) => tagMutation.mutate({ setCategory: { [tag.name]: category } })}
              onRelation={(kind) => setRelation({ tag, kind })}
            />
          ));
          return group.title ? (
            <div key={group.title} className="mb-2 flex items-start gap-2">
              <div className="w-[46px] flex-none pt-[5px] text-[10.5px] font-bold tracking-[0.4px] text-zinc-500">
                {group.title}
              </div>
              <div className="flex min-w-0 flex-1 flex-wrap gap-1.5">{pills}</div>
            </div>
          ) : (
            <div key="rest" className="mb-3 flex flex-wrap gap-1.5">
              {pills}
            </div>
          );
        })}
        {detail && detail.tags.length === 0 && <div className="mb-3 text-[11.5px] text-zinc-600">No tags yet</div>}
        <div className="mb-1.5 flex flex-wrap gap-1">
          {CATEGORIES.map((c) => (
            <button
              type="button"
              key={c}
              aria-pressed={addCategory === c}
              onClick={() => setAddCategory(c)}
              className={`cursor-pointer rounded-md px-2 py-1 text-[11px] font-semibold capitalize ${
                addCategory === c ? 'bg-accent text-white' : 'bg-zinc-800 text-zinc-400 hover:text-zinc-200'
              }`}
            >
              {categoryLabel(c)}
            </button>
          ))}
        </div>
        <input
          value={tagInput}
          onChange={(e) => setTagInput(e.target.value)}
          onKeyDown={(e) => {
            if (e.key === 'Enter' && tagInput.trim()) {
              tagMutation.mutate({ add: [tagInput.trim()], category: addCategory });
              setTagInput('');
            }
          }}
          placeholder={`Add ${categoryLabel(addCategory)} tag, press Enter…`}
          className="w-full rounded-lg border border-line bg-zinc-900 px-2.5 py-2 text-[12.5px] text-zinc-100 outline-none placeholder:text-zinc-500 focus:border-line-hover"
        />
        <BoardsSection mediaId={item.id} boards={detail?.id === item.id ? detail.boards : []} />
      </div>
      {relation && <TagRelationDialog tag={relation.tag} kind={relation.kind} onClose={() => setRelation(null)} />}
      {showDeleteConfirm && (
        <ConfirmDialog
          title="Move this file to Trash?"
          danger
          confirmLabel="Move to Trash"
          body={`"${shown.filename}" moves to the Trash with its tags, like and boards. You can restore it from Settings › Storage for ${TRASH_DAYS} days.`}
          onCancel={() => setShowDeleteConfirm(false)}
          onConfirm={() => deleteMutation.mutate(item.id)}
        />
      )}
    </dialog>
  );
}

/** Board membership for the open item: current boards as removable pills, plus an add picker. */
function BoardsSection({ mediaId, boards }: { mediaId: number; boards: Board[] }) {
  const queryClient = useQueryClient();
  const [creating, setCreating] = useState(false);
  const [newName, setNewName] = useState('');
  const { data: allBoards } = useQuery({ queryKey: ['boards'], queryFn: api.boards });

  const invalidate = () => {
    queryClient.invalidateQueries({ queryKey: ['media-detail', mediaId] });
    queryClient.invalidateQueries({ queryKey: ['boards'] });
    // Board views are media lists filtered by boardId, so they need to re-fetch too.
    refetchMediaLists(queryClient, (filters) => filters.boardId !== undefined);
  };

  const addMutation = useMutation({
    mutationFn: (boardId: number) => api.addToBoard(boardId, [mediaId]),
    onSuccess: (board) => {
      invalidate();
      toast(`Added to ${board.name}`);
    },
  });

  const removeMutation = useMutation({
    mutationFn: (boardId: number) => api.removeFromBoard(boardId, mediaId),
    onSuccess: invalidate,
  });

  const createMutation = useMutation({
    mutationFn: (name: string) => api.createBoard(name),
    onSuccess: (board) => {
      setNewName('');
      setCreating(false);
      addMutation.mutate(board.id);
    },
  });

  const memberIds = new Set(boards.map((b) => b.id));
  const addable = (allBoards ?? []).filter((b) => !memberIds.has(b.id));

  return (
    <div className="mt-[22px]">
      <div className="mb-2 text-xs font-bold tracking-[0.4px] text-zinc-500">BOARDS</div>
      <div className="mb-2 flex flex-wrap gap-1.5">
        {boards.map((board) => (
          <div
            key={board.id}
            className="flex items-center gap-[5px] rounded-full bg-zinc-800 py-1 pl-2.5 pr-[5px] text-xs text-zinc-200 [@media(hover:none)]:py-0.5 [@media(hover:none)]:pr-1"
          >
            <Link to={`/boards/${board.id}`} className="cursor-pointer hover:underline">
              {board.name}
            </Link>
            <button
              title="Remove from board"
              className="flex h-[15px] w-[15px] cursor-pointer items-center justify-center rounded-full bg-white/10 [@media(hover:none)]:h-6 [@media(hover:none)]:w-6 hover:bg-white/20"
              onClick={() => removeMutation.mutate(board.id)}
            >
              <X size={11} />
            </button>
          </div>
        ))}
        {boards.length === 0 && <div className="text-[11.5px] text-zinc-600">Not on any board</div>}
      </div>
      {creating ? (
        <input
          autoFocus
          value={newName}
          onChange={(e) => setNewName(e.target.value)}
          onKeyDown={(e) => {
            if (e.key === 'Enter' && newName.trim()) createMutation.mutate(newName.trim());
            else if (e.key === 'Escape') setCreating(false);
          }}
          onBlur={() => setCreating(false)}
          placeholder="New board name, press Enter…"
          className="w-full rounded-lg border border-line bg-zinc-900 px-2.5 py-2 text-[12.5px] text-zinc-100 outline-none placeholder:text-zinc-500 focus:border-line-hover"
        />
      ) : (
        <select
          value=""
          onChange={(e) => {
            if (e.target.value === 'new') setCreating(true);
            else if (e.target.value) addMutation.mutate(Number(e.target.value));
          }}
          className="w-full cursor-pointer rounded-lg border border-line bg-zinc-900 px-2.5 py-2 text-[12.5px] text-zinc-100 outline-none focus:border-line-hover"
        >
          <option value="">Add to board…</option>
          {addable.map((board) => (
            <option key={board.id} value={board.id}>
              {board.name}
            </option>
          ))}
          <option value="new">+ New board…</option>
        </select>
      )}
    </div>
  );
}

/** Artist and series get a labelled row each, first, the way a booru post lists them. */
const TAG_GROUPS: { title: string | null; categories: TagCategory[] }[] = [
  { title: 'ARTIST', categories: ['artist'] },
  { title: 'SERIES', categories: ['copyright'] },
  { title: null, categories: ['rating', 'character', 'general', 'user'] },
];

function categoryClasses(category: TagCategory): string {
  return category === 'rating'
    ? 'bg-accent/20 text-violet-300'
    : category === 'character'
      ? 'bg-emerald-500/15 text-emerald-300'
      : category === 'artist'
        ? 'bg-amber-500/15 text-amber-300'
        : category === 'copyright'
          ? 'bg-sky-500/15 text-sky-300'
          : 'bg-zinc-800 text-zinc-200';
}

function SourceRow({ url }: { url: string }) {
  let host = '';
  try {
    host = new URL(url).host.replace(/^www\./, '');
  } catch {}
  return (
    <div className="flex justify-between gap-3 text-[12.5px]">
      <span className="flex-none text-zinc-500">Source</span>
      <a
        href={url}
        target="_blank"
        rel="noopener noreferrer"
        title={url}
        className="flex min-w-0 items-center gap-1.5 font-semibold text-accent hover:opacity-80"
      >
        <span className="truncate">
          View source{host && <span className="font-normal text-zinc-500"> · {host}</span>}
        </span>
        <ExternalLink size={12} className="flex-none" />
      </a>
    </div>
  );
}

const TAG_MENU_WIDTH = 190;

function TagPill({
  tag,
  onOpen,
  onRemove,
  onSetCategory,
  onRelation,
}: {
  tag: MediaTag;
  onOpen: () => void;
  onRemove: () => void;
  onSetCategory: (category: TagCategory) => void;
  onRelation: (kind: TagRelationKind) => void;
}) {
  const [menu, setMenu] = useState<'left' | 'right' | null>(null);
  const [renaming, setRenaming] = useState(false);
  const fromMenu = (run: () => void) => () => {
    setMenu(null);
    run();
  };
  if (renaming) {
    return (
      <div className={`flex items-center rounded-full text-xs ${categoryClasses(tag.category)}`}>
        <TagRenameInput
          tag={tag}
          onDone={() => setRenaming(false)}
          className="h-6 w-[150px] rounded-full px-2.5 py-0"
        />
      </div>
    );
  }
  return (
    <div
      title={`${tag.name} · ${tag.confidence != null ? `${tag.source} ${(tag.confidence * 100).toFixed(0)}%` : tag.source}`}
      className={`relative flex min-w-0 max-w-full items-center gap-[5px] rounded-full py-1 pl-2.5 pr-[5px] text-xs [@media(hover:none)]:py-0.5 [@media(hover:none)]:pr-1 ${categoryClasses(tag.category)} ${
        // Added by an implication, so it goes away with the tag that implies it.
        tag.source === 'implied' ? 'outline-1 -outline-offset-1 outline-dashed outline-white/30' : ''
      }`}
    >
      <button type="button" className="flex min-w-0 cursor-pointer hover:underline" onClick={onOpen}>
        <TagName tag={tag} />
      </button>
      <button
        className="flex h-[15px] w-[15px] flex-none cursor-pointer items-center justify-center rounded-full bg-white/10 [@media(hover:none)]:h-6 [@media(hover:none)]:w-6 hover:bg-white/20"
        onClick={(e) => {
          // Grows towards the side of the panel that has room for it.
          const pill = e.currentTarget.parentElement!;
          const right = pill.getBoundingClientRect().right - pill.parentElement!.getBoundingClientRect().left;
          setMenu(menu ? null : right > TAG_MENU_WIDTH ? 'right' : 'left');
        }}
        aria-expanded={!!menu}
        aria-label={`Options for ${tag.name}`}
        title="Rename, merge or change category"
      >
        <ChevronDown size={11} />
      </button>
      <button
        className="flex h-[15px] w-[15px] flex-none cursor-pointer items-center justify-center rounded-full bg-white/10 [@media(hover:none)]:h-6 [@media(hover:none)]:w-6 hover:bg-white/20"
        onClick={onRemove}
        aria-label={`Remove ${tag.name}`}
        title="Remove tag"
      >
        <X size={11} />
      </button>
      {menu && (
        <MenuPanel align={menu} width={TAG_MENU_WIDTH} onClose={() => setMenu(null)}>
          <MenuItem icon={<Pencil size={13} />} label="Rename…" onClick={fromMenu(() => setRenaming(true))} />
          <MenuItem icon={<Merge size={13} />} label="Merge into…" onClick={fromMenu(() => onRelation('merge'))} />
          <MenuItem icon={<ArrowRight size={13} />} label="Implies…" onClick={fromMenu(() => onRelation('imply'))} />
          <MenuLabel>Category</MenuLabel>
          {CATEGORIES.map((c) => (
            <MenuItem
              key={c}
              label={<span className="capitalize">{categoryLabel(c)}</span>}
              active={tag.category === c}
              onClick={fromMenu(() => onSetCategory(c))}
            />
          ))}
        </MenuPanel>
      )}
    </div>
  );
}

function SimilarPanel({
  duplicates,
  similar,
  previousId,
  onPick,
}: {
  duplicates: Media[];
  similar: Media[];
  previousId: number | null;
  onPick: (m: Media) => void;
}) {
  return (
    <details className="group absolute bottom-4 left-4 z-10 w-[240px] rounded-xl border border-line bg-zinc-950/85 backdrop-blur">
      <summary className="flex w-full cursor-pointer list-none items-center justify-between px-3 py-2 group-open:mb-2 group-open:py-3 [&::-webkit-details-marker]:hidden">
        <span className="text-[11px] font-bold tracking-[0.4px] text-zinc-400">SIMILAR & DUPLICATES</span>
        <ChevronRight size={16} className="text-zinc-500 transition-transform group-open:rotate-90" />
      </summary>
      <div className="flex flex-col gap-2 px-3 pb-3">
        {duplicates.length > 0 && (
          <Section
            title={`Duplicates (${duplicates.length})`}
            items={duplicates}
            previousId={previousId}
            onPick={onPick}
          />
        )}
        {similar.length > 0 && (
          <Section title={`Similar (${similar.length})`} items={similar} previousId={previousId} onPick={onPick} />
        )}
      </div>
    </details>
  );
}

function Section({
  title,
  items,
  previousId,
  onPick,
}: {
  title: string;
  items: Media[];
  previousId: number | null;
  onPick: (m: Media) => void;
}) {
  const ordered = previousId
    ? [...items].sort((a, b) => (a.id === previousId ? -1 : b.id === previousId ? 1 : 0))
    : items;
  return (
    <div>
      <div className="mb-1 text-[10.5px] font-semibold text-zinc-500">{title}</div>
      <div className="flex gap-1.5 overflow-x-auto pb-1">
        {ordered.map((m) => (
          <button
            type="button"
            key={m.id}
            title={m.filename}
            onClick={() => onPick(m)}
            className={`h-12 w-12 flex-none cursor-pointer overflow-hidden rounded-md border hover:border-accent ${
              m.id === previousId ? 'border-2 border-accent' : 'border border-line'
            }`}
          >
            <img src={mediaThumbUrl(m)} alt={m.filename} className="h-full w-full object-cover" />
          </button>
        ))}
      </div>
    </div>
  );
}

function MetaRow({ label, value }: { label: string; value: string }) {
  return (
    <div className="flex justify-between gap-3 text-[12.5px]">
      <span className="flex-none text-zinc-500">{label}</span>
      <span className="truncate text-right text-zinc-300" title={value}>
        {value}
      </span>
    </div>
  );
}
