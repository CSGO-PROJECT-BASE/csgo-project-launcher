import { useEffect, useSyncExternalStore } from 'react';

import { bridge } from './bridge/bridge';

/**
 * 5 Oct 2026: the colour of a player's name.
 *
 * Staff are green, Supporter+ members gold and Supporter members blue -- the
 * same blue and gold the two memberships have on the website's Shop. The host
 * says who is what (players/flair); this file only asks, remembers and hands
 * the answer to whatever draws a name.
 *
 * Asked the way avatars are: only for names on screen, many at once, and once
 * per player. Every name that appears in the same moment goes in one request,
 * and an answer is kept for ten minutes, so a page of forty names costs one
 * round trip rather than forty. One store for the whole app (not one per
 * component) because PlayerLink is drawn hundreds of times.
 *
 * A launcher or host from before this simply never answers, and every name
 * stays the plain colour it always was.
 */
export interface Flair {
  /** 'donator' is shown as Supporter and 'supporter' as Supporter+ (the website's ids). */
  role: 'player' | 'donator' | 'supporter';
  staff: boolean;
}

const KEEP_MS = 10 * 60 * 1000;
const RETRY_MS = 60 * 1000;
const BATCH = 64;

interface Known {
  flair: Flair | null;
  until: number;
}

const known = new Map<string, Known>();
const listeners = new Map<string, Set<() => void>>();
const waiting = new Set<string>();
let timer: ReturnType<typeof setTimeout> | null = null;
let inFlight = false;

function tell(steamId: string) {
  listeners.get(steamId)?.forEach((listener) => listener());
}

// Asks for the names that are waiting, in one go.
function drain() {
  timer = null;
  if (inFlight || waiting.size === 0) return;
  const batch = Array.from(waiting).slice(0, BATCH);
  for (const steamId of batch) waiting.delete(steamId);
  inFlight = true;
  bridge
    .invoke('players/flair', { steamIds: batch })
    .then((result) => {
      const now = Date.now();
      const answered = new Set<string>();
      for (const player of result.players ?? []) {
        const role = player.role === 'donator' || player.role === 'supporter' ? player.role : 'player';
        known.set(player.steamId, { flair: { role, staff: player.staff === true }, until: now + KEEP_MS });
        answered.add(player.steamId);
      }
      // Asked about but not answered (an older host): plain, and not asked
      // again for a minute.
      for (const steamId of batch) {
        if (!answered.has(steamId)) known.set(steamId, { flair: null, until: now + RETRY_MS });
        tell(steamId);
      }
    })
    .catch(() => {
      const until = Date.now() + RETRY_MS;
      for (const steamId of batch) known.set(steamId, { flair: null, until });
    })
    .finally(() => {
      inFlight = false;
      if (waiting.size > 0 && timer === null) timer = setTimeout(drain, 0);
    });
}

function want(steamId: string) {
  const have = known.get(steamId);
  if (have && have.until > Date.now()) return;
  if (waiting.has(steamId)) return;
  // Held until the answer or the failure lands, so a re-render in between
  // does not queue the same player twice.
  known.set(steamId, { flair: have?.flair ?? null, until: Date.now() + RETRY_MS });
  waiting.add(steamId);
  if (timer === null) timer = setTimeout(drain, 40);
}

/** What to show for this player, or null while unknown (and for an empty id). */
export function useFlair(steamId: string | undefined): Flair | null {
  const id = steamId && /^\d{1,20}$/.test(steamId) ? steamId : '';
  useEffect(() => {
    if (id) want(id);
  }, [id]);
  return useSyncExternalStore(
    (listener) => {
      if (!id) return () => undefined;
      let set = listeners.get(id);
      if (!set) {
        set = new Set();
        listeners.set(id, set);
      }
      set.add(listener);
      return () => {
        set.delete(listener);
        if (set.size === 0) listeners.delete(id);
      };
    },
    () => (id ? known.get(id)?.flair ?? null : null),
  );
}

/** The class that colours a name. Staff wins over a membership. */
export function flairNameClass(flair: Flair | null): string {
  if (!flair) return '';
  if (flair.staff) return 'flair-name--staff';
  if (flair.role === 'supporter') return 'flair-name--plus';
  if (flair.role === 'donator') return 'flair-name--supporter';
  return '';
}

/** The membership's name as players see it, or '' for none. Never translated: it is a product name. */
export function flairMembership(flair: Flair | null): string {
  if (flair?.role === 'supporter') return 'Supporter+';
  if (flair?.role === 'donator') return 'Supporter';
  return '';
}
