import React from 'react';
import ReactDOM from 'react-dom/client';
import { BrowserRouter } from 'react-router-dom';
import { MutationCache, QueryClient, QueryClientProvider } from '@tanstack/react-query';
import type { AuthStatus } from '@sakuya/shared';
import { App } from './App';
import { Toaster, toastError } from './components/Toast';
import { setUnauthorizedHandler } from './lib/api';
import { applyUiStyle, storedUiStyle } from './hooks/useUiStyle';
import './index.css';

const CHUNK_RELOAD = 'sakuya:chunk-reload';

applyUiStyle(storedUiStyle());

const queryClient = new QueryClient({
  defaultOptions: {
    queries: {
      retry: 1,
      refetchOnWindowFocus: false,
    },
  },
  // Every failed mutation toasts its message, unless it brings its own onError.
  mutationCache: new MutationCache({
    onError: (err, _vars, _ctx, mutation) => {
      if (!mutation.options.onError) toastError(err);
    },
  }),
});

setUnauthorizedHandler(() => {
  queryClient.setQueryData<AuthStatus>(['auth-status'], (old) => (old ? { ...old, unlocked: false } : old));
});

// An update replaces the hashed page chunks, so a tab opened before it asks for one that is gone.
// Reloading picks up the new build; at most once a minute, so a chunk that stays missing can't loop.
window.addEventListener('vite:preloadError', () => {
  const last = Number(sessionStorage.getItem(CHUNK_RELOAD));
  if (Date.now() - last < 60_000) return;
  sessionStorage.setItem(CHUNK_RELOAD, String(Date.now()));
  window.location.reload();
});

ReactDOM.createRoot(document.getElementById('root')!).render(
  <React.StrictMode>
    <QueryClientProvider client={queryClient}>
      {/* As a transition, the page you are leaving stays up until the next one's chunk is in. */}
      <BrowserRouter future={{ v7_startTransition: true }}>
        <App />
        <Toaster />
      </BrowserRouter>
    </QueryClientProvider>
  </React.StrictMode>,
);
