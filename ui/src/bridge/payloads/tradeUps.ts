/**
 * Trade-up contracts.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

import type { QuickOpenFailure, QuickOpenItem } from './quickOpen';
import type { AppliedSticker } from './stickers';

export type TradeUpMode = 'standard' | 'red';

/** Why an item cannot go into a contract. Empty when it can. */
export type TradeUpReason =
  | ''
  | 'knife'
  | 'souvenir'
  | 'unknown'
  | 'covert'
  | 'notCovert'
  | 'noCollection'
  | 'stored'
  | 'locked'
  | 'tradeLocked'
  | 'unbacked'
  | 'noOutcome';

export interface TradeUpCandidate {
  id: number;
  dbItemId: number;
  name: string;
  artKey: string;
  /** The GAME's rarity for this painted item (the host's word), e.g. "Mil-Spec". */
  rarity: string;
  /** 1 Consumer .. 6 Covert; 0 unknown. */
  rarityValue: number;
  statTrak: boolean;
  souvenir: boolean;
  floatValue: number;
  wear: string;
  /** The schema's collection key ("set_community_2") and the catalog's name for it. */
  collection: string;
  collectionName: string;
  priceCents: number | null;
  price: string | null;
  eligible: boolean;
  reason: TradeUpReason;
  /** Its collection has nothing a tier up (also the reason 'noOutcome'): never an input here. */
  noOutcome: boolean;
  /**
   * 12 Oct 2026: what the inventory card shows, so the picker says what a
   * skin is before it goes in. Optional: an older launcher does not send them.
   */
  /** Teams this skin is equipped for right now; empty when it is not. */
  equipped?: ('T' | 'CT')[];
  statTrakKills?: number;
  nameTag?: string;
  pattern?: number;
  /** Pattern tier for that one skin, 1 = best; 0 for everything else. */
  patternTier?: number;
  /** What the special version is called, for the badge's hover text. */
  patternLabel?: string;
  stickers?: AppliedSticker[];
  /**
   * The launcher's verdict on the float: 'best' = within the lowest 1% this
   * skin can roll, 'low' = low for its wear name, '' = neither.
   */
  floatNote?: FloatNote;
}

/** See TradeUpCandidate.floatNote. */
export type FloatNote = 'best' | 'low' | '';

export interface TradeUpEligible {
  signedIn: boolean;
  mode: TradeUpMode;
  gameRunning: boolean;
  items: TradeUpCandidate[];
  eligible: number;
  currency: string;
}

export interface TradeUpOutcome {
  name: string;
  artKey: string;
  rarity: string;
  statTrak: boolean;
  collection: string;
  collectionName: string;
  /** 0..1 */
  chance: number;
  /** The float the contract would give it (the GC's formula). */
  floatValue: number;
  wear: string;
  priceCents: number | null;
  price: string | null;
}

export interface TradeUpPreview {
  valid: boolean;
  /** Why not, when not. */
  problem: string;
  red: boolean;
  count: number;
  inputRarity: string;
  outputRarity: string;
  statTrak: boolean;
  averageWear: number;
  /** The inputs' value, when every one is priced. */
  inputsCents: number | null;
  inputs: string | null;
  collections: { key: string; name: string; count: number; chance: number | null }[];
  /** Standard contract only: every possible output. */
  outcomes: TradeUpOutcome[];
  /** Chance mass of outcomes the catalog has no name for (0 normally). */
  unnamedChance: number;
  /** Expected value, when every outcome is priced. */
  expectedCents: number | null;
  expected: string | null;
}

export type TradeUpGrouping = 'price' | 'collection' | 'float' | 'order';

/** The auto trade-up's plan, and -- after a run -- its result. */
export interface TradeUpAutoResult {
  message: string;
  mode: TradeUpMode;
  rarity: string;
  contracts: number;
  items: number;
  leftover: number;
  skippedNoOutcome: number;
  skippedUnpriced: number;
  skippedOverLimit: number;
  /** Left out because equipped, a premium pattern or a good float (12 Oct 2026). */
  skippedKept?: number;
  inputsCents: number | null;
  inputs: string | null;
  collections: { name: string; count: number }[];
  running?: boolean;
  started?: boolean;
  /** Finished run only. */
  opened?: number;
  failed?: number;
  stopped?: boolean;
  totalCents?: number | null;
  total?: string | null;
  /** The outputs, one per contract, as results-card rows. */
  results?: QuickOpenItem[];
  failures?: QuickOpenFailure[];
  finishedAt?: number;
  /** `status: true` only. */
  last?: TradeUpAutoResult | null;
}
