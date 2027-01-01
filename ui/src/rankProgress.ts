/**
 * How close a player is to their next rank (23 Dec 2026).
 *
 * One function for every page that draws the next rank bar -- Home, the Play
 * queue cards, the profile and the after-match card -- so they can never
 * disagree.
 * Checked by tools/rank_progress_tests.mjs.
 *
 * The ranks and where each one starts come from the launcher (`ladder` on
 * elo/profile and on profile/view), which reads them off the same C++ rule the
 * host names ranks by. Nothing here keeps a list of its own.
 *
 * Every function answers null rather than guess: no ladder, a rating that is
 * not a number, or a rank name from the host that the ladder disagrees with
 * all mean "draw nothing", never a wrong number.
 */

import type { RankStep } from './bridge/types';

export interface RankProgress {
  /** The rank this rating holds. */
  tier: string;
  /** The rank above, or null at the top. */
  next: string | null;
  /** The rating this rank starts at. */
  from: number;
  /** The rating the next rank starts at, or null at the top. */
  to: number | null;
  /** Points still needed for the next rank, or null at the top. Always 1 or more. */
  pointsToNext: number | null;
  /** How far through this rank, 0 to 1. 1 at the top. */
  fraction: number;
  top: boolean;
  /** True only when a single win is certain to be enough (it always pays winAtLeast or more). */
  oneWin: boolean;
}

/** A clean copy of the ladder, lowest first, or null if it cannot be trusted. */
export function readLadder(ladder: unknown): RankStep[] | null {
  if (!Array.isArray(ladder) || ladder.length < 2) return null;
  const steps: RankStep[] = [];
  for (const step of ladder) {
    if (typeof step !== 'object' || step === null) return null;
    const { tier, from } = step as { tier?: unknown; from?: unknown };
    if (typeof tier !== 'string' || tier === '' || typeof from !== 'number' || !Number.isInteger(from)) return null;
    const last = steps[steps.length - 1];
    if (last !== undefined && from <= last.from) return null;
    steps.push({ tier, from });
  }
  return steps;
}

function stepIndex(rating: number, steps: RankStep[]): number {
  let index = -1;
  steps.forEach((step, i) => {
    if (rating >= step.from) index = i;
  });
  return index;
}

/**
 * Where `rating` sits on the ladder. `hostTier` is the rank name the host sent
 * for the same rating, when there is one: if the ladder names it differently
 * the two are out of step and nothing is drawn.
 */
export function rankProgress(
  rating: unknown,
  ladder: unknown,
  winAtLeast?: unknown,
  hostTier?: string | null,
): RankProgress | null {
  if (typeof rating !== 'number' || !Number.isFinite(rating)) return null;
  const steps = readLadder(ladder);
  if (steps === null) return null;
  const value = Math.round(rating);
  const index = stepIndex(value, steps);
  if (index < 0) return null;
  const here = steps[index];
  if (here === undefined) return null;
  if (hostTier && hostTier !== here.tier) return null;
  const above = steps[index + 1];
  if (above === undefined) {
    return { tier: here.tier, next: null, from: here.from, to: null, pointsToNext: null, fraction: 1, top: true, oneWin: false };
  }
  const pointsToNext = above.from - value;
  const fraction = Math.min(1, Math.max(0, (value - here.from) / (above.from - here.from)));
  const least = typeof winAtLeast === 'number' && Number.isFinite(winAtLeast) && winAtLeast > 0 ? winAtLeast : 0;
  return {
    tier: here.tier,
    next: above.tier,
    from: here.from,
    to: above.from,
    pointsToNext,
    fraction,
    top: false,
    oneWin: least > 0 && pointsToNext <= least,
  };
}

/** Whether going from `before` to `after` crossed into a higher or lower rank. */
export function rankMove(before: unknown, after: unknown, ladder: unknown): 'up' | 'down' | 'same' | null {
  if (typeof before !== 'number' || typeof after !== 'number' || !Number.isFinite(before) || !Number.isFinite(after)) {
    return null;
  }
  const steps = readLadder(ladder);
  if (steps === null) return null;
  const was = stepIndex(Math.round(before), steps);
  const now = stepIndex(Math.round(after), steps);
  if (was < 0 || now < 0) return null;
  return now > was ? 'up' : now < was ? 'down' : 'same';
}

export interface PlacementProgress {
  played: number;
  required: number;
  fraction: number;
}

/** "Placement match x of y", or null when the host did not say. */
export function placementProgress(played: unknown, required: unknown): PlacementProgress | null {
  if (typeof played !== 'number' || typeof required !== 'number') return null;
  if (!Number.isInteger(played) || !Number.isInteger(required) || required <= 0 || played < 0) return null;
  const shown = Math.min(played, required);
  return { played: shown, required, fraction: shown / required };
}

/** The rating block for one mode, in the shape both elo/profile and profile/view send. */
export interface ModeRating {
  ratingVisible?: boolean;
  placementsPlayed?: number;
  placementsRequired?: number;
  skillRating?: number | null;
  rankTier?: string | null;
}

export type ModeProgress =
  | { kind: 'rated'; rating: number; progress: RankProgress }
  | { kind: 'placement'; placement: PlacementProgress };

/**
 * What the bar should show for one mode: progress to the next rank, placement
 * matches so far, or null for nothing (still loading, no rating, or numbers
 * that do not agree).
 */
export function modeProgress(
  mode: ModeRating | null | undefined,
  ladder: unknown,
  winAtLeast?: unknown,
): ModeProgress | null {
  if (!mode) return null;
  if (mode.ratingVisible === true) {
    if (typeof mode.skillRating !== 'number') return null;
    const progress = rankProgress(mode.skillRating, ladder, winAtLeast, mode.rankTier ?? null);
    return progress === null ? null : { kind: 'rated', rating: mode.skillRating, progress };
  }
  if (mode.ratingVisible === false) {
    const placement = placementProgress(mode.placementsPlayed, mode.placementsRequired);
    return placement === null ? null : { kind: 'placement', placement };
  }
  return null;
}
