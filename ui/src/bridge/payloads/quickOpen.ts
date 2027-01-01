/**
 * Quick open.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

import type { MatchDrop } from './matches';

export type QuickOpenScope = 'all' | 'cases';

/** One container kind in a quick-open plan: "12x Chroma 3 Case". */
export interface QuickOpenKind {
  name: string;
  count: number;
}

/** One item a quick open produced -- a match drop's shape, plus the container it came from. */
export interface QuickOpenItem extends MatchDrop {
  /** The container that was opened to get it. */
  from: string;
  /** 19 Oct 2026: the insta filter quick sold it as the run ended. */
  instaSold?: boolean;
}

/**
 * 19 Oct 2026, the insta filter: what a quick open sells straight back
 * (quick sell) once the run ends. Off unless `enabled`.
 */
export interface QuickOpenInstaRules {
  enabled: boolean;
  /** The launcher's rarity words to sell ("Consumer", "Mil-Spec"...). */
  rarities: string[];
  skins: boolean;
  stickers: boolean;
  /** Only items worth at most this, in the display currency; 0 = any price. */
  maxPrice: number;
  /** 29 Dec 2026: the limit typed can't be read for sure, so nothing is sold (instaPriceLimit.ts). Page only. */
  priceUnclear?: boolean;
  keepStatTrak: boolean;
  keepSouvenir: boolean;
  /** Never sell a skin with a float under this; 0 = off. */
  keepFloatUnder: number;
  /** Stop once the quick sell rate falls below this percent; 0 = off. */
  minRatePercent: number;
}

/** What the insta filter did (progress while selling, then the finished run). */
export interface QuickOpenInstaResult {
  selling: boolean;
  /** Items the rules matched. */
  matched: number;
  sold: number;
  /** Matched but not sold: locked meanwhile, refused by the host, or after a stop. */
  kept: number;
  payoutCents: number;
  payout: string;
  /** What the sold items are worth on the price sheet. */
  valueCents: number;
  value: string;
  freshnessPermille: number | null;
  rateFloorHit: boolean;
  /** Why it stopped early; empty when it did not. */
  note: string;
}

export interface QuickOpenFailure {
  name: string;
  reason: string;
}

/**
 * The answer to inventory/quick-open. A dry run carries the plan (`count`,
 * `kinds`, `skipped`); a real run adds what happened (`items`, `failures`).
 */
export interface QuickOpenResult {
  message: string;
  scope: QuickOpenScope;
  /** Containers the plan covers (dry run) or covered (real run). */
  count: number;
  kinds: QuickOpenKind[];
  /** Containers left alone, and why: the padlock, a trade lock, no host row yet. */
  /** overLimit (8 Nov 2026): containers held back by the 5,000-per-run limit; absent from older launchers. */
  skipped: { locked: number; tradeLocked: number; unbacked: number; overLimit?: number };
  /** Real run only. */
  opened?: number;
  failed?: number;
  skippedRefused?: number;
  /** The run stopped early (refusals in a row). */
  stopped?: boolean;
  items?: QuickOpenItem[];
  failures?: QuickOpenFailure[];
  /** The haul's value, formatted; null unless every item was priced. */
  totalCents?: number | null;
  total?: string | null;
  /** Unix seconds, launcher clock; on a finished run's result. */
  finishedAt?: number;
  /** A run is going (any answer). */
  running?: boolean;
  /** This answer started one (real run). */
  started?: boolean;
  /** `status: true` only: the last finished run, or null. */
  last?: QuickOpenResult | null;
  /** 18 Oct 2026: what the plan's containers are worth (dry run and start). */
  casesValueCents?: number;
  casesValue?: string;
  casesUnpriced?: number;
  /** 18 Oct 2026, finished run: what the opened containers were worth, what came out, and the ROI on the priced part. */
  spentCents?: number;
  spent?: string;
  valueCents?: number;
  value?: string;
  roiPercent?: number | null;
  unpricedCases?: number;
  unpricedItems?: number;
  /** The dearest pulls, best first (up to 10). */
  top?: QuickOpenItem[];
  /** 19 Oct 2026: the insta filter's sale; null/absent when it was off. */
  insta?: QuickOpenInstaResult | null;
}

/** 18 Oct 2026: inventory.quick-open.progress, with the live screen's running totals. */
export interface QuickOpenProgress {
  done: number;
  total: number;
  opened: number;
  name: string;
  spentCents?: number;
  spent?: string;
  valueCents?: number;
  value?: string;
  roiPercent?: number | null;
  unpricedCases?: number;
  unpricedItems?: number;
  top?: QuickOpenItem[];
  /** Only on the events sent while the insta filter sells. */
  insta?: QuickOpenInstaResult;
}

// --- trade-up contracts (8 Oct 2026) ----------------------------------------
