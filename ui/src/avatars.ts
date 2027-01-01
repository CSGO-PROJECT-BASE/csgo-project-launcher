import { useCallback, useEffect, useRef, useState } from 'react';

import { bridge } from './bridge/bridge';

/**
 * Steam avatar URLs for the players currently on screen.
 *
 * Shaped like useItemImages, and for the same reasons: ask only for what is
 * visible, ask once per distinct id, and never re-ask. Resolution is a network
 * round trip to Steam -- one batched request when the launcher has a Web API
 * key, one request PER PLAYER when it does not -- so a hook that asked on every
 * render would be a hook that hammered Steam.
 *
 * A player with no public avatar comes back absent, and stays absent. The
 * launcher remembers that answer too, so scrolling past a private profile does
 * not re-ask for it every time.
 *
 * `requested` is a ref rather than state on purpose: adding to it must not
 * re-render, or asking for a screenful would schedule a render per player.
 */
export function useAvatars(): {
  avatars: Map<string, string>;
  request: (steamIds: readonly string[]) => void;
} {
  const [avatars, setAvatars] = useState<Map<string, string>>(new Map());
  const requested = useRef<Set<string>>(new Set());
  const queue = useRef<string[]>([]);
  const inFlight = useRef(false);

  const drain = useCallback(() => {
    if (inFlight.current || queue.current.length === 0) return;
    // Steam caps a batch at 100 and the launcher enforces it too; sending more
    // would silently lose the tail.
    const batch = queue.current.splice(0, 100);
    inFlight.current = true;
    bridge
      .invoke('players/avatars', { steamIds: batch })
      .then((result) => {
        const entries = Object.entries(result.avatars);
        if (entries.length === 0) return;
        setAvatars((previous) => {
          const next = new Map(previous);
          for (const [steamId, url] of entries) next.set(steamId, url);
          return next;
        });
      })
      .catch(() => {
        // Not retried: the ids stay in `requested`, so the rows keep their
        // monograms rather than hammering a resolver that just failed.
      })
      .finally(() => {
        inFlight.current = false;
        drain();
      });
  }, []);

  const request = useCallback(
    (steamIds: readonly string[]) => {
      let added = false;
      for (const steamId of steamIds) {
        if (!steamId || steamId === '0' || requested.current.has(steamId)) continue;
        requested.current.add(steamId);
        queue.current.push(steamId);
        added = true;
      }
      if (added) drain();
    },
    [drain],
  );

  useEffect(() => {
    return () => {
      queue.current = [];
    };
  }, []);

  return { avatars, request };
}
