import { useEffect, useRef, type ReactNode } from 'react';
import { Check } from 'lucide-react';

/**
 * Dropdown panel anchored to a `relative` parent, which also holds the button that toggles it.
 * `side` is where the panel goes relative to that parent — 'top' for bars pinned to the bottom
 * of the screen, 'bottom' for anything in a header — and `align` the edge the two share.
 */
export function MenuPanel({
  side = 'bottom',
  align = 'right',
  width = 230,
  onClose,
  children,
}: {
  side?: 'top' | 'bottom';
  align?: 'left' | 'right';
  width?: number;
  onClose: () => void;
  children: ReactNode;
}) {
  const ref = useRef<HTMLDivElement>(null);
  // Capture phase, and the event stops here: Escape should dismiss the menu and nothing else.
  // Select mode listens for Escape on window too, and closing a menu must not also throw away
  // the selection underneath it. Same for a click elsewhere, which would open whatever it lands on.
  // It is caught here rather than on a full-screen layer, because a blurred bar confines one to itself.
  useEffect(() => {
    const onClick = (e: MouseEvent) => {
      if (ref.current?.parentElement?.contains(e.target as Node)) return;
      e.preventDefault();
      e.stopPropagation();
      onClose();
    };
    const onKey = (e: KeyboardEvent) => {
      if (e.key !== 'Escape') return;
      e.preventDefault();
      e.stopPropagation();
      onClose();
    };
    window.addEventListener('click', onClick, true);
    window.addEventListener('keydown', onKey, true);
    return () => {
      window.removeEventListener('click', onClick, true);
      window.removeEventListener('keydown', onKey, true);
    };
  }, [onClose]);

  return (
    <div
      ref={ref}
      style={{ width }}
      className={`absolute z-[71] overflow-hidden rounded-lg border border-line-strong bg-zinc-900 py-1 shadow-[0_8px_24px_rgba(0,0,0,0.5)] ${
        align === 'left' ? 'left-0' : 'right-0'
      } ${side === 'top' ? 'bottom-[calc(100%+6px)]' : 'top-[calc(100%+6px)]'}`}
    >
      {children}
    </div>
  );
}

export function MenuItem({
  icon,
  label,
  active,
  disabled,
  onClick,
}: {
  icon?: ReactNode;
  label: ReactNode;
  /** Marks the chosen option in a group of alternatives. */
  active?: boolean;
  disabled?: boolean;
  onClick: () => void;
}) {
  return (
    <button
      type="button"
      disabled={disabled}
      aria-current={active || undefined}
      onClick={onClick}
      className={`flex w-full cursor-pointer items-center gap-2 px-3 py-2 text-left text-[12.5px] font-semibold enabled:hover:bg-white/5 enabled:hover:text-zinc-100 disabled:cursor-default disabled:opacity-40 ${
        active ? 'text-zinc-100' : 'text-zinc-300'
      }`}
    >
      {icon !== undefined && <span className="flex-none text-zinc-500">{icon}</span>}
      <span className="flex-1 truncate">{label}</span>
      {active && <Check size={13} className="flex-none text-accent" />}
    </button>
  );
}

/** Section header for a group of related rows. */
export function MenuLabel({ children }: { children: ReactNode }) {
  return (
    <div className="px-3 pb-1 pt-2 text-[10px] font-bold uppercase tracking-[0.6px] text-zinc-600">{children}</div>
  );
}
