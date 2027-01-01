/**
 * The signed-in player's summary and rating profile.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

import type { PresenceLabel } from './friends';

/** cs::PlayerProfile, the fields the Home page needs. */
export interface PlayerSummary {
  signedIn: boolean;
  personaName?: string;
  /** The signed-in player's own Steam id, or '0' before Steam is detected. */
  steamId?: string;
  /** The wallet. Compare the cents; draw the string. */
  walletCents?: number;
  wallet?: string;
  currency?: string;
  friendCount?: number;
  /** The status this player chose, in the launcher's own words. */
  presence?: PresenceLabel;
}

/**
 * The Elo service's answer. `known` is false when there is no Steam id to look
 * up at all.
 *
 * `skillRating` and `rankTier` are null while `ratingVisible` is false: the
 * SERVICE withholds them during placements so no client can leak them, and
 * this type reflects that rather than defaulting them to 0.
 */
export interface EloProfile {
  known: boolean;
  reason?: string;
  ratingVisible?: boolean;
  placementsPlayed?: number;
  placementsRequired?: number;
  skillRating?: number | null;
  rankTier?: string | null;
  /**
   * The Wingman rating: its own placements, the same hiding rule. Absent when
   * the host is older than the Wingman rating.
   */
  wingman?: {
    ratingVisible: boolean;
    placementsPlayed: number;
    placementsRequired: number;
    skillRating: number | null;
    rankTier: string | null;
  };
  /** Every rank and the rating it starts at, lowest first (23 Dec 2026). Absent from an older launcher. */
  ladder?: RankStep[];
  /** The least a win pays (15). Absent from an older launcher. */
  winAtLeast?: number;
}

/** One rank on the ladder and the lowest rating that holds it, worked out by the launcher from the host's rule. */
export interface RankStep {
  tier: string;
  from: number;
}
