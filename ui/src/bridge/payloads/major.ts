/**
 * The Major.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

/** A stretch of time for the Major's calendar: unix seconds, end not included. */
export interface MajorRange {
  start: number;
  end: number;
}

export interface MajorTeamEntry {
  seed: number;
  teamId: string;
  name: string;
  tag: string;
  timesGiven: boolean;
  timesAt: number;
  out: boolean;
  /** 1st, 2nd, 3rd... once out (0 = still in, or not placed). */
  place: number;
  /** Only for your own team (and admins). */
  times?: MajorRange[];
}

export interface MajorMatchEntry {
  matchNo: number;
  round: number;
  roundKey: 'quarter' | 'semi' | 'final' | 'round';
  slot: number;
  /** 0 = not known yet. */
  seedA: number;
  seedB: number;
  bye: boolean;
  bestOf: number;
  status: 'waiting' | 'scheduled' | 'live' | 'done' | 'stuck';
  /** Unix seconds; 0 until a time is set. */
  scheduledAt: number;
  /** No shared time: the usual time was used. */
  fallback: boolean;
  windowOpensAt: number;
  windowClosesAt: number;
  /** The teams can press LEAGUE for it right now. */
  open: boolean;
  queuedA: boolean;
  queuedB: boolean;
  /** The winning seed; 0 until decided. */
  winner: number;
  scoreA: number;
  scoreB: number;
  finishedAt: number;
  note: string;
}

export interface MajorInfo {
  seasonId: string;
  seasonName: string;
  status: 'times' | 'running' | 'finished' | 'cancelled';
  createdAt: number;
  /** Captains tick times until here; matches are played from here. */
  timesDeadline: number;
  quarterBy: number;
  semiBy: number;
  finalBy: number;
  rounds: number;
  paid: boolean;
  note: string;
  teams: MajorTeamEntry[];
  matches: MajorMatchEntry[];
}

/** team/major-state (10 Nov 2026). */
export interface MajorState {
  available?: boolean;
  now: number;
  found: boolean;
  readyUpMinutes: number;
  forfeitMinutes: number;
  timesDays: number;
  finalByDay: number;
  major?: MajorInfo;
  viewer?: { seed: number; canEditTimes: boolean; isAdmin: boolean };
}
