// Rank tiers for the players on screen.

import { createContext, useCallback, useContext, useEffect, useRef, useState } from 'react';

import { bridge } from './bridge/bridge';

export interface PlayerRank {
  skillRating: number;
  rankTier: string;
}

interface RankSource {
  ranks: Map<string, PlayerRank>;
  request: (steamIds: readonly string[]) => void;
}

/**
 * Rank tiers for the players currently on screen.
 *
 * A deliberate twin of `useAvatars`/`AvatarContext`, because it is the same
 * problem: a player appears in the party rail, the friends list and a trade at
 * once, and the answer for them is a network round trip to the Elo host.
 * Resolving per component would be one request per appearance, per render, per
 * poll -- and the party rail re-reads itself every time the coordinator's
 * poll moves.
 *
 * ASKED ONCE PER PLAYER, EVER (per session). `requested` is a ref, not state,
 * for the same reason it is in useAvatars: adding to it must not schedule a
 * render, or asking about a five-person party would schedule five.
 *
 * A player who comes back absent STAYS absent. That covers two real cases --
 * the service does not know them, and they are still in placements, where the
 * service withholds the rating on purpose -- and in both the right answer is
 * to show no rank rather than to keep asking.
 */
export const RankContext = createContext<RankSource>({
  ranks: new Map(),
  request: () => {},
});

// Asks for ranks, a few players at a time.
export function useRankSource(): RankSource {
  const [ranks, setRanks] = useState<Map<string, PlayerRank>>(new Map());
  const requested = useRef<Set<string>>(new Set());
  const queue = useRef<string[]>([]);
  const inFlight = useRef(false);

  const drain = useCallback(() => {
    if (inFlight.current || queue.current.length === 0) return;
    // Five is what the launcher accepts, because five is a party. A longer
    // list drains as several calls rather than being silently truncated.
    const batch = queue.current.splice(0, 5);
    inFlight.current = true;
    bridge
      .invoke('elo/ratings', { steamIds: batch })
      .then((result) => {
        const entries = Object.entries(result.ratings);
        if (entries.length === 0) return;
        setRanks((previous) => {
          const next = new Map(previous);
          for (const [steamId, rank] of entries) next.set(steamId, rank);
          return next;
        });
      })
      .catch(() => {
        // Not retried. The ids stay in `requested`, so rows keep showing no
        // rank rather than hammering a service that just failed.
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

  return { ranks, request };
}

/** Reads one player's rank, asking for it if this is the first sighting. */
export function usePlayerRank(steamId: string): PlayerRank | undefined {
  const { ranks, request } = useContext(RankContext);
  useEffect(() => {
    if (steamId) request([steamId]);
  }, [steamId, request]);
  return steamId ? ranks.get(steamId) : undefined;
}
