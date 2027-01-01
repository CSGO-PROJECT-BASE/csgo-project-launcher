/**
 * The Weekly Cup.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

import type { MoneyFormat } from '../../money';

/** The Weekly Cup (25 Oct 2026). */
export interface CupPlayerRef {
  id: string;
  name: string;
}

export interface CupTeam {
  teamNo: number;
  name: string;
  average: number;
  /** 1, 2 or 3 once decided; 0 otherwise. */
  place: number;
  out: boolean;
  players: CupPlayerRef[];
  /** Swapped out by an admin, but still get a prize if the team places (29 Nov 2026). */
  kept?: CupPlayerRef[];
}

export interface CupMatch {
  matchNo: number;
  round: number;
  slot: number;
  third: boolean;
  roundName: string;
  /** Team numbers; 0 = not known yet. */
  teamA: number;
  teamB: number;
  bye: boolean;
  maps: string[];
  bestOf: number;
  status: 'waiting' | 'starting' | 'live' | 'done' | 'stuck';
  winner: number;
  scoreA: number;
  scoreB: number;
  note: string;
}

/* --- Honour duels (2 Nov 2026) --------------------------------------------- */

export interface CupState {
  cupId: string;
  status: 'signup' | 'checkin' | 'running' | 'finished' | 'cancelled';
  startsAt: number;
  startsText: string;
  note: string;
  now: number;
  rounds: number;
  /** 25 Oct 2026: prize cases for every player of 1st, 2nd and 3rd. */
  casesExpensive?: number[];
  casesMedium?: number[];
  /** 24 Nov 2026: Season Pass Stars for every player of 1st, 2nd and 3rd. Absent from older hosts. */
  stars?: number[];
  /** The one map every match this week is played on (picked at random when the week's cup is made). */
  weekMap: string;
  prizeCents: number;
  /** Percent of the pool for 1st, 2nd and 3rd. */
  split: number[];
  signedUp: number;
  checkedInCount: number;
  entry: { entryId: string; leader: boolean; checkedIn: boolean; members: { id: string; name: string; checkedIn: boolean; you: boolean }[] } | null;
  teams: CupTeam[];
  myTeam: number;
  subs: CupPlayerRef[];
  youAreSub: boolean;
  matches: CupMatch[];
  enabled: boolean;
  checkinOpensAt: number;
  checkinClosesAt: number;
  maxTeams: number;
  isAdmin: boolean;
  /** Admins only: the map pool, for changing this week's map. */
  mapPool?: string[];
  /** This player's Steam id. */
  you: string;
  /** Who would sign up with this player right now: their party, leader first. */
  party: CupPlayerRef[];
  history: { startsAt: number; map?: string; winner?: string; second?: string; third?: string }[];
  money: MoneyFormat;
  /**
   * 25 Dec 2026: the extras, only when switched on (cup_extras_view.hpp):
   * the multipliers for paying Supporters and the memberships won per place.
   */
  extras?: CupExtrasView;
}

export interface CupExtrasView {
  teamSize: number;
  times?: { money: number; cases: number; stars: number };
  weeks?: { days: number; kind: '' | 'supporter' | 'donator' }[];
}

export interface CupRefusedWeek {
  cupId: number;
  /** Epoch seconds. */
  startsAt: number;
  place: number;
  steamId: string;
  name: string;
  /** "supporter" = Supporter+, "donator" = Supporter. */
  kind: string;
  /** The website's own word, such as "chargeback". */
  why: string;
}

export interface CupSettingsValues {
  enabled: boolean;
  /** 0 = Monday ... 6 = Sunday, UK time. */
  weekday: number;
  hour: number;
  minute: number;
  checkinOpensMinutes: number;
  checkinClosesMinutes: number;
  maxTeams: number;
  prizeCents: number;
  split: number[];
  readySeconds: number;
  /** 25 Oct 2026: cases for every player of 1st, 2nd and 3rd. */
  casesExpensive: number[];
  casesMedium: number[];
  /** 24 Nov 2026: Season Pass Stars for every player of 1st, 2nd and 3rd. No limit. Absent from older hosts. */
  stars?: number[];
  /** 24 Dec 2026 (absent from older hosts): fewest teams for the cup to go ahead, and most servers at once (0 = no limit). */
  minTeams?: number;
  maxServers?: number;
  /** True on the Wednesday 2v2 cup's settings. */
  twoVTwo?: boolean;
  /** Paying Supporters' cup prizes times these (1 = none), with their own switch. */
  doubleOn?: boolean;
  doubleMoney?: number;
  doubleCases?: number;
  doubleStars?: number;
  /** Memberships won: days and kind per place ("supporter" = Supporter+, "donator" = Supporter, "" = none). */
  membersOn?: boolean;
  memberDays?: number[];
  memberKind?: string[];
  /** Whether the host can reach the website for these (host_api_token filled in). */
  websiteLinked?: boolean;
  /** Free weeks refused for good, last six cups (30 Dec 2026, absent from older hosts). */
  refusedWeeks?: CupRefusedWeek[];
}
