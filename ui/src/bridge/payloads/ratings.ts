/**
 * The rankings, season stats and rating notices.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

import type { RecentMatch } from './matches';
import type { ProfileStats } from './profile';

/** One row of the community ladder. */
export interface LadderRow {
  steamId: string;
  name: string;
  rating: number;
  wins: number;
  losses: number;
  /**
   * The tier, from the launcher's own rank_tier_for_rating -- "Star", or a
   * letter and a sub-level like "B2". Not derived here from a threshold table
   * copied into TypeScript, which is how the two would drift apart.
   */
  rank: string;
  you: boolean;
}

/** The ladder, and which seasons it can be asked about. */
/** Which ladder: the 5v5 competitive rating, or Wingman's own rating. */
export type LadderMode = 'competitive' | 'wingman';

export interface Ladder {
  /** 0 for the live ladder, otherwise the internal season number shown. */
  season: number;
  /** Which ladder these rows are. Absent from an older launcher: competitive. */
  mode?: LadderMode;
  /**
   * Every season with scored maps in it, oldest first, as INTERNAL numbers.
   *
   * Sent with every answer -- including a season-scoped one -- so the picker
   * can offer the other seasons without a second round trip. Seasons nobody
   * played are left out: an option that leads to an empty page is worse than
   * an option that is not offered.
   */
  seasons: number[];
  players: LadderRow[];
}

/** One player's totals for one season, from `elo/season-stats`. */
export interface SeasonStats {
  steamId: string;
  /** The season these totals describe; 0 when they are every season. */
  season: number;
  /** Every season this player has scored maps in, oldest first. */
  seasons: number[];
  stats: ProfileStats;
  /** Only when a mode was asked for: which one. */
  mode?: StatsMode;
  /** Only when a mode was asked for: that mode's newest maps (up to 50). */
  rows?: RecentMatch[];
  /** 23 Dec 2026: the match with the most kills over the whole scope, not only the newest 50. */
  best?: RecentMatch;
  /** 23 Dec 2026: 2026 when the calendar year was asked for. */
  year?: number;
}

/**
 * The Stats page's switch (14 Nov 2026): 5v5 (competitive, League
 * and the cups) or Wingman. The two are never added together there.
 */
export type StatsMode = '5v5' | 'wingman';

/** One rating change from a cheater's ban (see 'rating/notices'). */
export interface RatingNotice {
  id: string;
  kind: 'given' | 'taken';
  /** Added to the rating: positive when given back, negative when taken back. */
  amount: number;
  /** Unix seconds. */
  at: number;
  undone: boolean;
  /** How many maps it covered. */
  maps: number;
  /** The banned player's name. */
  cheater: string;
}
