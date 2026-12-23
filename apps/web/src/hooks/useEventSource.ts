import { useEffect, useRef } from 'react';

const RETRY_MS = 5_000;

/**
 * Subscribes to a server-sent event stream while the tab is visible; each message arrives JSON-parsed.
 *
 * A browser opens at most six HTTP/1.1 connections to one server, shared by all of its tabs, and a
 * stream holds one for as long as it is open. A hidden tab gives its own back, or a handful of open
 * tabs would leave none for loading pages. Every connect starts with a snapshot to catch up from.
 */
// eslint-disable-next-line @typescript-eslint/no-explicit-any -- the streams carry a different shape per message type
export function useEventSource(url: string, onMessage: (data: any) => void) {
  const handler = useRef(onMessage);
  handler.current = onMessage;

  useEffect(() => {
    let source: EventSource | undefined;
    let retry: ReturnType<typeof setTimeout> | undefined;
    const close = () => {
      clearTimeout(retry);
      source?.close();
      source = undefined;
    };
    const connect = () => {
      close();
      if (document.hidden) return;
      const opened = (source = new EventSource(url));
      opened.onmessage = (event) => handler.current(JSON.parse(event.data));
      opened.onerror = () => {
        // The browser retries a dropped connection itself, but gives up for good on an error page,
        // which is what a proxy sends while the server restarts.
        if (opened.readyState === EventSource.CLOSED) retry = setTimeout(connect, RETRY_MS);
      };
    };
    connect();
    document.addEventListener('visibilitychange', connect);
    return () => {
      document.removeEventListener('visibilitychange', connect);
      close();
    };
  }, [url]);
}
