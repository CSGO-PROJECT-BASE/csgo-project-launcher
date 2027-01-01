/**
 * The screen after a new player's first 5 matches (22 Dec 2026): which big
 * line and which next step, from the player's own match row only. Kept apart
 * from the page, with no imports, so tools/first_match_lines_tests.mjs can
 * check every rule on its own.
 */

/** The figures of one match row the rules read. */
export interface FirstMatchRow {
  kills: number;
  deaths: number;
  headshots: number;
  damage: number;
  roundsWon: number;
  roundsLost: number;
  mvps?: number;
}

/** A line key and the numbers that go in it. */
export interface PickedLine {
  key:
    | 'fm.good.mvpOne'
    | 'fm.good.mvp'
    | 'fm.good.hs'
    | 'fm.good.kdFirst'
    | 'fm.good.kd'
    | 'fm.good.kills'
    | 'fm.good.damage'
    | 'fm.good.rounds';
  values: Record<string, number>;
}

/** No round finished: nothing true to say here, so today's screen is used. */
export function hasRounds(match: FirstMatchRow): boolean {
  return match.roundsWon + match.roundsLost > 0;
}

/** The one true good thing: the first line that fits (design table). */
export function pickGoodLine(match: FirstMatchRow, n: number): PickedLine {
  const mvps = match.mvps ?? 0;
  if (mvps === 1) return { key: 'fm.good.mvpOne', values: {} };
  if (mvps > 1) return { key: 'fm.good.mvp', values: { n: mvps } };
  if (match.kills >= 6 && match.headshots * 2 >= match.kills) {
    return { key: 'fm.good.hs', values: { n: match.headshots, k: match.kills } };
  }
  if (match.kills >= 5 && match.kills >= match.deaths) {
    return { key: n === 1 ? 'fm.good.kdFirst' : 'fm.good.kd', values: { k: match.kills, d: match.deaths } };
  }
  if (match.kills >= 10) return { key: 'fm.good.kills', values: { k: match.kills } };
  if (match.damage >= 1000) return { key: 'fm.good.damage', values: { n: match.damage } };
  return { key: 'fm.good.rounds', values: { rounds: match.roundsWon + match.roundsLost } };
}

/** Under 0.8 kills a death: the easy bots. Otherwise: bring a friend. */
export function pickNextStep(match: FirstMatchRow): 'bots' | 'friend' {
  return match.deaths > 0 && match.kills / match.deaths < 0.8 ? 'bots' : 'friend';
}
