/**
 * The Season Pass.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

import type { TradeItem } from './trading';

/**
 * One sticker applied to a skin.
 *
 * This used to be a bare kit id, which no page could draw: turning 4521 into a
 * picture needs the sticker's NAME, and the name lives in the launcher's price
 * catalog. So the launcher resolves it and hands over the same kind of opaque
 * `artKey` every other image on this bridge uses -- ask `items/images` for it
 * exactly as you would for an item.
 *
 * `name` is empty and `artKey` is empty for a kit the catalog does not know.
 * The sticker is still there and is still rendered; what is missing is the
 * launcher's ability to name it, and pretending it is absent would be the
 * quieter version of the bug this field replaced.
 */
/**
 * The Season Pass (6 Nov 2026) as the page draws it. Rules in
 * season_pass.hpp: a drop every `perTier` Stars earned from missions,
 * `tierCount` tiers to a lap of `perLap` Stars, then the track starts again
 * with freshly rolled cases. Nothing is given on unlock: a tier is claimed.
 */
export interface PassView {
  /** False with `reason` when the host has no pass yet (`notLive`) or the player is not signed in. */
  available: boolean;
  reason?: string;
  notLive?: boolean;
  signedIn: boolean;
  /** Built locally for an admin to look at; nothing in it can be claimed. */
  preview?: boolean;
  perTier: number;
  perLap: number;
  tierCount: number;
  season?: { number: number; displayName: string };
  /** Stars earned this season (never reduced by spending) and the spendable balance. */
  earned?: number;
  balance?: number;
  /** 1-based. */
  lap?: number;
  /** Stars earned within the current lap, 0..perLap-1. */
  lapEarned?: number;
  tierUnlocked?: number;
  nextDrop?: { tier: number; starsToGo: number } | null;
  /** Unlocked tiers not yet claimed. */
  claimable?: number;
  tiers?: PassTier[];
}

export interface PassTier {
  tier: number;
  /** Stars into the lap that unlock it. */
  stars: number;
  kind: 'cases' | 'stars' | 'collection' | 'classified' | 'covert';
  milestone: boolean;
  /** For 'cases': how many; for 'stars': how many Stars; for 'collection': how many skins (2 on the new track's tiers 5, 12, 18). */
  count?: number;
  /** For 'cases': the case rolled for this player's lap, its rarity, artwork and the stack's sheet value. */
  caseName?: string;
  rarity?: string;
  artKey?: string;
  value?: string;
  valueCents?: number;
  state: 'locked' | 'claimable' | 'claimed';
  starsToGo: number;
}

export interface PassClaimResult {
  tier: number;
  message: string;
  /** The spendable balance after the claim; -1 when the host did not say. */
  balance: number;
  /** What was given, as the trade composer draws items. */
  items: TradeItem[];
}
