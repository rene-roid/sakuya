import { useCallback, useEffect, useState, useSyncExternalStore, type ReactNode } from 'react';
import { createPortal } from 'react-dom';
import { Copy, Ellipsis, Minus, Square, X } from 'lucide-react';
import { desktopBridge, useDesktopFrame, type DesktopFrame, type DesktopMenuItem } from '../lib/desktop';
import { MenuItem, MenuLabel, MenuPanel } from './Menu';
import { onModalsChange, topModal } from './Modal';

/** How far down the window can be taken hold of: the height of the top bar. */
const DRAG_HEIGHT = 60;
/** A press only becomes a drag once the pointer moves, so a click still gets to what it is on. */
const DRAG_AFTER = 3;
const INTERACTIVE = 'a, button, input, select, textarea, label, summary, video, [role="button"], [contenteditable]';

/** Empty space at the top of whatever is showing: a part marked `data-window-drag`, or the page itself. */
function isDragArea(e: MouseEvent): boolean {
  const target = e.target as Element;
  if (e.clientY >= DRAG_HEIGHT || target.closest(INTERACTIVE)) return false;
  return target.matches('html, body, #root, dialog') || !!target.closest('[data-window-drag]');
}

/** Makes the top of the page behave like a title bar: drag to move, double-click to maximise. */
function useTitleBar(frame: DesktopFrame, onMenu: () => void) {
  useEffect(() => {
    let from: { x: number; y: number } | null = null;
    const listening = new AbortController();
    const on = <K extends keyof WindowEventMap>(type: K, fn: (e: WindowEventMap[K]) => void) =>
      window.addEventListener(type, fn, { capture: true, signal: listening.signal });
    on('mousedown', (e) => (from = e.button === 0 && isDragArea(e) ? { x: e.screenX, y: e.screenY } : null));
    on('mouseup', () => (from = null));
    on('mousemove', (e) => {
      if (!from || Math.hypot(e.screenX - from.x, e.screenY - from.y) < DRAG_AFTER) return;
      from = null;
      if (e.buttons & 1) frame.drag();
    });
    on('dblclick', (e) => isDragArea(e) && frame.toggleMaximize());
    on('contextmenu', (e) => {
      if (!isDragArea(e)) return;
      e.preventDefault();
      onMenu();
    });
    return () => listening.abort();
  }, [frame, onMenu]);
}

function FrameButton({
  label,
  danger,
  expanded,
  onClick,
  children,
}: {
  label: string;
  danger?: boolean;
  expanded?: boolean;
  onClick: () => void;
  children: ReactNode;
}) {
  return (
    <button
      type="button"
      // The keyboard has the system's own shortcuts for these; Tab stays with the page.
      tabIndex={-1}
      title={label}
      aria-label={label}
      aria-expanded={expanded}
      onClick={onClick}
      className={`flex h-8 w-8 cursor-pointer items-center justify-center rounded-lg text-zinc-400 transition-colors glass:rounded-full ${
        danger ? 'hover:bg-red-600 hover:text-white' : 'hover:bg-white/8 hover:text-zinc-100'
      } ${expanded ? 'bg-white/8 text-zinc-100' : ''}`}
    >
      {children}
    </button>
  );
}

function AppMenu({ frame, onClose }: { frame: DesktopFrame; onClose: () => void }) {
  const [items, setItems] = useState<DesktopMenuItem[]>([]);
  useEffect(() => {
    let live = true;
    frame.menu().then((next) => live && setItems(next ?? []));
    return () => {
      live = false;
    };
  }, [frame]);
  if (!items.length) return null;
  return (
    <MenuPanel width={220} onClose={onClose}>
      {items.map(({ label, enabled, checked }, i) =>
        !label ? (
          <div key={i} className="my-1 border-t border-line" />
        ) : i === 0 ? (
          <MenuLabel key={i}>{label}</MenuLabel>
        ) : (
          <MenuItem
            key={i}
            label={label}
            active={!!checked}
            disabled={!enabled}
            onClick={() => {
              onClose();
              frame.choose(label);
            }}
          />
        ),
      )}
    </MenuPanel>
  );
}

/**
 * The desktop app's window has no title bar of the system's: these buttons and the page's own top bar are
 * it. Nothing of this shows in a browser.
 */
export function WindowFrame() {
  const frame = desktopBridge()?.frame;
  return frame ? <Frame frame={frame} /> : null;
}

function Frame({ frame }: { frame: DesktopFrame }) {
  const { maximized, fullscreen, resizeTop } = useDesktopFrame(frame);
  const [menuOpen, setMenuOpen] = useState(false);
  const closeMenu = useCallback(() => setMenuOpen(false), []);
  // An open <dialog> takes every click outside itself, so the buttons move into it.
  const modal = useSyncExternalStore(onModalsChange, topModal);
  useTitleBar(
    frame,
    useCallback(() => setMenuOpen(true), []),
  );

  // Room for the buttons, see index.css.
  useEffect(() => {
    document.documentElement.toggleAttribute('data-window-frame', !fullscreen);
    return () => document.documentElement.removeAttribute('data-window-frame');
  }, [fullscreen]);

  if (fullscreen) return null;
  return createPortal(
    <>
      <div className="fixed right-2.5 top-0 z-[96] flex h-(--frame-h) select-none items-center gap-0.5">
        <div className="relative">
          <FrameButton label="Menu" expanded={menuOpen} onClick={() => setMenuOpen((open) => !open)}>
            <Ellipsis size={16} />
          </FrameButton>
          {menuOpen && <AppMenu frame={frame} onClose={closeMenu} />}
        </div>
        <FrameButton label="Minimize" onClick={() => frame.minimize()}>
          <Minus size={16} />
        </FrameButton>
        <FrameButton label={maximized ? 'Restore' : 'Maximize'} onClick={() => frame.toggleMaximize()}>
          {maximized ? <Copy size={13} className="-scale-x-100" /> : <Square size={13} />}
        </FrameButton>
        <FrameButton label="Close" danger onClick={() => frame.close()}>
          <X size={17} />
        </FrameButton>
      </div>
      {resizeTop && !maximized && (
        <div
          className="fixed inset-x-0 top-0 z-[97] h-1 cursor-ns-resize"
          onMouseDown={(e) => e.button === 0 && frame.resizeTop()}
        />
      )}
    </>,
    modal ?? document.body,
  );
}
