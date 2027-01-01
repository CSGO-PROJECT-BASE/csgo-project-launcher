import { createElement } from 'react';
import type { ComponentType, ReactElement } from 'react';

/**
 * A page whose script is fetched the first time it is needed, not at start-up.
 *
 * Like React.lazy, with one difference that matters here: once the script has
 * arrived, the page draws straight away, in the same frame as the click. With
 * React.lazy every page would still wait one extra beat the first time it is
 * shown, even when its script was fetched long before. App.tsx fetches every
 * page's script quietly in the background after the first screen is up, so by
 * the time a player clicks, the page is normally already here.
 *
 * Before it has arrived the page "suspends": the nearest <Suspense> shows its
 * fallback for the few milliseconds the launcher's own folder takes to answer.
 * If the fetch fails, the next draw throws the error to the page's error
 * boundary, which shows its usual message and Try again -- and Try again
 * fetches afresh.
 */
export interface LazyPage<P> {
  (props: P): ReactElement;
  /** Starts fetching the page's script. Safe to call any number of times. */
  preload: () => Promise<void>;
}

// Loads a page only when it is first opened, and tries again when that failed.
export function lazyPage<P extends object>(load: () => Promise<ComponentType<P>>): LazyPage<P> {
  let loaded: ComponentType<P> | null = null;
  let pending: Promise<void> | null = null;
  let failure: { error: unknown } | null = null;

  const preload = (): Promise<void> => {
    if (loaded) return Promise.resolve();
    if (!pending) {
      pending = load().then(
        (component) => {
          loaded = component;
        },
        (error: unknown) => {
          failure = { error };
          pending = null;
        },
      );
    }
    return pending;
  };

  function Page(props: P): ReactElement {
    if (loaded) return createElement(loaded, props);
    if (failure) {
      const { error } = failure;
      // Cleared on the next tick, not now. React draws a failed page a
      // second time straight away before giving up; that second draw must
      // see the same failure, or it starts a new fetch, which fails, and the
      // two chase each other thousands of times with a blank page area.
      // Once cleared, the error boundary's Try again fetches afresh.
      setTimeout(() => {
        failure = null;
      }, 0);
      throw error;
    }
    throw preload();
  }

  return Object.assign(Page, { preload });
}

/**
 * Runs `work` for each page in turn, each when the window is otherwise idle,
 * so fetching the pages in the background never competes with what the player
 * is doing. Returns a function that stops whatever has not started yet.
 */
export function preloadWhenIdle(pages: readonly { preload: () => Promise<void> }[]): () => void {
  let stopped = false;
  let handle: number | null = null;
  const idle = (callback: () => void): number =>
    typeof window.requestIdleCallback === 'function'
      ? window.requestIdleCallback(callback, { timeout: 3000 })
      : window.setTimeout(callback, 200);
  const cancel = (id: number) => {
    if (typeof window.cancelIdleCallback === 'function') window.cancelIdleCallback(id);
    else window.clearTimeout(id);
  };
  const next = (index: number) => {
    if (stopped || index >= pages.length) return;
    handle = idle(() => {
      handle = null;
      if (stopped) return;
      const page = pages[index];
      if (!page) return;
      void page.preload().finally(() => next(index + 1));
    });
  };
  next(0);
  return () => {
    stopped = true;
    if (handle !== null) cancel(handle);
  };
}
