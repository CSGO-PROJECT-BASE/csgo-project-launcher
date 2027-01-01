import { useCallback, useEffect, useRef, useState } from 'react';

import { bridge } from '../bridge/bridge';

/**
 * Artwork for the items currently on screen, keyed by the opaque `artKey` the
 * launcher attached to each one.
 *
 * Resolution is expensive and native -- the first call downloads a
 * multi-megabyte item sheet -- so this asks only for what is visible, once per
 * DISTINCT item. Keying by artKey rather than by item id also means two
 * identical skins resolve once between them.
 *
 * 18 Oct 2026: "once" is no longer "once and never again". An item the
 * launcher answered with no picture is asked about again after a while (the
 * sheet may not have downloaded yet, or the launcher may not have known the
 * key yet), and a batch that failed outright is retried a few seconds later.
 * A few tries each, then it is left to its plate -- an item the sheet really
 * has no picture for costs three cheap answers, not a loop.
 *
 * The `requested` set is a ref rather than state on purpose: adding to it must
 * not re-render, or asking for a screenful would schedule a render per item.
 */
const EMPTY_RETRY_MS = [5_000, 30_000, 120_000];
const FAILED_RETRY_MS = 4_000;
const MAX_TRIES = EMPTY_RETRY_MS.length + 1;

export function useItemImages(): {
  images: Map<string, string>;
  request: (keys: string[]) => void;
} {
  const [images, setImages] = useState<Map<string, string>>(new Map());
  const requested = useRef<Set<string>>(new Set());
  const tries = useRef<Map<string, number>>(new Map());
  const inFlight = useRef(false);
  const queue = useRef<string[]>([]);
  const timers = useRef<Set<number>>(new Set());
  const alive = useRef(true);

  const later = useCallback((ms: number, run: () => void) => {
    const timer = window.setTimeout(() => {
      timers.current.delete(timer);
      if (alive.current) run();
    }, ms);
    timers.current.add(timer);
  }, []);

  const drain = useCallback(() => {
    if (inFlight.current || queue.current.length === 0) return;
    // One request at a time. The native side resolves these on a single
    // background worker, so overlapping calls would only queue behind each
    // other while making the page think more was happening.
    const batch = queue.current.splice(0, 60);
    for (const key of batch) tries.current.set(key, (tries.current.get(key) ?? 0) + 1);
    inFlight.current = true;
    // Ask again for these keys: they leave `requested` and go back in the queue.
    const retry = (keys: string[]) => {
      const again = keys.filter((key) => (tries.current.get(key) ?? 0) < MAX_TRIES);
      if (again.length === 0) return;
      for (const key of again) queue.current.push(key);
      drainRef.current();
    };
    bridge
      .invoke('items/images', { keys: batch })
      .then((result) => {
        const empty: string[] = [];
        setImages((previous) => {
          const next = new Map(previous);
          for (const [key, url] of Object.entries(result.images)) {
            // A picture never goes back to empty because a later try found none.
            if (url !== '' || !next.get(key)) next.set(key, url);
          }
          return next;
        });
        for (const key of batch) {
          if (!result.images[key]) empty.push(key);
        }
        if (empty.length > 0) {
          // Grouped by how many times they have been asked, so each waits its
          // own step of the back-off.
          const byTry = new Map<number, string[]>();
          for (const key of empty) {
            const n = tries.current.get(key) ?? 1;
            if (n >= MAX_TRIES) continue;
            byTry.set(n, [...(byTry.get(n) ?? []), key]);
          }
          for (const [n, keys] of byTry) later(EMPTY_RETRY_MS[n - 1] ?? EMPTY_RETRY_MS[EMPTY_RETRY_MS.length - 1]!, () => retry(keys));
        }
      })
      .catch(() => {
        later(FAILED_RETRY_MS, () => retry(batch));
      })
      .finally(() => {
        inFlight.current = false;
        drainRef.current();
      });
  }, [later]);
  const drainRef = useRef(drain);
  drainRef.current = drain;

  const request = useCallback(
    (keys: string[]) => {
      let added = false;
      for (const key of keys) {
        if (!key || requested.current.has(key)) continue;
        requested.current.add(key);
        queue.current.push(key);
        added = true;
      }
      if (added) drain();
    },
    [drain],
  );

  useEffect(() => {
    alive.current = true;
    const pending = timers.current;
    return () => {
      alive.current = false;
      queue.current = [];
      for (const timer of pending) window.clearTimeout(timer);
      pending.clear();
    };
  }, []);

  return { images, request };
}
