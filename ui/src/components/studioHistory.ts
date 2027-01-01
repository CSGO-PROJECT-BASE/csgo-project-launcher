/**
 * The sticker studio's undo and redo, and what Make craft will do, as plain
 * sums the page draws (20 Dec 2026). Kept apart from the page so both can be
 * tested without a gun on screen (tools/studio_history_tests.mjs).
 */

/** What undo has to tell apart about one new sticker. */
export interface HistoryLayer {
  slot: number;
  itemId: number;
  name: string;
  onSlot: boolean;
  placement: { across: number; up: number; rotate: number; size: number };
}

/** The gun as the player had it at one moment. */
export interface Moment<L extends HistoryLayer> {
  layers: readonly L[];
  /** Slots of stickers already on the gun that are marked to be scraped off. */
  scraping: readonly number[];
  /** Standard spots, or free place. */
  standard: boolean;
}

export interface History<L extends HistoryLayer> {
  past: readonly Moment<L>[];
  now: Moment<L>;
  future: readonly Moment<L>[];
  /** Which sticker was last moved, and when: a slider pulled along is one step. */
  moving: { slot: number; at: number } | null;
}

/** Steps kept. More than anybody presses undo, and the art is shared. */
export const HISTORY_STEPS = 60;
/** Moves of one sticker closer together than this are one step. */
export const ONE_MOVE_MS = 700;

export const startHistory = <L extends HistoryLayer>(now: Moment<L>): History<L> => ({
  past: [],
  now,
  future: [],
  moving: null,
});

// True when two designs have the stickers in the same places.
const samePlace = (a: HistoryLayer, b: HistoryLayer): boolean =>
  a.placement.across === b.placement.across &&
  a.placement.up === b.placement.up &&
  a.placement.rotate === b.placement.rotate &&
  a.placement.size === b.placement.size;

/** The same sticker in the same slot, wherever it sits. */
export const sameSticker = (a: HistoryLayer, b: HistoryLayer): boolean =>
  a.slot === b.slot && a.itemId === b.itemId && a.name === b.name && a.onSlot === b.onSlot;

/** 'same', the slot of the one sticker that moved, or 'changed'. */
function difference(a: Moment<HistoryLayer>, b: Moment<HistoryLayer>): 'same' | 'changed' | number {
  if (a.layers.length !== b.layers.length || a.scraping.length !== b.scraping.length) return 'changed';
  if (a.scraping.some((slot, at) => slot !== b.scraping[at])) return 'changed';
  let moved: number | null = null;
  for (let at = 0; at < a.layers.length; at += 1) {
    const before = a.layers[at]!;
    const after = b.layers[at]!;
    if (!sameSticker(before, after)) return 'changed';
    if (samePlace(before, after)) continue;
    if (moved !== null) return 'changed';
    moved = after.slot;
  }
  return moved ?? 'same';
}

/** Adds what the gun looks like now, when it looks different. */
export function record<L extends HistoryLayer>(history: History<L>, now: Moment<L>, at: number): History<L> {
  const what = difference(history.now, now);
  // Changing only how stickers are placed is not a step of its own.
  if (what === 'same') return history.now.standard === now.standard ? history : { ...history, now };
  const moving = what === 'changed' ? null : { slot: what, at };
  const goesOn = moving && history.moving?.slot === moving.slot && at - history.moving.at < ONE_MOVE_MS;
  return {
    past: goesOn ? history.past : [...history.past, history.now].slice(-HISTORY_STEPS),
    now,
    future: [],
    moving,
  };
}

export function undo<L extends HistoryLayer>(history: History<L>): History<L> {
  const now = history.past[history.past.length - 1];
  if (!now) return history;
  return { past: history.past.slice(0, -1), now, future: [history.now, ...history.future], moving: null };
}

export function redo<L extends HistoryLayer>(history: History<L>): History<L> {
  const now = history.future[0];
  if (!now) return history;
  return { past: [...history.past, history.now], now, future: history.future.slice(1), moving: null };
}

export interface CraftSums {
  /** The player's own stickers that are used up. */
  own: number;
  /** Stickers bought from the Wallet first. */
  bought: number;
  cost: number;
  /** Stickers scraped off for good. */
  scraped: number;
  /** What the Wallet holds afterwards; null while the Wallet is not known. */
  walletAfter: number | null;
  nothing: boolean;
}

export function craftSums(
  layers: readonly { buy?: { priceCents: number } }[],
  scraped: number,
  walletCents: number | null,
): CraftSums {
  const buys = layers.filter((layer) => layer.buy !== undefined);
  const cost = buys.reduce((sum, layer) => sum + (layer.buy?.priceCents ?? 0), 0);
  return {
    own: layers.length - buys.length,
    bought: buys.length,
    cost,
    scraped,
    walletAfter: walletCents === null ? null : walletCents - cost,
    nothing: layers.length === 0 && scraped === 0,
  };
}
