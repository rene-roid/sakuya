import { lazy, Suspense, useEffect } from 'react';
import { Routes, Route } from 'react-router-dom';
import { Navbar } from './components/Navbar';
import { UiStylePicker } from './components/UiStylePicker';
import { UpdateToast } from './components/UpdateToast';
import { UploadTray } from './components/UploadButton';
import { LoginGate } from './components/LoginGate';
import { useAuth } from './hooks/useAuth';
import { applyUiStyle } from './hooks/useUiStyle';
import { useSettings } from './hooks/useSettings';
import { JobsProvider } from './hooks/useJobs';
import { DownloaderProvider } from './hooks/useDownloader';
import { Dashboard } from './routes/Dashboard';
import { SEEN_RELEASE } from './lib/latestRelease';

/** Each page is its own chunk, so opening one doesn't download the others first. */
const pages = {
  explore: () => import('./routes/Explore').then((m) => ({ default: m.Explore })),
  discover: () => import('./routes/Discover').then((m) => ({ default: m.Discover })),
  boards: () => import('./routes/Boards').then((m) => ({ default: m.Boards })),
  board: () => import('./routes/Boards').then((m) => ({ default: m.BoardView })),
  library: () => import('./routes/LibraryView').then((m) => ({ default: m.LibraryView })),
  duplicates: () => import('./routes/Duplicates').then((m) => ({ default: m.Duplicates })),
  trash: () => import('./routes/Trash').then((m) => ({ default: m.Trash })),
  characters: () => import('./routes/Characters').then((m) => ({ default: m.Characters })),
  character: () => import('./routes/Character').then((m) => ({ default: m.Character })),
  downloader: () => import('./routes/downloader/DownloaderPage').then((m) => ({ default: m.DownloaderPage })),
  settings: () => import('./routes/settings').then((m) => ({ default: m.Settings })),
};
const Explore = lazy(pages.explore);
const Discover = lazy(pages.discover);
const Boards = lazy(pages.boards);
const BoardView = lazy(pages.board);
const LibraryView = lazy(pages.library);
const Duplicates = lazy(pages.duplicates);
const Trash = lazy(pages.trash);
const Characters = lazy(pages.characters);
const Character = lazy(pages.character);
const DownloaderPage = lazy(pages.downloader);
const Settings = lazy(pages.settings);
const ReleaseNotesDialog = lazy(() =>
  import('./components/ReleaseNotesDialog').then((m) => ({ default: m.ReleaseNotesDialog })),
);

// The page in the URL starts loading alongside the login check instead of after it.
const [first, second] = window.location.pathname.split('/').slice(1);
const landing = second && first === 'characters' ? 'character' : first;
if (Object.hasOwn(pages, landing)) pages[landing as keyof typeof pages]().catch(() => {});

/** How long the landing page has the network to itself before the other pages are fetched. */
const PRELOAD_AFTER_MS = 1500;

export function App() {
  const { loading, enabled, unlocked } = useAuth();
  const settings = useSettings(unlocked);

  useEffect(() => {
    if (settings?.accent_color) {
      document.documentElement.style.setProperty('--accent', settings.accent_color);
    }
  }, [settings?.accent_color]);

  useEffect(() => {
    if (settings?.ui_style) applyUiStyle(settings.ui_style);
  }, [settings?.ui_style]);

  useEffect(() => {
    if (!unlocked) return;
    const timer = setTimeout(() => {
      for (const load of [...Object.values(pages), () => import('./components/MediaViewer')]) load().catch(() => {});
    }, PRELOAD_AFTER_MS);
    return () => clearTimeout(timer);
  }, [unlocked]);

  if (loading) return null;
  // Only gate when the server says login is on. An unreachable server has no auth status at all,
  // and showing a password prompt for it sends people hunting for a password that doesn't exist.
  if (enabled && !unlocked) return <LoginGate />;

  return (
    <JobsProvider>
      <DownloaderProvider>
        {/* The bottom padding keeps the last row clear of the phone dock. It lives here rather than
            on <body> so the login screen, which has no dock, doesn't get it, and min-h-dvh counts it
            so a page that fits the screen doesn't scroll by the dock's height. */}
        <div className="relative min-h-dvh pb-(--dock-h) text-zinc-100">
          {/* The style question comes first and only once per install. "What's new" waits until it's
              answered, so a first visit never opens two dialogs on top of each other. */}
          {settings &&
            (settings.ui_style_chosen !== '1' ? (
              <UiStylePicker current={settings.ui_style} />
            ) : (
              localStorage.getItem(SEEN_RELEASE) !== __APP_VERSION__ && (
                <Suspense>
                  <ReleaseNotesDialog />
                </Suspense>
              )
            ))}
          <UpdateToast />
          <UploadTray />
          <Navbar />
          <Suspense>
            <Routes>
              <Route path="/" element={<Dashboard />} />
              <Route path="/explore" element={<Explore />} />
              <Route path="/discover" element={<Discover />} />
              <Route path="/boards" element={<Boards />} />
              <Route path="/boards/:id" element={<BoardView />} />
              <Route path="/library/:id" element={<LibraryView />} />
              <Route path="/duplicates" element={<Duplicates />} />
              <Route path="/trash" element={<Trash />} />
              <Route path="/characters" element={<Characters />} />
              <Route path="/characters/:id" element={<Character />} />
              <Route path="/downloader" element={<DownloaderPage />} />
              <Route path="/settings" element={<Settings />} />
            </Routes>
          </Suspense>
        </div>
      </DownloaderProvider>
    </JobsProvider>
  );
}
