import { Fragment, useRef, useState, type ReactNode } from 'react';
import { useMutation, useQueryClient } from '@tanstack/react-query';
import { Shuffle, ArrowUp, ArrowDown, Heart, X, BookmarkPlus, ListChecks, MoreVertical, TextSearch } from 'lucide-react';
import { TagSearchInput } from './TagSearchInput';
import { TagName } from './TagName';
import { MenuItem, MenuLabel, MenuPanel } from './Menu';
import { Segmented, TYPE_OPTIONS } from './Segmented';
import { api } from '../lib/api';
import { exploreQueryString } from '../hooks/useFilters';
import { useOverflowCount } from '../hooks/useOverflowCount';
import { useSettings } from '../hooks/useSettings';
import type { FilterState, FilterActions } from '../hooks/useFilters';
import type { SelectionApi } from '../hooks/useSelection';

function buttonStyle(accent?: boolean): string {
  return `flex flex-none cursor-pointer items-center gap-1.5 whitespace-nowrap rounded-lg border px-3 py-[7px] text-[13px] font-semibold glass:rounded-full glass:px-3.5 ${
    accent ? 'border-accent/40 text-accent' : 'border-line text-zinc-400 hover:text-zinc-200'
  }`;
}

/** Chips shown before the list folds into a "+N more" toggle — roughly two wrapped lines. */
const CHIP_LIMIT = 12;

const SORTS = [
  { key: 'recent', label: 'Recent' },
  { key: 'name', label: 'Name' },
  { key: 'size', label: 'Size' },
] as const;

/** One control in the row: its inline form, and how it reads once it moves into the menu. */
interface ToolbarItem {
  id: string;
  inline: ReactNode;
  /** Pinned items never collapse — the row is useless without them. */
  pinned?: boolean;
  menu?: ReactNode;
}

/**
 * Filter row for the media grids. The controls always occupy exactly one line: when the window
 * leaves too little room, they move into a three-dot menu from the right edge inward — Save,
 * Select, Clear all, Randomize, Sort, Type — until the rest fits. The search box stays put at
 * every width.
 *
 * Active filters (tag chips and free-text terms) are never part of that row — a handful of them
 * would eat every control's width, and the row clips what doesn't fit. They wrap onto their own
 * lines underneath instead, where growing sideways costs nothing.
 */
export function FilterToolbar({
  filters,
  actions,
  selection,
}: {
  filters: FilterState;
  actions: FilterActions;
  selection?: SelectionApi;
}) {
  const DirIcon = filters.dir === 'asc' ? ArrowUp : ArrowDown;
  const qc = useQueryClient();
  const boxRef = useRef<HTMLDivElement>(null);
  const rowRef = useRef<HTMLDivElement>(null);
  const [menuOpen, setMenuOpen] = useState(false);
  const [showAllChips, setShowAllChips] = useState(false);
  const describeEnabled = useSettings()?.semantic_search_enabled === '1';
  const [describing, setDescribing] = useState(!!filters.describe);
  const query = exploreQueryString(filters);
  const hasFilters =
    filters.tags.length > 0 || filters.q.length > 0 || !!filters.describe || filters.liked || filters.typeParam !== 'all';
  const saveSearch = useMutation({
    mutationFn: (name: string) => api.createSavedSearch({ name, query }),
    onSuccess: () => qc.invalidateQueries({ queryKey: ['saved-searches'] }),
  });

  const canSelect = !!selection && !selection.active;
  const promptSaveSearch = () => {
    const name = window.prompt('Name this search')?.trim();
    if (name) saveSearch.mutate(name);
  };
  const fromMenu = (run: () => void) => () => {
    setMenuOpen(false);
    run();
  };

  const items: ToolbarItem[] = [
    {
      id: 'type',
      inline: (
        <Segmented options={TYPE_OPTIONS} value={filters.typeParam} onChange={actions.setType} className="flex-none">
          <button
            type="button"
            title="Show only liked media"
            aria-label="Show only liked media"
            aria-pressed={filters.liked}
            className={`flex cursor-pointer items-center rounded-md px-[13px] py-1.5 text-[13px] font-semibold glass:rounded-full ${
              filters.liked ? 'bg-rose-500 text-white' : 'text-zinc-400 hover:text-rose-400'
            }`}
            onClick={actions.toggleLiked}
          >
            <Heart size={13} fill={filters.liked ? 'currentColor' : 'none'} />
          </button>
        </Segmented>
      ),
      menu: (
        <div key="type">
          <MenuLabel>Type</MenuLabel>
          {TYPE_OPTIONS.map((t) => (
            <MenuItem
              key={t.key}
              label={t.label}
              active={filters.typeParam === t.key}
              onClick={fromMenu(() => actions.setType(t.key))}
            />
          ))}
          <MenuItem
            icon={<Heart size={13} fill={filters.liked ? 'currentColor' : 'none'} />}
            label="Liked only"
            active={filters.liked}
            onClick={fromMenu(actions.toggleLiked)}
          />
        </div>
      ),
    },
    {
      id: 'sort',
      inline: (
        <Segmented
          options={SORTS.map((srt) => ({
            key: srt.key,
            label: (
              <span className="flex items-center gap-1">
                {srt.label}
                {filters.sort === srt.key && <DirIcon size={13} />}
              </span>
            ),
          }))}
          value={filters.sort}
          onChange={actions.setSort}
          className="flex-none"
        />
      ),
      menu: (
        <div key="sort">
          <MenuLabel>Sort</MenuLabel>
          {SORTS.map((srt) => (
            <MenuItem
              key={srt.key}
              icon={filters.sort === srt.key ? <DirIcon size={13} /> : undefined}
              label={srt.label}
              active={filters.sort === srt.key}
              // Kept open: re-picking the active sort flips its direction, which you want to see.
              onClick={() => actions.setSort(srt.key)}
            />
          ))}
        </div>
      ),
    },
    {
      id: 'randomize',
      inline: (
        <button type="button" className={buttonStyle(filters.sort === 'random')} onClick={actions.randomize}>
          <Shuffle size={16} />
          <span>Randomize</span>
        </button>
      ),
      menu: (
        <MenuItem key="randomize" icon={<Shuffle size={13} />} label="Randomize" onClick={fromMenu(actions.randomize)} />
      ),
    },
    {
      id: 'search',
      pinned: true,
      inline: (
        <div className="relative min-w-[220px] flex-1">
          <TagSearchInput
            tags={filters.tags}
            onAddTag={actions.addTag}
            onRemoveTag={actions.removeTag}
            onFreeText={actions.addQ}
            libraryId={filters.libraryId}
            placeholder="Add tag filter, press Enter…"
            showChips={false}
            describe={
              describeEnabled
                ? { active: describing, onToggle: () => setDescribing((on) => !on), onSubmit: actions.setDescribe }
                : undefined
            }
          />
        </div>
      ),
    },
  ];

  // A description ranks by fit, so there is no order to pick.
  if (filters.describe) {
    for (const id of ['sort', 'randomize']) items.splice(items.findIndex((item) => item.id === id), 1);
  }
  if (hasFilters) {
    items.push({
      id: 'clear',
      inline: (
        <button type="button" title="Clear every active filter" className={buttonStyle()} onClick={actions.clearFilters}>
          <X size={16} />
          <span>Clear all</span>
        </button>
      ),
      menu: <MenuItem key="clear" icon={<X size={13} />} label="Clear all filters" onClick={fromMenu(actions.clearFilters)} />,
    });
  }
  if (canSelect) {
    items.push({
      id: 'select',
      inline: (
        <button type="button" title="Select multiple files for bulk actions" className={buttonStyle()} onClick={selection.enter}>
          <ListChecks size={16} />
          <span>Select</span>
        </button>
      ),
      menu: <MenuItem key="select" icon={<ListChecks size={13} />} label="Select" onClick={fromMenu(selection.enter)} />,
    });
  }
  if (query) {
    items.push({
      id: 'save',
      inline: (
        <button type="button" title="Save these filters as a search" className={buttonStyle()} onClick={promptSaveSearch}>
          <BookmarkPlus size={16} />
          <span>Save</span>
        </button>
      ),
      menu: (
        <MenuItem key="save" icon={<BookmarkPlus size={13} />} label="Save search" onClick={fromMenu(promptSaveSearch)} />
      ),
    });
  }

  const collapsible = items.filter((item) => !item.pinned);
  const signature = `${items.map((i) => i.id).join('|')}|${filters.sort}|${filters.dir}|${filters.liked}|${describing}`;
  const hiddenCount = useOverflowCount(rowRef, boxRef, collapsible.length, signature);
  // Collapse right to left: the last `hiddenCount` collapsible controls move into the menu.
  const hiddenIds = new Set(collapsible.slice(collapsible.length - hiddenCount).map((item) => item.id));
  // An active filter must never disappear without a trace, so the button carries a dot when
  // what it swallowed isn't in its default state.
  const hiddenActive =
    (hiddenIds.has('type') && (filters.typeParam !== 'all' || filters.liked)) ||
    (hiddenIds.has('sort') && filters.sort !== 'recent');

  // Tag filters and free-text terms read the same way — an active filter you can click off —
  // so they share one list rather than sitting in two places with two shapes.
  const chips = [
    ...(filters.describe
      ? [
          {
            id: 'describe',
            label: filters.describe,
            tag: false,
            describe: true,
            remove: () => actions.setDescribe(''),
          },
        ]
      : []),
    ...filters.tags.map((tag) => ({ id: `tag:${tag}`, label: tag, tag: true, remove: () => actions.removeTag(tag) })),
    ...filters.q.map((term) => ({
      id: `q:${term}`,
      label: `“${term}”`,
      tag: false,
      remove: () => actions.removeQ(term),
    })),
  ];
  // Past a couple of wrapped lines the chips push the grid off the screen, so the tail folds
  // away behind a count until it's asked for.
  const visibleChips = showAllChips ? chips : chips.slice(0, CHIP_LIMIT);

  return (
    <div className="flex min-w-0 flex-col gap-2.5">
      {/* The overflow button sits outside the clipped row: a dropdown inside it would be cut off,
          and a row whose own width the button changes would restart the measuring cycle forever. */}
      <div ref={boxRef} className="flex items-center gap-4">
        <div ref={rowRef} className="flex min-w-0 flex-1 flex-nowrap items-center gap-4 overflow-hidden">
          {items.filter((item) => !hiddenIds.has(item.id)).map((item) => (
            <Fragment key={item.id}>{item.inline}</Fragment>
          ))}
        </div>
        {hiddenIds.size > 0 && (
          <div className="relative flex-none">
            <button
              type="button"
              title="More filters"
              aria-label="More filters"
              aria-expanded={menuOpen}
              className="relative flex cursor-pointer items-center rounded-lg border border-line px-2 py-[7px] text-zinc-400 hover:text-zinc-200 glass:rounded-full"
              onClick={() => setMenuOpen((open) => !open)}
            >
              <MoreVertical size={16} />
              {hiddenActive && (
                <span className="absolute right-[3px] top-[3px] h-[6px] w-[6px] rounded-full bg-accent" />
              )}
            </button>
            {menuOpen && (
              <MenuPanel width={210} onClose={() => setMenuOpen(false)}>
                {collapsible.filter((item) => hiddenIds.has(item.id)).map((item) => item.menu)}
              </MenuPanel>
            )}
          </div>
        )}
      </div>
      {chips.length > 0 && (
        <div className="flex flex-wrap items-center gap-1.5">
          {visibleChips.map((chip) => (
            <span
              key={chip.id}
              className={`flex items-center gap-1.5 rounded-full border py-0.5 pl-2.5 pr-1.5 text-xs font-semibold ${
                chip.tag ? 'border-accent/40 bg-accent/15 text-violet-300' : 'border-line-strong bg-zinc-800 text-zinc-300'
              }`}
            >
              {'describe' in chip && <TextSearch size={12} className="-ml-0.5 text-zinc-400" />}
              {chip.tag ? <TagName tag={chip.label} /> : 'describe' in chip ? `“${chip.label}”` : chip.label}
              <button
                type="button"
                title={`Remove ${chip.label}`}
                aria-label={`Remove ${chip.label}`}
                className={`flex h-4 w-4 cursor-pointer items-center justify-center rounded-full ${
                  chip.tag ? 'bg-accent/25' : 'bg-zinc-700'
                }`}
                onClick={chip.remove}
              >
                <X size={11} />
              </button>
            </span>
          ))}
          {chips.length > CHIP_LIMIT && (
            <button
              type="button"
              className="cursor-pointer rounded-full border border-line-strong px-2.5 py-[3px] text-xs font-semibold text-zinc-400 hover:text-zinc-200"
              onClick={() => setShowAllChips((open) => !open)}
            >
              {showAllChips ? 'Show less' : `+${chips.length - CHIP_LIMIT} more`}
            </button>
          )}
        </div>
      )}
    </div>
  );
}
