/**
 * Warm-up routines.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

/**
 * One map in the game (warmup/read). `bots`: bots can walk it. `routes` and
 * `holds`: how many routes (route modes such as Prefire) and spots to hold
 * (hold modes such as Quickfire) the training modes have on it.
 */
export interface WarmupMap {
  name: string;
  bots: boolean;
  routes: number;
  /**
   * Routes for each side ("t", "ct") and each side and site ("tA", "ctB" ...),
   * 23 Dec 2026. Missing from an older launcher.
   */
  routesBy?: Partial<Record<'t' | 'ct' | 'tA' | 'tB' | 'ctA' | 'ctB', number>>;
  /** The same for the owner's own prefire routes, which only Prefires plays. */
  ownBy?: Partial<Record<'t' | 'ct' | 'tA' | 'tB' | 'ctA' | 'ctB', number>>;
  holds: number;
  /** Ready-made grenade lineups for NADR (30 Nov 2026). */
  nades?: number;
}

/**
 * The training modes (30 Nov 2026), the way Refrag has them. See
 * warmupCode.ts for what each one is.
 */
export type WarmupDrillType =
  | 'prefire' | 'angles' | 'xfire' | 'rapid' | 'retake' | 'clutch' | 'bhop'
  | 'quickfire' | 'blitz' | 'awpflick' | 'awphold' | 'quickscope' | 'repeek' | 'transfer' | 'duels'
  | 'defender' | 'stoppush' | 'trade' | 'pop' | 'aimbotz' | 'recoil'
  | 'dm' | 'nadr' | 'ladder' | 'walkdm' | 'mymove';

/** One drill of a warm-up routine, as the page keeps it and warmup/start takes it. */
export interface WarmupDrill {
  type: WarmupDrillType;
  /** "de_mirage". Normal maps only. */
  map: string;
  /** "weapon_ak47", or empty for whatever the player buys. */
  weapon: string;
  goal: 'kills' | 'time';
  kills: number;
  seconds: number;
  headshots: boolean;
  bots: number;
  /** Bot level: 0 harmless (never shoots), 1 easy, 2 normal, 3 hard, 4 pro. */
  difficulty: number;
  side: 'any' | 't' | 'ct';
  /** Kept from the first routines; not used by the training modes. */
  offset: boolean;
  /** The gun never needs reloading. */
  noReload: boolean;
  /**
   * Route modes: 'A' or 'B' for one site, '' for both. Pop: 'grid', 'micro',
   * 'wide' or 'headshot'. NADR: 'all', 'smoke', 'fire', 'flash' or 'he'.
   */
  variant?: string;
  /** My movements (22 Dec 2026): the id of the movement to run, or '' for free roam. */
  move?: string;
}

/**
 * A movement the player recorded in the game (!start, !finish, !name) or added
 * from a share code (warmup/moves). Kept by the launcher in
 * warmup_movements.json, never on the host.
 */
export interface WarmupMovement {
  id: string;
  name: string;
  map: string;
  /** 'me' recorded on this PC, 'code' from a share code. */
  from: 'me' | 'code';
  /** Unix seconds. */
  made: number;
  points: number;
  seconds: number;
  /** Game units along the trail. */
  length: number;
  /** The share code, CSWM-... */
  code: string;
}

/**
 * A movement the game said it kept that the launcher could not keep (review
 * round 2, 22 Dec 2026). why: 'total' (300 kept), 'map' (30 on that map),
 * 'name' (the name is not allowed), 'broken' (the log lines were not whole).
 */
export interface WarmupMoveRefusal {
  name: string;
  map: string;
  why: 'total' | 'map' | 'name' | 'broken';
  /** Unix seconds. */
  at: number;
}

export interface WarmupRoutine {
  id: string;
  name: string;
  /** What happens after the last drill. */
  finish: 'menu' | 'stay';
  drills: WarmupDrill[];
}

/** One finished, skipped or stopped drill from the game's log. */
export interface WarmupLogTask {
  index: number;
  type: string;
  map: string;
  /** done | skip | quit */
  status: string;
  kills: number;
  deaths: number;
  seconds: number;
  target: number;
  goal: string;
  /** The average and the quickest time to kill (from first seeing the bot), in milliseconds. */
  averageMs: number;
  bestMs: number;
  /** Headshot kills, as the kill feed showed them (30 Nov 2026). */
  headshots?: number;
  /** Routes, holds or rounds cleared (30 Nov 2026). */
  rounds?: number;
}

/** What the game wrote about the last routine (warmup/status). Only `found` is set when there is nothing. */
export interface WarmupLog {
  found: boolean;
  token?: number;
  name?: string;
  /** running | done | quit */
  state?: string;
  total?: number;
  /** The drill it is on (from 0), and what that drill is. */
  current?: number;
  currentType?: string;
  currentMap?: string;
  /** Seconds since the game last wrote to the log. */
  ageSeconds?: number;
  tasks?: WarmupLogTask[];
}
