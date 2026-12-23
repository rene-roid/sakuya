import { lazy, Suspense, type ComponentProps } from 'react';

const Viewer = lazy(() => import('./MediaViewer').then((m) => ({ default: m.MediaViewer })));

/** The viewer, loaded on the first open: a page of thumbnails doesn't need it to paint. */
export function MediaViewer(props: ComponentProps<typeof Viewer>) {
  return (
    <Suspense>
      <Viewer {...props} />
    </Suspense>
  );
}
