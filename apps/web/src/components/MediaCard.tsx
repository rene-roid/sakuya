import { memo } from 'react';
import { useNavigate } from 'react-router-dom';
import { Check } from 'lucide-react';
import type { Media } from '@sakuya/shared';
import { mediaThumbUrl } from '../lib/api';
import { formatDuration } from '../lib/format';
import { pressable, type Press } from '../lib/pressable';
import { HeartButton } from './HeartButton';
import { TagName, useTagLabelText } from './TagName';
import { DiscoverCardMenu } from './DiscoverCardMenu';
import { VideoScrub } from './VideoScrub';

/** Shown on hover, on keyboard focus, and always where there is no pointer to hover with. */
const HOVER_ONLY = 'opacity-0 group-hover:opacity-100 focus-within:opacity-100 [@media(hover:none)]:opacity-100';

function VideoBadge() {
  return (
    <div className="absolute left-1.5 top-1.5 rounded bg-accent/85 px-1.5 py-px text-[9px] glass:left-2 glass:top-2 glass:rounded-full glass:px-2 glass:py-0.5 font-bold tracking-wide text-white">
      VIDEO
    </div>
  );
}

function DurationBadge({ seconds }: { seconds: number | null }) {
  const label = formatDuration(seconds);
  if (!label) return null;
  return (
    <div className="absolute bottom-1.5 right-1.5 rounded bg-black/70 px-1.5 py-px text-[10px] glass:bottom-2 glass:right-2 glass:rounded-full glass:bg-black/60 glass:px-2 glass:py-0.5 font-semibold text-zinc-100">
      {label}
    </div>
  );
}

/**
 * Square virtualized-grid card with hover overlay.
 *
 * Memoized because a grid renders dozens of these and every selection click re-renders the
 * parent. The card takes its own `index` and a stable `onActivate` rather than a prepared
 * click handler: a per-card closure would be a new prop on every parent render and defeat the
 * memo entirely.
 */
function ReasonBadge({ tag, related }: { tag: string; related: boolean }) {
  const label = useTagLabelText(tag);
  const navigate = useNavigate();
  return (
    <button
      type="button"
      title={`${related ? `Related to tags you like: "${label}"` : `Recommended because you like "${label}"`}. Click to browse it.`}
      onClick={(e) => {
        e.stopPropagation();
        navigate(`/explore?tags=${encodeURIComponent(tag)}`);
      }}
      className={`absolute bottom-1.5 left-1.5 flex max-w-[85%] cursor-pointer rounded px-1.5 py-px glass:bottom-2 glass:left-2 glass:rounded-full glass:px-2 glass:py-0.5 text-[9.5px] font-bold tracking-wide text-white hover:brightness-110 ${
        related ? 'bg-teal-500/85' : 'bg-accent/85'
      }`}
    >
      {related && <span className="mr-1 flex-none">~</span>}
      <TagName tag={tag} />
    </button>
  );
}

export const MediaCard = memo(function MediaCard({
  item,
  index,
  onActivate,
  selectMode,
  selected,
  discoverMenu,
}: {
  item: Media;
  index: number;
  onActivate: (index: number, e: Press) => void;
  /** In select mode a click toggles the card instead of opening the viewer. */
  selectMode?: boolean;
  selected?: boolean;
  /** Discover's "⋯" menu: Not interested, Less of, More like this. */
  discoverMenu?: boolean;
}) {
  return (
    <div
      {...pressable((e) => onActivate(index, e))}
      aria-label={item.filename}
      aria-pressed={selectMode ? !!selected : undefined}
      className="group/card cursor-pointer select-none rounded-media outline-none focus-visible:ring-2 focus-visible:ring-accent"
    >
      <div
        className={`group relative aspect-square w-full overflow-hidden rounded-media border bg-zinc-900 glass:bg-white/[0.03] glass:transition-colors ${
          selected ? 'border-accent ring-2 ring-accent' : 'border-line glass:border-white/[0.07] glass:hover:border-white/25'
        }`}
      >
        <img
          src={mediaThumbUrl(item)}
          alt={item.filename}
          loading="lazy"
          className="h-full w-full object-cover"
        />
        {item.type === 'video' && <VideoScrub media={item} />}
        {item.type === 'video' && <VideoBadge />}
        <DurationBadge seconds={item.durationSeconds} />
        {item.reasonTag && <ReasonBadge tag={item.reasonTag} related={!!item.reasonRelated} />}
        {selectMode ? (
          <>
            {!selected && <div className="absolute inset-0 bg-zinc-950/40" />}
            <div
              className={`absolute right-1.5 top-1.5 flex h-[19px] w-[19px] items-center justify-center rounded-md border ${
                selected ? 'border-accent bg-accent text-white' : 'border-zinc-400 bg-black/50'
              }`}
            >
              {selected && <Check size={13} strokeWidth={3} />}
            </div>
          </>
        ) : (
          <div className="absolute right-1.5 top-1.5 flex items-center gap-1.5">
            {discoverMenu && <DiscoverCardMenu item={item} />}
            <div className={`transition-opacity ${item.liked ? 'opacity-100' : HOVER_ONLY}`}>
              <HeartButton mediaId={item.id} liked={item.liked} />
            </div>
          </div>
        )}
        <div className="absolute inset-x-0 bottom-0 bg-gradient-to-t from-black/85 to-transparent px-2.5 pb-2 pt-6 opacity-0 transition-opacity group-hover:opacity-100 group-focus-visible/card:opacity-100">
          <div className="truncate text-xs font-bold text-white">{item.filename}</div>
          <div className="mt-0.5 text-[10.5px] text-zinc-300">
            {item.tagCount} tag{item.tagCount === 1 ? '' : 's'}
          </div>
        </div>
      </div>
    </div>
  );
});

/** Wide 16:9 card for dashboard rows. */
export function WideCard({
  item,
  onClick,
  showProgress,
}: {
  item: Media;
  onClick: () => void;
  showProgress?: boolean;
}) {
  return (
    <div
      {...pressable(onClick)}
      aria-label={item.filename}
      className="group w-[200px] flex-none cursor-pointer rounded-media outline-none focus-visible:ring-2 focus-visible:ring-accent"
    >
      <div className="relative h-[112px] w-[200px] overflow-hidden rounded-media border border-line bg-zinc-900 glass:border-white/[0.07] glass:transition-colors glass:group-hover:border-white/25">
        <img src={mediaThumbUrl(item)} alt={item.filename} loading="lazy" className="h-full w-full object-cover" />
        {item.type === 'video' && <VideoScrub media={item} />}
        {showProgress && (
          <div className="absolute inset-x-0 bottom-0 h-[3px] bg-white/15">
            <div className="h-full bg-accent" style={{ width: `${Math.round(item.viewProgress * 100)}%` }} />
          </div>
        )}
        {item.type === 'video' && <VideoBadge />}
        <DurationBadge seconds={item.durationSeconds} />
        <div
          className={`absolute right-1.5 top-1.5 transition-opacity ${
            item.liked ? 'opacity-100' : HOVER_ONLY
          }`}
        >
          <HeartButton mediaId={item.id} liked={item.liked} size="sm" />
        </div>
      </div>
      <div className="mt-[7px] truncate text-[12.5px] font-semibold text-zinc-200 glass:text-zinc-100">{item.filename}</div>
      <div className="mt-px text-[11px] text-zinc-500">{item.libraryName}</div>
    </div>
  );
}
