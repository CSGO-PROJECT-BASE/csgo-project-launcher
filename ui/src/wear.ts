/**
 * The wear buckets, mirrored from the launcher.
 *
 * THIS IS A MIRROR OF wear_name_for_float IN src/inventory_pricing.cpp
 * (Factory New < 0.07, Minimal Wear < 0.15, Field-Tested < 0.38, Well-Worn
 * < 0.45, else Battle-Scarred), and it exists for one job: turning the
 * buckets a player TICKS on the Looking-for board into the float bounds the
 * host stores and matches on. Every wear the launcher can name arrives named
 * (a card's `wear` string); do not reach for this to re-derive one of those.
 */

import type { MessageKey } from './i18n/catalog';

export interface WearBucket {
  id: 'FN' | 'MW' | 'FT' | 'WW' | 'BS';
  label: string;
  /** The translated name, for pages that draw the bucket for a player. */
  labelKey: MessageKey;
  short: string;
  /** Inclusive lower bound, exclusive upper bound -- except BS, which runs to 1 inclusive. */
  min: number;
  max: number;
}

export const WEAR_BUCKETS: readonly WearBucket[] = [
  { id: 'FN', label: 'Factory New', labelKey: 'itm.wear.fn', short: 'FN', min: 0, max: 0.07 },
  { id: 'MW', label: 'Minimal Wear', labelKey: 'itm.wear.mw', short: 'MW', min: 0.07, max: 0.15 },
  { id: 'FT', label: 'Field-Tested', labelKey: 'itm.wear.ft', short: 'FT', min: 0.15, max: 0.38 },
  { id: 'WW', label: 'Well-Worn', labelKey: 'itm.wear.ww', short: 'WW', min: 0.38, max: 0.45 },
  { id: 'BS', label: 'Battle-Scarred', labelKey: 'itm.wear.bs', short: 'BS', min: 0.45, max: 1 },
];

/**
 * The float range a set of ticked buckets means, or null when the set is not
 * one contiguous run (FN + BS with nothing between). The host stores ONE range
 * per entry; a gap would need two entries, and refusing it with a sentence is
 * the smaller change than splitting it quietly.
 *
 * All five ticked (or none) is "any wear": 0..1.
 */
export function wearRange(ticked: ReadonlySet<WearBucket['id']>): { min: number; max: number } | null {
  if (ticked.size === 0 || ticked.size === WEAR_BUCKETS.length) return { min: 0, max: 1 };
  const indexes = WEAR_BUCKETS.map((bucket, index) => (ticked.has(bucket.id) ? index : -1)).filter(
    (index) => index >= 0,
  );
  const first = indexes[0];
  const last = indexes[indexes.length - 1];
  if (first === undefined || last === undefined) return { min: 0, max: 1 };
  if (last - first + 1 !== indexes.length) return null;
  const firstBucket = WEAR_BUCKETS[first];
  const lastBucket = WEAR_BUCKETS[last];
  if (firstBucket === undefined || lastBucket === undefined) return { min: 0, max: 1 };
  // The upper bound of the last bucket is exclusive in the launcher's rule,
  // so it is nudged down by the smallest step a stored float distinguishes;
  // BS keeps 1 because a float of exactly 1 is still Battle-Scarred.
  const max = last === WEAR_BUCKETS.length - 1 ? 1 : lastBucket.max - 1e-9;
  return { min: firstBucket.min, max };
}

/** The buckets a stored range covers, for drawing an entry back. */
export function wearLabelFor(min: number, max: number): string {
  if (min <= 0 && max >= 1) return 'Any wear';
  const covered = WEAR_BUCKETS.filter((bucket) => bucket.min >= min - 1e-9 && bucket.min < max);
  if (covered.length === 0) return 'Any wear';
  return covered.map((bucket) => bucket.short).join(' · ');
}

/** wearLabelFor, translated: "Any wear" comes from the catalogue. */
export function wearLabelForT(min: number, max: number, t: (key: MessageKey) => string): string {
  const label = wearLabelFor(min, max);
  return label === 'Any wear' ? t('itm.wear.any') : label;
}

/**
 * The catalogue key for a wear name the launcher sent ("Field-Tested"), or
 * null for a word this table does not know -- the caller then shows it as sent.
 */
export function wearNameKey(name: string): MessageKey | null {
  return WEAR_BUCKETS.find((bucket) => bucket.label === name)?.labelKey ?? null;
}

/**
 * The wear buckets a stored range covers, by their full translated names
 * ("Factory New, Minimal Wear"), for showing a Looking-for entry to a player
 * (8 Oct 2026). wearLabelFor's "FN · MW" is shorthand most players do not read.
 */
export function wearNamesForT(min: number, max: number, t: (key: MessageKey) => string): string {
  if (min <= 0 && max >= 1) return t('itm.wear.any');
  const covered = WEAR_BUCKETS.filter((bucket) => bucket.min >= min - 1e-9 && bucket.min < max);
  if (covered.length === 0) return t('itm.wear.any');
  return covered.map((bucket) => t(bucket.labelKey)).join(', ');
}

/**
 * A float as it should be read: up to ten decimal places, which is the stored
 * value's real precision, but without padding zeros (8 Oct 2026). toFixed(10)
 * alone printed 0.0089 as "0.0089000000", which looks like more precision
 * than there is. Not Number(...) round-tripped either: that writes a very
 * small float as "1e-7".
 */
export function formatFloat(value: number): string {
  const fixed = value.toFixed(10);
  return fixed.includes('.') ? fixed.replace(/0+$/, '').replace(/\.$/, '') : fixed;
}
