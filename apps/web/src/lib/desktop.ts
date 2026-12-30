import { useEffect, useState } from 'react';

/** Mirrors the state cpp/desktop/updates.cpp keeps; the desktop app sends it whenever it changes. */
export interface DesktopUpdateState {
  status: 'idle' | 'checking' | 'downloading' | 'ready' | 'installing' | 'error';
  currentVersion: string;
  /** The version being downloaded or ready to install. */
  version: string | null;
  percent: number;
  error: string | null;
  checkedAt: number | null;
  /** Set on the first start after an update installed, until dismissed. */
  justUpdated: string | null;
  autoUpdate: boolean;
}

/** How the window is right now. `resizeTop`: the page has to offer the top edge for resizing itself. */
export interface DesktopFrameState {
  maximized: boolean;
  fullscreen: boolean;
  resizeTop: boolean;
}

/** An entry of the app's menu, the one the tray icon has. A separator has no label. */
export interface DesktopMenuItem {
  label: string;
  enabled: boolean;
  checked: boolean | null;
}

/** The window itself. The page draws its title bar. */
export interface DesktopFrame {
  getState(): Promise<DesktopFrameState>;
  onState(callback: (state: DesktopFrameState) => void): () => void;
  minimize(): Promise<void>;
  toggleMaximize(): Promise<void>;
  close(): Promise<void>;
  /** Move or resize the window with the pointer, whose button is down, until it is let go. */
  drag(): Promise<void>;
  resizeTop(): Promise<void>;
  menu(): Promise<DesktopMenuItem[]>;
  choose(label: string): Promise<void>;
}

/** What PAGE_SCRIPT in cpp/desktop/main.cpp defines. Absent in a browser, including one opened from the desktop app. */
export interface DesktopBridge {
  frame: DesktopFrame;
  updates: {
    getState(): Promise<DesktopUpdateState | null>;
    onState(callback: (state: DesktopUpdateState) => void): () => void;
    check(): Promise<void>;
    install(): Promise<void>;
    setAutoUpdate(on: boolean): Promise<void>;
    dismissUpdated(): Promise<void>;
  };
}

declare global {
  interface Window {
    sakuyaDesktop?: DesktopBridge;
  }
}

export const desktopBridge = (): DesktopBridge | undefined =>
  typeof window === 'undefined' ? undefined : window.sakuyaDesktop;

/**
 * The desktop app's update state. Null outside it, and in a copy that can't replace itself because a package
 * manager or an archive put it there. Undefined until the app has said which.
 */
export function useDesktopUpdates(): DesktopUpdateState | null | undefined {
  const [state, setState] = useState<DesktopUpdateState | null | undefined>(() => (desktopBridge() ? undefined : null));
  useEffect(() => {
    const updates = desktopBridge()?.updates;
    if (!updates) return;
    let live = true;
    const off = updates.onState((next) => live && setState(next));
    updates.getState().then((initial) => live && setState((current) => current ?? initial));
    return () => {
      live = false;
      off();
    };
  }, []);
  return state;
}

export function useDesktopFrame(frame: DesktopFrame): DesktopFrameState {
  const [state, setState] = useState<DesktopFrameState>({ maximized: false, fullscreen: false, resizeTop: false });
  useEffect(() => {
    let live = true;
    const off = frame.onState((next) => live && setState(next));
    frame.getState().then((initial) => live && initial && setState(initial));
    return () => {
      live = false;
      off();
    };
  }, [frame]);
  return state;
}
