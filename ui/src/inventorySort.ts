import type { MessageKey } from './i18n/catalog';
import { RARITY_ORDER } from './pages/itemFilters';

/**
 * Sorting for the Inventory grid and the trade-up picker (16 Dec 2026).
 *
 * WHAT to sort by and WHICH WAY are two separate choices now: a "Sort by"
 * picker (value, float, name, stickers...) and a direction button beside it
 * (high to low / low to high, A to Z / Z to A, newest / oldest first). Both
 * lists sort here, in the page, from the rows the launcher already sent, so
 * flipping the direction is instant and never waits on a round trip.
 *
 * The Inventory still asks the launcher for its "Most recent" order (the
 * game's own order, see ClientState::sorted_inventory) and that order is
 * what "Date added" uses here.
 *
 * Items with nothing to sort on (no price yet, no float, not StatTrak) always
 * go to the bottom, whichever way the list runs: flipping to "low to high"
 * should not fill the top of the grid with cases that have no float.
 */

export type SortField = 'recent' | 'name' | 'value' | 'float' | 'rarity' | 'stickers' | 'collection' | 'kills';
export type SortDir = 'asc' | 'desc';

export interface SortChoice {
  by: SortField;
  dir: SortDir;
}

/** What each row is sorted on, worked out once per sort, not per comparison. */
export interface SortKeys {
  id: number;
  name: string;
  /** Higher is newer. */
  recent: number;
  value: number | null;
  float: number | null;
  /** Higher is rarer. */
  rarity: number;
  stickers: number;
  collection: string;
  kills: number | null;
}

export const SORT_LABELS: Record<SortField, MessageKey> = {
  recent: 'itm.sort.added',
  name: 'itm.sort.name',
  value: 'itm.sort.value',
  float: 'itm.sort.float',
  rarity: 'itm.sort.rarity',
  stickers: 'itm.sort.stickers',
  collection: 'itm.sort.collection',
  kills: 'itm.sort.kills',
};

/** The way each field runs when it is first picked: the one most people want. */
export const NATURAL_DIR: Record<SortField, SortDir> = {
  recent: 'desc',
  name: 'asc',
  value: 'desc',
  float: 'asc',
  rarity: 'desc',
  stickers: 'desc',
  collection: 'asc',
  kills: 'desc',
};

/** The words on the direction button for a field and a direction. */
export function directionLabel(by: SortField, dir: SortDir): MessageKey {
  switch (by) {
    case 'recent':
      return dir === 'desc' ? 'itm.sort.dir.newest' : 'itm.sort.dir.oldest';
    case 'name':
    case 'collection':
      return dir === 'asc' ? 'itm.sort.dir.az' : 'itm.sort.dir.za';
    case 'rarity':
      return dir === 'desc' ? 'itm.sort.dir.rarest' : 'itm.sort.dir.commonest';
    default:
      return dir === 'desc' ? 'itm.sort.dir.highLow' : 'itm.sort.dir.lowHigh';
  }
}

/** A name as a player alphabetises it: no star, StatTrak or Souvenir in front. */
export function sortName(name: string): string {
  return name
    .replace(/^★\s*/u, '')
    .replace(/^StatTrak™\s*/iu, '')
    .replace(/^Souvenir\s+/iu, '')
    .trim();
}

export function rarityRank(rarity: string): number {
  return RARITY_ORDER.indexOf(rarity);
}

const collator = new Intl.Collator(undefined, { numeric: true, sensitivity: 'base' });

function compareNullable(a: number | null, b: number | null, dir: SortDir): number {
  if (a === null && b === null) return 0;
  if (a === null) return 1; // nothing to sort on: last, either way
  if (b === null) return -1;
  if (a === b) return 0;
  return dir === 'asc' ? a - b : b - a;
}

// Puts two items in the chosen order.
function compareKeys(a: SortKeys, b: SortKeys, choice: SortChoice): number {
  const flip = choice.dir === 'asc' ? 1 : -1;
  switch (choice.by) {
    case 'recent':
      return (a.recent - b.recent) * flip;
    case 'name':
      return collator.compare(a.name, b.name) * flip;
    case 'collection': {
      // Items with no collection (cases, keys) go last either way.
      if (!a.collection !== !b.collection) return a.collection ? -1 : 1;
      return collator.compare(a.collection, b.collection) * flip;
    }
    case 'rarity':
      return (a.rarity - b.rarity) * flip;
    case 'stickers':
      return (a.stickers - b.stickers) * flip;
    case 'value':
      return compareNullable(a.value, b.value, choice.dir);
    case 'float':
      return compareNullable(a.float, b.float, choice.dir);
    case 'kills':
      return compareNullable(a.kills, b.kills, choice.dir);
    default:
      return 0;
  }
}

/**
 * The rows in the chosen order. `lead` (optional) puts some rows first
 * whatever the order -- the trade-up picker keeps pickable cards on top.
 * Ties fall back to name A to Z, then newest, then id, so the order never
 * shuffles between two reads of the same list.
 */
export function sortRows<T>(
  rows: readonly T[],
  choice: SortChoice,
  keysOf: (row: T, index: number) => SortKeys,
  lead?: (row: T) => number,
): T[] {
  const keyed = rows.map((row, index) => ({ row, keys: keysOf(row, index), lead: lead ? lead(row) : 0 }));
  keyed.sort((a, b) => {
    if (a.lead !== b.lead) return a.lead - b.lead;
    const order = compareKeys(a.keys, b.keys, choice);
    if (order !== 0) return order;
    const byName = collator.compare(a.keys.name, b.keys.name);
    if (byName !== 0) return byName;
    if (a.keys.recent !== b.keys.recent) return b.keys.recent - a.keys.recent;
    return a.keys.id - b.keys.id;
  });
  return keyed.map((entry) => entry.row);
}

export function readSortChoice(storageKey: string, fields: readonly SortField[], fallback: SortChoice): SortChoice {
  try {
    const raw = window.localStorage.getItem(storageKey);
    if (!raw) return fallback;
    const parsed = JSON.parse(raw) as Partial<SortChoice>;
    if (parsed.by && fields.includes(parsed.by) && (parsed.dir === 'asc' || parsed.dir === 'desc')) {
      return { by: parsed.by, dir: parsed.dir };
    }
  } catch {
    // storage blocked or an old value: start from the default
  }
  return fallback;
}

export function storeSortChoice(storageKey: string, choice: SortChoice): void {
  try {
    window.localStorage.setItem(storageKey, JSON.stringify(choice));
  } catch {
    // storage blocked: the order just is not remembered
  }
}
