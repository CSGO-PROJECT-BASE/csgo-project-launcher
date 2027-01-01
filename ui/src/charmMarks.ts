import { useEffect, useSyncExternalStore } from 'react';

import { bridge } from './bridge/bridge';
import type { CharmMark } from './bridge/types';
import type { MessageKey } from './i18n/catalog';

/**
 * Charm marks (11 Dec 2026): which items carry a charm or a sticker slab, and
 * for a slab which sticker is in it, so an item card can say so wherever the
 * item is drawn: the inventory, the loadout, the inspect window, a trade, an
 * auction, another player's backpack.
 *
 * Cards ask by the item's permanent id (dbItemId). The asks of one screenful
 * are gathered for a moment and sent together (inventory/charm-marks), and the
 * answer is kept for ten minutes, "no charm" included, so scrolling back over
 * the same items asks nothing. The Sticker studio calls forgetCharmMarks()
 * when a charm goes on or comes off, and the cards on screen ask again.
 *
 * A slab's sticker picture is resolved here too (items/images), so a page does
 * not have to know a card grew a picture it never asked for.
 */

const KEPT_MS = 10 * 60_000;
const GATHER_MS = 60;
const BATCH = 300;
const FAILED_WAIT_MS = [20_000, 60_000, 180_000];
const PICTURE_RETRY_MS = [5_000, 30_000];

interface Known {
  mark: CharmMark | null;
  at: number;
}

const known = new Map<number, Known>();
const waiting = new Set<number>();
const asking = new Set<number>();
const pictures = new Map<string, string>();
const pictureTries = new Map<string, number>();
const listeners = new Set<() => void>();
let generation = 0;
let gatherTimer: number | null = null;
let failures = 0;

function tell(): void {
  for (const listener of listeners) listener();
}

function subscribe(listener: () => void): () => void {
  listeners.add(listener);
  return () => {
    listeners.delete(listener);
  };
}

// Asks the launcher for charm pictures.
function askPictures(keys: string[]): void {
  const wanted = keys.filter((key) => key !== '' && !pictures.get(key));
  if (wanted.length === 0) return;
  for (const key of wanted) pictureTries.set(key, (pictureTries.get(key) ?? 0) + 1);
  bridge
    .invoke('items/images', { keys: wanted })
    .then((result) => {
      const empty: string[] = [];
      let changed = false;
      for (const key of wanted) {
        const url = result.images[key] ?? '';
        if (url !== '') {
          pictures.set(key, url);
          changed = true;
        } else {
          empty.push(key);
        }
      }
      if (changed) tell();
      return empty;
    })
    .catch(() => wanted)
    .then((again) => {
      // a picture the launcher did not have yet is asked for again, twice
      const byWait = new Map<number, string[]>();
      for (const key of again) {
        const wait = PICTURE_RETRY_MS[(pictureTries.get(key) ?? 1) - 1];
        if (wait === undefined) continue;
        const list = byWait.get(wait);
        if (list) list.push(key);
        else byWait.set(wait, [key]);
      }
      for (const [wait, list] of byWait) window.setTimeout(() => askPictures(list), wait);
    });
}

// Sends the waiting questions in one go.
function send(): void {
  gatherTimer = null;
  if (waiting.size === 0) return;
  const batch: number[] = [];
  for (const id of waiting) {
    batch.push(id);
    if (batch.length >= BATCH) break;
  }
  for (const id of batch) {
    waiting.delete(id);
    asking.add(id);
  }
  const asked = generation;
  bridge
    .invoke('inventory/charm-marks', { dbItemIds: batch })
    .then((result) => {
      failures = 0;
      for (const id of batch) asking.delete(id);
      // a charm changed while this was on its way: the cards have asked again
      if (asked !== generation) return;
      const now = Date.now();
      const found = new Map<number, CharmMark>();
      for (const mark of result.marks) found.set(mark.dbItemId, mark);
      for (const id of batch) known.set(id, { mark: found.get(id) ?? null, at: now });
      tell();
      askPictures(result.marks.map((mark) => mark.stickerArtKey));
    })
    .catch(() => {
      // An older host, or the host out of reach: no marks for now. Tried
      // again a few times, further apart, then left until something changes.
      for (const id of batch) asking.delete(id);
      const wait = FAILED_WAIT_MS[failures];
      failures += 1;
      if (wait === undefined) return;
      window.setTimeout(() => {
        for (const id of batch) {
          if (!known.has(id)) waiting.add(id);
        }
        schedule();
      }, wait);
    })
    .then(schedule);
}

function schedule(): void {
  if (gatherTimer !== null || waiting.size === 0) return;
  gatherTimer = window.setTimeout(send, GATHER_MS);
}

function want(id: number): void {
  const have = known.get(id);
  if (have && Date.now() - have.at < KEPT_MS) return;
  if (waiting.has(id) || asking.has(id)) return;
  waiting.add(id);
  schedule();
}

/** Forget what is known (a charm went on or came off); the cards on screen ask again. */
export function forgetCharmMarks(): void {
  known.clear();
  failures = 0;
  generation += 1;
  tell();
}

/** The charm on this item, or null when it has none (or it is not known yet). */
export function useCharmMark(dbItemId: number | undefined): CharmMark | null {
  const id = dbItemId !== undefined && dbItemId > 0 ? dbItemId : 0;
  const mark = useSyncExternalStore(subscribe, () => (id > 0 ? (known.get(id)?.mark ?? null) : null));
  const round = useSyncExternalStore(subscribe, () => generation);
  useEffect(() => {
    if (id > 0) want(id);
  }, [id, round]);
  return mark;
}

/** The picture for a mark: a CS2 charm's own, or a slab's sticker once resolved; '' until then. */
export function useCharmMarkPicture(mark: CharmMark | null): string {
  const key = mark?.stickerArtKey ?? '';
  const sticker = useSyncExternalStore(subscribe, () => (key !== '' ? (pictures.get(key) ?? '') : ''));
  if (!mark) return '';
  return mark.icon !== '' ? mark.icon : sticker;
}

/** What a mark says on hover: "Sticker Slab: Crown (Foil)", "Charm: Butane Buddy, Pattern 40000". */
export function charmMarkLabel(mark: CharmMark, t: (key: MessageKey) => string): string {
  if (mark.charmId === 2) {
    return mark.stickerName !== '' ? `${t('studio.charmSlab')}: ${mark.stickerName}` : t('studio.charmSlab');
  }
  const named = `${t('studio.charm')}: ${mark.name}`;
  return mark.hasPattern ? `${named}, ${t('itm.card.pattern').replace('{n}', String(mark.pattern))}` : named;
}
