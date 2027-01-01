/**
 * Season rewards and season dates, player and admin side.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

import type { MoneyFormat } from '../../money';
import type { ShopSeason } from './shop';

/**
 * The season the launcher says it is.
 *
 * A season runs from the first Friday of a month to the first Friday of the
 * next, 00:00 UTC. `now` is the LAUNCHER's clock at the moment it answered:
 * the countdown ticks from that rather than from Date.now(), so a machine whose
 * clock is adrift counts down to the same instant the launcher will enforce.
 */
/**
 * One rank tier's payout, as both surfaces read it.
 *
 * Money arrives as BOTH the canonical cents and a finished string, like every
 * other money field on this bridge. Draw `money`; the cents are there for the
 * admin card's input, which edits a number.
 */
export interface SeasonRewardTier {
  /** The ladder's own name: 'Star', 'A1' ... 'E3'. Colour it with tierClass. */
  tier: string;
  expensive: number;
  medium: number;
  cheap: number;
  moneyCents: number;
  money: string;
}

/**
 * One price band, half-open [minCents, maxCents).
 *
 * Half-open because a boundary belongs to exactly one band on exactly one
 * side: a case priced at exactly the medium floor is medium, not cheap and not
 * both. `min` and `max` are the same figures formatted by the launcher, for
 * the "up to $5.00" a column header draws.
 */
export interface SeasonRewardBand {
  band: string;
  sortOrder: number;
  minCents: number;
  min: string;
  maxCents: number;
  max: string;
}

/** One season as the window editor lists it. */
export interface AdminSeasonWindow {
  /** The internal, monotonic number every season-scoped row hangs off. */
  number: number;
  /**
   * What a PLAYER calls it — 'Season 3', 'Season Beta', or whatever an
   * operator renamed it to. Always populated: the launcher resolves the
   * fallback, so the page never has to.
   */
  displayName: string;
  /** True when an admin set that name, false when it was derived. */
  named: boolean;
  /** The name it would go back to if the override were cleared. */
  derivedName: string;
  /** Unix seconds. Half-open: the season contains startsAt and not endsAt. */
  startsAt: number;
  endsAt: number;
  /**
   * True when an ADMIN set this window rather than the calendar.
   *
   * Worth drawing, because "why is this season five weeks long?" has two very
   * different answers and only one of them is somebody's decision.
   */
  overridden: boolean;
  /** Steam64 as text; '0' means the calendar decided it. */
  updatedBy: string;
  updatedAt: number;
  /**
   * True once this season's rank rewards have been paid.
   *
   * A paid season is FROZEN: the reward ledger records what players got for a
   * window, and moving the window afterwards changes which matches counted.
   * The card disables the row rather than waiting for the save to be refused.
   */
  paid: boolean;
  /** The season the launcher says it is right now. */
  live: boolean;
  ended: boolean;
}

export interface AdminSeasonsState {
  seasons: AdminSeasonWindow[];
  currentNumber: number;
  /** The launcher's clock, so the page dates rows against the same one. */
  now: number;
  /** The guard rails the launcher enforces, in seconds. A season of four
   *  minutes or of nine years is a typo in a date field. */
  minSeconds: number;
  maxSeconds: number;
}

/** The player-facing table. Read-only, and deliberately without the pool. */
export interface SeasonRewardTable {
  /** Star first, E3 last -- the ladder's order, imposed by the launcher. */
  tiers: SeasonRewardTier[];
  bands: SeasonRewardBand[];
  /** The live season, in the same shape the shop sends it -- countdown and all. */
  season: ShopSeason & { name: string; label: string };
  currency: string;
  /**
   * Matches this player has played in the current season; -1 when the host
   * could not say. Absent from launchers older than the 25-game rule.
   */
  seasonGames?: number;
  /** Matches needed in the season to be paid at all (25). */
  seasonGamesNeeded?: number;
}

/** One mission as the admin panel edits it: the catalog entry plus its reward. */
export interface AdminMissionReward {
  id: number;
  title: string;
  description: string;
  track: 'play' | 'win';
  target: number;
  /** The catalog's own figure -- what clearing the override restores. */
  defaultCents: number;
  default: string;
  /** The effective reward: the override where there is one, else the default. */
  rewardCents: number;
  reward: string;
  overridden: boolean;
  /** Who set it, as a SteamID64 string; '' when it is the default. */
  updatedBy: string;
  updatedAt: number;
  /** Season Pass Stars (6 Nov 2026): the catalog's figure, what it pays now, and whether an admin set that. */
  defaultStars?: number;
  rewardStars?: number;
  starsOverridden?: boolean;
}

/** admin/mission-rewards: the whole board, priced. */
export interface AdminMissionRewards {
  missions: AdminMissionReward[];
  /** What clearing the entire board pays right now. */
  totalCents: number;
  total: string;
  currency: string;
  /** The launcher's guard rails on a single reward, in cents. */
  minCents: number;
  maxCents: number;
  /** The most Stars one mission may pay (6 Nov 2026); absent from an older launcher. */
  maxStars?: number;
}

/** A band as the ADMIN card sees it: with what would actually roll out of it. */
export interface AdminSeasonRewardBand extends SeasonRewardBand {
  /** Cases currently in this band. Zero is the warning the card exists for. */
  poolCount: number;
}

/** A tier row as the admin card sees it: with who last changed it. */
export interface AdminSeasonRewardTier extends SeasonRewardTier {
  /** Steam64 as text; '0' means nobody has edited it since it was seeded. */
  updatedBy: string;
  /** Unix seconds; 0 alongside updatedBy '0'. */
  updatedAt: number;
}

/** One finished (or running) payout, from season_reward_runs. */
export interface AdminSeasonRewardRun {
  seasonNumber: number;
  /** What a PLAYER would call it -- 'Season 3', 'Season Beta'. */
  displayName: string;
  startedAt: number;
  /** 0 = still running, or crashed and awaiting take-over. */
  finishedAt: number;
  playerCount: number;
  grantedCount: number;
  failedCount: number;
  skippedCount: number;
  /** '0' for the automatic rollover; an admin's id for a forced run. */
  runBy: string;
  /** Set when the run itself could not proceed, e.g. an empty band. */
  error: string;
}

export interface AdminSeasonRewardsState {
  tiers: AdminSeasonRewardTier[];
  bands: AdminSeasonRewardBand[];
  /** What fell out of the pool, and why. All four are counts of cases. */
  pool: { banded: number; unpriced: number; unbanded: number; rejected: number };
  runs: AdminSeasonRewardRun[];
  /** The live season, so the card can offer the one before it to run. */
  season: { number: number; displayName: string; endsAt: number; now: number };
  previousSeason: { number: number; displayName: string };
  currency: string;
  money: MoneyFormat;
  /** The launcher's bounds, read rather than typed here. */
  maxCases: number;
  maxMoneyCents: number;
}
