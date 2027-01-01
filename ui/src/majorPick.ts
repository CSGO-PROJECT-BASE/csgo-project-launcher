import type { MajorState } from './bridge/payloads/major';

/**
 * The Major match card on the Play page (24 Dec 2026, review round 1).
 *
 * Pure rules, so they can be tested without a launcher
 * (tools/major_pick_tests.ts). The page feeds in what it has read; these say
 * whether the card shows, which queue FIND MATCH uses, and when it must refuse.
 *
 * The one promise: a leader's Major pick is never turned into a normal 5v5
 * search without a word. A failed read keeps the last good answer; with no
 * good answer at all, FIND MATCH refuses and says why.
 */

/** What the page knows about the team's Major match. */
export interface MajorRead {
  /** The last good answer: true open, false not open, null never read. */
  open: boolean | null;
  /** The newest read failed (the last good answer, if any, is still used). */
  failed: boolean;
}

export const MAJOR_NOT_READ: MajorRead = { open: null, failed: false };

/** Whether the viewer's team has a Major match open now, from team/major-state. */
export function majorOpenFor(state: MajorState): boolean {
  const seed = state.viewer?.seed ?? 0;
  if (seed <= 0) return false;
  return (state.major?.matches ?? []).some((match) => match.open && (match.seedA === seed || match.seedB === seed));
}

/** A read came back: a good one replaces the answer, a failed one keeps it. */
export function nextMajorRead(previous: MajorRead, result: { ok: true; open: boolean } | { ok: false }): MajorRead {
  return result.ok ? { open: result.open, failed: false } : { open: previous.open, failed: true };
}

export interface MajorPickInput {
  /**
   * The host shows team features to this account: true, false (a real "no"
   * from the host) or null (not read yet, or team/features could not be read
   * and there was no good answer to keep).
   */
  teamMode: boolean | null;
  /** The party has been read at least once (useParty keeps the last roster). */
  partyKnown: boolean;
  /** Whether the player is in a team: null while team/home has never been read. */
  hasTeam: boolean | null;
  major: MajorRead;
  /** A Major (team) search is running right now. */
  teamSearchRunning: boolean;
  /** The leader picked the Major match card. */
  picked: boolean;
  /** Why this party cannot play it yet (not five, someone not in the team...). */
  reasons: readonly string[];
}

export type FindBlock = 'unknown' | 'reasons' | 'closed' | null;

export interface MajorPickResult {
  cardShown: boolean;
  /** The queue FIND MATCH uses. */
  mode: 'league' | 'normal';
  /** Why FIND MATCH refuses, or null when it may search. */
  findBlock: FindBlock;
  /** The pick has to go: the Major match is known to be closed. Tell the player. */
  dropPick: boolean;
}

// Decides whether Find Match starts a normal match or the Major match.
export function majorPick(input: MajorPickInput): MajorPickResult {
  const { teamMode, partyKnown, hasTeam, major, teamSearchRunning, picked, reasons } = input;
  if (!picked) {
    return {
      cardShown: (teamMode === true && major.open === true) || (teamMode !== false && teamSearchRunning),
      mode: 'normal',
      findBlock: null,
      dropPick: false,
    };
  }
  // Picked from here on: FIND MATCH stays on the Major until the player
  // picks another card, or a good read says the match is closed.
  // Only a real answer drops it: team mode off, no team, or a good read
  // saying the match is closed. "Could not be read" never does.
  if (teamMode === false || hasTeam === false || (major.open === false && !major.failed)) {
    if (teamSearchRunning) return { cardShown: true, mode: 'league', findBlock: null, dropPick: false };
    return { cardShown: false, mode: 'league', findBlock: 'closed', dropPick: true };
  }
  if (teamMode === null || !partyKnown || major.open !== true || hasTeam === null) {
    // Never read, or the last good answer was "closed" and the newest read
    // failed: not known, so no search either way.
    return { cardShown: true, mode: 'league', findBlock: 'unknown', dropPick: false };
  }
  if (reasons.length > 0) {
    return { cardShown: true, mode: 'league', findBlock: 'reasons', dropPick: false };
  }
  return { cardShown: true, mode: 'league', findBlock: null, dropPick: false };
}
