import { useId, useLayoutEffect, useRef, useState } from 'react';
import { createPortal } from 'react-dom';
import { useQuery } from '@tanstack/react-query';
import { Search, TextSearch } from 'lucide-react';
import { api } from '../lib/api';
import { useDebounce } from '../hooks/useDebounce';
import { TagName } from './TagName';

interface TagSearchInputProps {
  tags: string[];
  onAddTag: (tag: string) => void;
  onRemoveTag: (tag: string) => void;
  libraryId?: number;
  /** Called when the user submits text that wasn't completed into a tag. */
  onFreeText?: (q: string) => void;
  placeholder?: string;
  /** Render selected tags as chips inside the box. Off when the caller lists them itself. */
  showChips?: boolean;
  /**
   * Search by description: a toggle at the end of the box. While it is on, nothing is completed
   * into a tag and Enter hands the whole text to `onSubmit`.
   */
  describe?: { active: boolean; onToggle: () => void; onSubmit: (text: string) => void };
}

/**
 * Search box where selected tags render as chips inside the input. Completing a tag is
 * always explicit — Tab, or arrow-select then Space — so Enter stays free-text search and
 * never hijacks what you typed. Suggestions apply only to the token after the last space
 * or comma, so free text and tags can be mixed in one query. Backspace on an empty input
 * removes the last chip.
 *
 * With `showChips` off the box stays exactly one line tall however many tags are selected,
 * and the caller is responsible for showing (and removing) them somewhere it has room for.
 *
 * The suggestion list is portalled to the body rather than positioned inside the box: the filter
 * toolbar clips its own row (`overflow-hidden`, so controls can collapse), which would cut the
 * list off, and anything the caller renders under the box would paint over what's left.
 */
export function TagSearchInput({
  tags,
  onAddTag,
  onRemoveTag,
  libraryId,
  onFreeText,
  placeholder = 'Search tags…',
  showChips = true,
  describe,
}: TagSearchInputProps) {
  const describing = !!describe?.active;
  const [text, setText] = useState('');
  const [highlight, setHighlight] = useState(-1);
  const [focused, setFocused] = useState(false);
  const inputRef = useRef<HTMLInputElement>(null);
  const boxRef = useRef<HTMLDivElement>(null);
  const [anchor, setAnchor] = useState<{ top: number; left: number; width: number } | null>(null);
  const listId = useId();

  // Tags never contain a space or a comma, so either character closes off whatever was
  // typed before it as literal free text. Only the token after the last one is a tag
  // candidate, which lets a single query mix free text with completed tags.
  const segmentStart = Math.max(text.lastIndexOf(' '), text.lastIndexOf(',')) + 1;
  const prefix = text.slice(0, segmentStart);
  const segment = text.slice(segmentStart);
  const debounced = useDebounce(segment.trim());

  const { data: suggestions } = useQuery({
    queryKey: ['tags', 'suggest', debounced, libraryId],
    queryFn: () => api.tags({ q: debounced, libraryId, limit: 8 }),
    enabled: debounced.length > 0 && !describing,
    staleTime: 30_000,
  });
  const visible = (suggestions ?? []).filter((s) => !tags.includes(s.name));
  // Until the debounce catches up the list belongs to an older segment, and Tab would complete it.
  const showDropdown =
    !describing && focused && segment.trim().length > 0 && debounced === segment.trim() && visible.length > 0;

  // The list is fixed-positioned, so it has to follow the box: the toolbar it sits in is sticky,
  // and both page scroll and a resize move the box out from under a stale measurement.
  useLayoutEffect(() => {
    if (!showDropdown) return;
    const measure = () => {
      const box = boxRef.current;
      if (box) {
        const r = box.getBoundingClientRect();
        setAnchor({ top: r.bottom + 4, left: r.left, width: r.width });
      }
    };
    measure();
    // Capture phase: the box can sit inside a scrolling panel, whose scroll never reaches window.
    window.addEventListener('scroll', measure, true);
    window.addEventListener('resize', measure);
    return () => {
      window.removeEventListener('scroll', measure, true);
      window.removeEventListener('resize', measure);
    };
  }, [showDropdown]);

  // Keeps the free text typed before the completed token; only the token becomes a chip.
  const commit = (tag: string) => {
    onAddTag(tag);
    setText(prefix);
    setHighlight(-1);
  };

  const submitFreeText = () => {
    // Drop the trailing separator left behind when the last token was completed into a chip.
    const raw = text.replace(/[\s,]+$/, '').trim();
    if (!raw) return;
    if (describing) describe!.onSubmit(raw);
    else if (onFreeText) onFreeText(raw);
    else onAddTag(raw);
    setText('');
    setHighlight(-1);
  };

  const onKeyDown = (e: React.KeyboardEvent<HTMLInputElement>) => {
    if (showDropdown && (e.key === 'ArrowDown' || e.key === 'ArrowUp')) {
      e.preventDefault();
      setHighlight((h) => (e.key === 'ArrowDown' ? Math.min(h + 1, visible.length - 1) : Math.max(h - 1, -1)));
    } else if (e.key === 'Tab' && showDropdown) {
      e.preventDefault();
      commit(visible[highlight >= 0 ? highlight : 0].name);
    } else if (e.key === ' ' && showDropdown && highlight >= 0) {
      e.preventDefault();
      commit(visible[highlight].name);
    } else if (e.key === 'Enter') {
      if (showDropdown && highlight >= 0) commit(visible[highlight].name);
      else submitFreeText();
    } else if (e.key === 'Backspace' && text.length === 0 && tags.length > 0) {
      onRemoveTag(tags[tags.length - 1]);
    }
  };

  return (
    <div className="relative w-full">
      <div
        ref={boxRef}
        className="flex w-full flex-wrap items-center gap-1.5 rounded-lg border border-line bg-zinc-900 px-2 py-1.5 focus-within:border-line-hover glass:min-h-9 glass:rounded-full glass:border-white/[0.07] glass:bg-white/[0.04] glass:pl-3 glass:transition-colors glass:focus-within:border-white/20 glass:focus-within:bg-white/[0.06]"
        onClick={() => inputRef.current?.focus()}
      >
        <Search size={15} className="hidden shrink-0 text-zinc-500 glass:block" />
        {showChips &&
          tags.map((tag) => (
            <span
              key={tag}
              className="flex items-center gap-1.5 rounded-full border border-accent/40 bg-accent/15 py-0.5 pl-2.5 pr-1.5 text-xs font-semibold text-violet-300"
            >
              <TagName tag={tag} />
              <button
                type="button"
                aria-label={`Remove ${tag}`}
                className="flex h-4 w-4 cursor-pointer items-center justify-center rounded-full bg-accent/25"
                onClick={(e) => {
                  e.stopPropagation();
                  onRemoveTag(tag);
                }}
              >
                ×
              </button>
            </span>
          ))}
        <input
          ref={inputRef}
          value={text}
          onChange={(e) => {
            setText(e.target.value);
            setHighlight(-1);
          }}
          onKeyDown={onKeyDown}
          onFocus={() => setFocused(true)}
          onBlur={() => setTimeout(() => setFocused(false), 120)}
          placeholder={describing ? 'Describe a picture…' : showChips && tags.length > 0 ? '' : placeholder}
          aria-label={describing ? 'Search by description' : placeholder}
          role="combobox"
          aria-autocomplete="list"
          aria-expanded={showDropdown}
          aria-controls={showDropdown ? listId : undefined}
          aria-activedescendant={showDropdown && highlight >= 0 ? `${listId}-${highlight}` : undefined}
          className="min-w-[80px] flex-1 bg-transparent text-[13px] text-zinc-100 outline-none placeholder:text-zinc-500"
        />
        {describe && (
          <button
            type="button"
            title={describing ? 'Back to tag and filename search' : 'Search by description'}
            aria-pressed={describing}
            onClick={(e) => {
              e.stopPropagation();
              describe.onToggle();
              inputRef.current?.focus();
            }}
            className={`-my-0.5 flex flex-none cursor-pointer items-center gap-1 rounded-md px-1.5 py-0.5 text-[11.5px] font-semibold glass:rounded-full ${
              describing ? 'bg-accent/15 text-accent' : 'text-zinc-500 hover:text-zinc-200'
            }`}
          >
            <TextSearch size={13} />
            <span className={describing ? '' : 'hidden sm:inline'}>Describe</span>
          </button>
        )}
      </div>
      {/* Inside a modal <dialog> the list has to live in the dialog too: a modal sits in the top
          layer and leaves the rest of the page inert. */}
      {showDropdown &&
        anchor &&
        createPortal(
          <div
            id={listId}
            role="listbox"
            aria-label="Tags"
            style={{ top: anchor.top, left: anchor.left, width: anchor.width }}
            className="fixed z-[97] overflow-hidden rounded-lg border border-line-hover bg-zinc-900 shadow-[0_8px_24px_rgba(0,0,0,0.5)] glass:rounded-panel glass:border-white/12 glass:bg-[#18181b]/95 glass:p-1 glass:shadow-[0_24px_64px_rgba(0,0,0,0.5)] glass:backdrop-blur-xl"
          >
            {visible.map((s, i) => (
              <div
                key={s.name}
                id={`${listId}-${i}`}
                role="option"
                aria-selected={i === highlight}
                onMouseDown={(e) => {
                  e.preventDefault();
                  commit(s.name);
                }}
                onMouseEnter={() => setHighlight(i)}
                className={`flex cursor-pointer items-center justify-between px-3 py-2 text-[12.5px] glass:rounded-lg ${
                  i === highlight ? 'bg-zinc-800 text-zinc-100 glass:bg-white/10' : 'text-zinc-200'
                }`}
              >
                <TagName tag={s} />
                <span className="ml-2 flex flex-none items-center gap-2 text-[11px] text-zinc-500">
                  {s.displayName && <span className="text-zinc-600">{s.name}</span>}
                  {s.count}
                </span>
              </div>
            ))}
          </div>,
          boxRef.current?.closest('dialog') ?? document.body,
        )}
    </div>
  );
}
