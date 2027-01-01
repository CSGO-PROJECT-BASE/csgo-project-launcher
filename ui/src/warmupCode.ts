import type { WarmupDrill, WarmupDrillType, WarmupMap, WarmupRoutine } from './bridge/types';

/**
 * The warm-up training modes, share codes, Bootcamp courses and the coach's
 * routine (29 and 30 Nov 2026).
 *
 * The modes are the ones Refrag has, played in our own game on a local
 * server (assets/game_routine/cs_routine.nut does the work in the game):
 *
 *   Route modes walk the solid blue line on the floor, from one spawn to a
 *   bomb site: Prefire, Angle Trainer, Xfire, Rapid, Challenger (retakes),
 *   Clutch and Movement (id bhop).
 *   Hold modes put the player on a spot pros held at the Paris Major and send
 *   the bots from where those pros' enemies came from: Quickfire, Blitz, AWP
 *   Flick, AWP Hold, Quickscope, Repeek, Spray Transfer, Duels, Defender,
 *   Stop the Push, Trade, Pop, Aim Botz and the Recoil Trainer.
 *   Free modes: bot deathmatch and NADR (grenade practice with ready-made
 *   lineups pros threw at the Major: where to stand, how to throw, and where
 *   to aim once on the spot).
 *
 * Share codes: a code IS the routine: its name, what happens at the end and
 * every drill with its settings, packed into one line of text that starts
 * "CSWR-" (CS:GO Project Warm-up Routine). Nothing is kept on the host, so
 * sharing costs no space. Whatever comes out of a pasted code is checked the
 * same way a routine made on the page is: only the modes, guns and normal maps
 * this launcher knows, and every number inside its limits. A code from a newer
 * launcher that holds a mode this one does not have is refused whole.
 */

export type WarmupModeKind = 'route' | 'hold' | 'free';
export type WarmupGroup = 'aim' | 'map' | 'awp' | 'team' | 'utility' | 'move';
export type WarmupCount = 'kills' | 'hits' | 'runs' | 'trades' | 'rounds' | 'lineups' | 'spots';

export interface WarmupMode {
  id: WarmupDrillType;
  kind: WarmupModeKind;
  group: WarmupGroup;
  /** What the goal counts. */
  counts: WarmupCount;
  /** The goal a new drill starts with. */
  kills: number;
  /** How many bots the player can ask for: lowest, highest, to start with. Not set: the mode decides. */
  bots?: readonly [number, number, number];
  /** The bot level matters (bots shoot back). */
  level: boolean;
  /** T or CT can be picked. */
  side: boolean;
  /** A or B site can be picked. */
  site: boolean;
  /** 'any': any gun; 'awp': always the AWP; 'none': no gun to pick. */
  gun: 'any' | 'awp' | 'none';
  headshots: boolean;
  noReload: boolean;
  variants?: readonly string[];
  /** Rough minutes a drill takes at its first goal, for the routine cards. */
  minutes: number;
  /** Kept only so old saved routines and codes still read: not in the list (Walking
   *  Deathmatch and Streak Ladder became ways to play Bot Deathmatch, 20 Dec 2026). */
  hidden?: boolean;
}

export const WARMUP_MODES: readonly WarmupMode[] = [
  { id: 'prefire', kind: 'route', group: 'map', counts: 'kills', kills: 30, bots: [3, 10, 6], level: true, side: true, site: true, gun: 'any', headshots: true, noReload: false, minutes: 4 },
  { id: 'angles', kind: 'route', group: 'map', counts: 'kills', kills: 30, bots: [3, 10, 5], level: true, side: true, site: true, gun: 'any', headshots: true, noReload: false, minutes: 4 },
  { id: 'xfire', kind: 'route', group: 'map', counts: 'kills', kills: 30, bots: [3, 10, 6], level: true, side: true, site: true, gun: 'any', headshots: true, noReload: false, minutes: 4 },
  { id: 'rapid', kind: 'route', group: 'map', counts: 'kills', kills: 30, level: true, side: true, site: true, gun: 'any', headshots: true, noReload: false, minutes: 4 },
  { id: 'retake', kind: 'route', group: 'team', counts: 'kills', kills: 20, bots: [3, 5, 4], level: true, side: false, site: true, gun: 'any', headshots: false, noReload: false, minutes: 4 },
  { id: 'clutch', kind: 'route', group: 'team', counts: 'kills', kills: 15, bots: [2, 5, 3], level: true, side: true, site: true, gun: 'any', headshots: false, noReload: false, minutes: 5 },
  { id: 'bhop', kind: 'route', group: 'move', counts: 'spots', kills: 5, level: false, side: true, site: true, gun: 'none', headshots: false, noReload: false, minutes: 3 },
  { id: 'quickfire', kind: 'hold', group: 'aim', counts: 'kills', kills: 30, level: true, side: true, site: false, gun: 'any', headshots: true, noReload: false, minutes: 3 },
  { id: 'blitz', kind: 'hold', group: 'aim', counts: 'kills', kills: 40, level: true, side: true, site: false, gun: 'any', headshots: true, noReload: false, minutes: 3 },
  { id: 'awpflick', kind: 'hold', group: 'awp', counts: 'hits', kills: 30, level: true, side: true, site: false, gun: 'awp', headshots: false, noReload: false, minutes: 3 },
  { id: 'awphold', kind: 'hold', group: 'awp', counts: 'kills', kills: 25, level: true, side: true, site: false, gun: 'awp', headshots: false, noReload: false, minutes: 3 },
  { id: 'quickscope', kind: 'hold', group: 'awp', counts: 'kills', kills: 25, level: true, side: true, site: false, gun: 'awp', headshots: false, noReload: false, minutes: 3 },
  { id: 'repeek', kind: 'hold', group: 'aim', counts: 'kills', kills: 20, level: true, side: true, site: false, gun: 'any', headshots: true, noReload: false, minutes: 3 },
  { id: 'transfer', kind: 'hold', group: 'aim', counts: 'kills', kills: 30, level: true, side: true, site: false, gun: 'any', headshots: false, noReload: true, minutes: 3 },
  { id: 'duels', kind: 'hold', group: 'aim', counts: 'kills', kills: 20, level: true, side: true, site: false, gun: 'any', headshots: true, noReload: false, minutes: 3 },
  { id: 'defender', kind: 'hold', group: 'team', counts: 'kills', kills: 20, level: true, side: true, site: false, gun: 'any', headshots: false, noReload: false, minutes: 4 },
  { id: 'stoppush', kind: 'hold', group: 'utility', counts: 'rounds', kills: 5, level: true, side: true, site: false, gun: 'any', headshots: false, noReload: false, minutes: 5 },
  { id: 'trade', kind: 'hold', group: 'team', counts: 'trades', kills: 15, level: true, side: true, site: false, gun: 'any', headshots: false, noReload: false, minutes: 3 },
  { id: 'pop', kind: 'hold', group: 'aim', counts: 'hits', kills: 50, level: false, side: false, site: false, gun: 'any', headshots: false, noReload: false, variants: ['grid', 'micro', 'wide', 'headshot'], minutes: 3 },
  { id: 'aimbotz', kind: 'hold', group: 'aim', counts: 'hits', kills: 100, level: false, side: false, site: false, gun: 'any', headshots: true, noReload: false, minutes: 4 },
  { id: 'recoil', kind: 'hold', group: 'aim', counts: 'hits', kills: 150, level: false, side: false, site: false, gun: 'any', headshots: false, noReload: true, minutes: 3 },
  // Bot Deathmatch (20 Dec 2026: the owner had Walking Deathmatch and Streak Ladder
  // combined into it). The variant is how it plays: '' or 'stand' the classic way,
  // 'walk' walking the map, 'stepN' the streak ladder, harder every N kills.
  { id: 'dm', kind: 'free', group: 'aim', counts: 'kills', kills: 30, bots: [1, 15, 8], level: true, side: false, site: false, gun: 'any', headshots: true, noReload: false, variants: ['stand', 'walk', 'step5', 'step3', 'step8', 'step10', 'step15'], minutes: 5 },
  // Walking Deathmatch (20 Dec 2026): you walk the map, bots come up round you
  // where people really play, and the gun never runs dry.
  { id: 'walkdm', kind: 'free', group: 'aim', counts: 'kills', kills: 40, bots: [1, 15, 8], level: true, side: false, site: false, gun: 'any', headshots: true, noReload: false, minutes: 5, hidden: true },
  // Streak Ladder (1 Dec 2026): deathmatch where the bots go up a level after a
  // number of kills in a row without dying (the variant), and back down on a death.
  { id: 'ladder', kind: 'free', group: 'aim', counts: 'kills', kills: 40, bots: [1, 15, 8], level: true, side: false, site: false, gun: 'any', headshots: true, noReload: false, variants: ['step5', 'step3', 'step8', 'step10', 'step15'], minutes: 6, hidden: true },
  // My movements (22 Dec 2026): a movement the player recorded in the game, run
  // along its trail against their own time; with none picked it is free roam for
  // recording new ones (!start, !finish, !name in the chat).
  { id: 'mymove', kind: 'free', group: 'move', counts: 'runs', kills: 3, level: false, side: false, site: false, gun: 'none', headshots: false, noReload: false, minutes: 4 },
  { id: 'nadr', kind: 'free', group: 'utility', counts: 'lineups', kills: 10, level: false, side: true, site: false, gun: 'none', headshots: false, noReload: false, variants: ['all', 'smoke', 'fire', 'flash', 'he'], minutes: 5 },
];

export const WARMUP_GROUPS: readonly WarmupGroup[] = ['aim', 'map', 'awp', 'team', 'utility', 'move'];

export const WARMUP_TYPES: readonly WarmupDrillType[] = WARMUP_MODES.map((mode) => mode.id);

const FIRST_MODE = WARMUP_MODES[0] as WarmupMode;

export function warmupMode(type: string): WarmupMode {
  return WARMUP_MODES.find((mode) => mode.id === type) ?? FIRST_MODE;
}

/** Every gun a drill can hand out: the game's name for it, and the name shown. */
export const WARMUP_WEAPONS: ReadonlyArray<readonly [string, string]> = [
  ['weapon_ak47', 'AK-47'], ['weapon_m4a1', 'M4A4'], ['weapon_m4a1_silencer', 'M4A1-S'], ['weapon_awp', 'AWP'],
  ['weapon_ssg08', 'SSG 08'], ['weapon_galilar', 'Galil AR'], ['weapon_famas', 'FAMAS'], ['weapon_aug', 'AUG'],
  ['weapon_sg556', 'SG 553'], ['weapon_mp9', 'MP9'], ['weapon_mac10', 'MAC-10'], ['weapon_ump45', 'UMP-45'],
  ['weapon_deagle', 'Desert Eagle'], ['weapon_usp_silencer', 'USP-S'], ['weapon_glock', 'Glock-18'],
  ['weapon_hkp2000', 'P2000'], ['weapon_p250', 'P250'], ['weapon_fiveseven', 'Five-SeveN'],
  ['weapon_tec9', 'Tec-9'], ['weapon_cz75a', 'CZ75-Auto'],
];

/** A new drill of a mode, with the mode's own starting settings. */
export function warmupDrill(type: WarmupDrillType, map: string, extra: Partial<WarmupDrill> = {}): WarmupDrill {
  const mode = warmupMode(type);
  return {
    type,
    map,
    weapon: mode.gun === 'awp' ? 'weapon_awp' : mode.gun === 'none' ? '' : 'weapon_ak47',
    goal: 'kills',
    kills: mode.kills,
    seconds: 180,
    headshots: false,
    bots: mode.bots ? mode.bots[2] : 6,
    difficulty: mode.level ? 2 : 0,
    side: 'any',
    offset: false,
    noReload: false,
    variant: '',
    // My movements starts as free roam: timed, no movement picked.
    ...(type === 'mymove' ? { goal: 'time' as const, seconds: 600, move: '' } : {}),
    ...extra,
  };
}

/**
 * Whether a map has what a mode needs. Maps with no routes and no spots to
 * hold are left out of warm-ups altogether (30 Nov 2026), even for
 * deathmatch and NADR.
 */
export function warmupMapFits(type: WarmupDrillType, map: WarmupMap): boolean {
  const mode = warmupMode(type);
  if (map.routes <= 0 && map.holds <= 0) return false;
  if (mode.kind === 'route') return map.bots && map.routes > 0;
  if (mode.kind === 'hold') return map.bots && map.holds > 0;
  // No bots in Utility Hub or My movements, so a map with no bot paths is fine.
  return type === 'nadr' || type === 'mymove' || map.bots;
}

/**
 * When a route drill asks for routes the map does not have (23 Dec 2026):
 * what it asked for and what really plays, or null. Retakes always play CT
 * routes. Like the game: the same side's other site first, then the other side.
 */
export interface WarmupRouteSwap {
  side: 't' | 'ct';
  /** 'A' or 'B' when only that site is missing for the side. */
  site: '' | 'A' | 'B';
  /** What plays instead: the same side at `playsSite`, or the other side. */
  playsSide: 't' | 'ct';
  playsSite: '' | 'A' | 'B';
}

export function warmupRouteSwap(type: WarmupDrillType, side: 'any' | 't' | 'ct', site: string, map: WarmupMap | undefined): WarmupRouteSwap | null {
  const made = map?.routesBy;
  if (!map || !made || warmupMode(type).kind !== 'route' || map.routes <= 0) return null;
  // the owner's own routes count too, in Prefires only, where the game plays them.
  const own = type === 'prefire' ? map.ownBy ?? {} : {};
  const keys = ['t', 'ct', 'tA', 'tB', 'ctA', 'ctB'] as const;
  const by: Partial<Record<(typeof keys)[number], number>> = {};
  for (const key of keys) by[key] = (made[key] ?? 0) + (own[key] ?? 0);
  const want = type === 'retake' ? 'ct' : side;
  if (want === 'any') return null;
  const other = want === 't' ? 'ct' : 't';
  if ((by[want] ?? 0) === 0) return { side: want, site: '', playsSide: other, playsSite: '' };
  if (site !== 'A' && site !== 'B') return null;
  if ((by[`${want}${site}` as const] ?? 0) > 0) return null;
  return { side: want, site, playsSide: want, playsSite: site === 'A' ? 'B' : 'A' };
}

/** A map for a mode: the wanted one when it fits, then Mirage, then the first that fits. */
export function warmupPickMap(type: WarmupDrillType, want: string, maps: readonly WarmupMap[]): string {
  const fits = maps.filter((map) => warmupMapFits(type, map));
  if (maps.length === 0) return want || 'de_mirage';
  return (fits.find((map) => map.name === want) ?? fits.find((map) => map.name === 'de_mirage') ?? fits[0])?.name ?? '';
}

/** Rough minutes a routine takes. */
export function warmupMinutes(routine: WarmupRoutine): number {
  let total = 0;
  for (const d of routine.drills) {
    const mode = warmupMode(d.type);
    total += d.goal === 'time' ? d.seconds / 60 : (mode.minutes * d.kills) / Math.max(1, mode.kills);
  }
  return Math.max(1, Math.round(total));
}

// ---------------------------------------------------------------------------
// Bootcamp: a course for each map at three levels, made from the modes the map
// has data for.

export type WarmupCourseLevel = 'beginner' | 'intermediate' | 'advanced';
export const WARMUP_COURSE_LEVELS: readonly WarmupCourseLevel[] = ['beginner', 'intermediate', 'advanced'];

const COURSES: Record<WarmupCourseLevel, ReadonlyArray<[WarmupDrillType, Partial<WarmupDrill>]>> = {
  beginner: [
    ['prefire', { kills: 20, difficulty: 1 }],
    ['quickfire', { kills: 20, difficulty: 1 }],
    ['repeek', { kills: 15, difficulty: 1 }],
    ['nadr', { kills: 6 }],
    ['dm', { kills: 20, difficulty: 1 }],
  ],
  intermediate: [
    ['angles', { kills: 25, difficulty: 2 }],
    ['xfire', { kills: 25, difficulty: 2 }],
    ['quickfire', { kills: 30, difficulty: 2 }],
    ['trade', { kills: 10, difficulty: 2 }],
    ['retake', { kills: 15, difficulty: 2 }],
    ['dm', { kills: 30, difficulty: 2 }],
  ],
  advanced: [
    ['rapid', { kills: 30, difficulty: 3 }],
    ['blitz', { kills: 40, difficulty: 4 }],
    ['transfer', { kills: 30, difficulty: 3 }],
    ['stoppush', { kills: 5, difficulty: 3 }],
    ['clutch', { kills: 10, difficulty: 3 }],
    ['retake', { kills: 20, difficulty: 4 }],
    ['dm', { kills: 40, difficulty: 4, headshots: true }],
  ],
};

export function warmupCourse(map: string, level: WarmupCourseLevel, maps: readonly WarmupMap[], name: string): WarmupRoutine {
  const found = maps.find((m) => m.name === map);
  const drills = COURSES[level]
    .filter(([type]) => !found || warmupMapFits(type, found))
    .map(([type, extra]) => warmupDrill(type, map, extra));
  return { id: `course-${map}-${level}`, name, finish: 'menu', drills };
}

// ---------------------------------------------------------------------------
// The coach's routine: after a match the coach says what to work on
// (match_coach.cpp); this turns that into drills, on the map that was played
// when the modes have data for it.

const COACH_MODES: Record<string, ReadonlyArray<[WarmupDrillType, Partial<WarmupDrill>]>> = {
  openingWinPct: [['prefire', { kills: 25 }], ['duels', { kills: 15 }]],
  tradedDeathPct: [['trade', { kills: 12 }]],
  tradeKillPct: [['trade', { kills: 15 }]],
  missedTrades: [['trade', { kills: 15 }]],
  adr: [['quickfire', { kills: 30 }], ['nadr', { kills: 8 }]],
  kast: [['clutch', { kills: 10 }], ['trade', { kills: 10 }]],
  unusedUtility: [['stoppush', { kills: 5 }], ['nadr', { kills: 8 }]],
  utilityAdr: [['nadr', { kills: 10, variant: 'fire' }], ['stoppush', { kills: 4 }]],
  enemiesPerFlash: [['nadr', { kills: 10, variant: 'flash' }]],
  teamPerFlash: [['nadr', { kills: 8, variant: 'flash' }]],
  teamBlindDeaths: [['nadr', { kills: 8, variant: 'flash' }]],
  crosshairDegrees: [['prefire', { kills: 30 }], ['angles', { kills: 25 }]],
  counterStrafe: [['repeek', { kills: 20 }], ['duels', { kills: 20 }]],
  headshotPct: [['pop', { kills: 40, variant: 'headshot' }], ['dm', { kills: 25, headshots: true }]],
  sprayAccuracy: [['recoil', { kills: 120 }], ['transfer', { kills: 25 }]],
  reactionMs: [['quickfire', { kills: 30 }], ['blitz', { kills: 30 }]],
  clutchWinPct: [['clutch', { kills: 12 }]],
  weakT: [['prefire', { side: 't', kills: 25 }], ['rapid', { side: 't', kills: 25 }]],
  weakCT: [['quickfire', { side: 'ct', kills: 25 }], ['retake', { kills: 15 }]],
  deathSpot: [['angles', { kills: 25 }]],
  damageUnfinished: [['transfer', { kills: 25 }]],
  swing: [['xfire', { kills: 25 }]],
};

/**
 * A routine from what the coach said: a short deathmatch to get going, then
 * the modes for the focus first and the other things to work on after it. At
 * most six drills. Empty when the coach gave nothing that a mode helps with.
 */
export function warmupCoachRoutine(
  focus: string,
  work: readonly string[],
  map: string,
  maps: readonly WarmupMap[],
  name: string,
): WarmupRoutine | null {
  const order = [focus, ...work.filter((id) => id !== focus)].filter((id) => id && COACH_MODES[id]);
  if (order.length === 0) return null;
  const drills: WarmupDrill[] = [warmupDrill('dm', warmupPickMap('dm', map, maps), { kills: 20 })];
  const seen = new Set<string>(['dm']);
  for (const id of order) {
    for (const [type, extra] of COACH_MODES[id] ?? []) {
      if (drills.length >= 6) break;
      const key = `${type}:${extra.variant ?? ''}:${extra.side ?? ''}`;
      if (seen.has(key)) continue;
      const where = warmupPickMap(type, map, maps);
      if (!where) continue;
      seen.add(key);
      drills.push(warmupDrill(type, where, extra));
    }
  }
  if (drills.length < 2) return null;
  return { id: `mine-${Date.now().toString(36)}`, name, finish: 'menu', drills };
}

/**
 * 22 Dec 2026, the personal coach: a routine from the drills its points link
 * ("trade", "nadr:flash"), on the map that was played. A short deathmatch
 * first, then each drill once, at most six. Empty when none can be played.
 */
const DRILL_KILLS: Partial<Record<WarmupDrillType, number>> = {
  dm: 20, prefire: 25, duels: 15, trade: 15, nadr: 8, awphold: 15, quickscope: 20, repeek: 20,
  retake: 15, clutch: 10, defender: 15, stoppush: 5, xfire: 25, angles: 25, transfer: 25,
};

export function warmupRoutineFromDrills(
  drillIds: readonly string[],
  map: string,
  maps: readonly WarmupMap[],
  name: string,
): WarmupRoutine | null {
  const drills: WarmupDrill[] = [warmupDrill('dm', warmupPickMap('dm', map, maps), { kills: 20 })];
  const seen = new Set<string>(['dm:']);
  for (const id of drillIds) {
    if (drills.length >= 6) break;
    const [typeText, variant = ''] = id.split(':');
    const type = typeText as WarmupDrillType;
    if (!(type in DRILL_KILLS) || seen.has(`${type}:${variant}`)) continue;
    const where = warmupPickMap(type, map, maps);
    if (!where) continue;
    seen.add(`${type}:${variant}`);
    drills.push(warmupDrill(type, where, { kills: DRILL_KILLS[type] ?? 15, ...(variant ? { variant } : {}) }));
  }
  if (drills.length < 2) return null;
  return { id: `mine-${Date.now().toString(36)}`, name, finish: 'menu', drills };
}

// ---------------------------------------------------------------------------
// Share codes.

const PREFIX = 'CSWR-';
// The format's number travels inside the code, not in its name. A code made by
// a newer launcher in a later format is refused here instead of being misread.
const FORMAT = 1;
const MAX_DRILLS = 12;
// New layouts only ever go on the end, so older codes keep their meaning.
// New ones only ever go on the end, so older share codes keep their meaning.
const VARIANTS = ['', 'A', 'B', 'grid', 'micro', 'wide', 'headshot', 'all', 'smoke', 'fire', 'flash', 'he',
  'step3', 'step5', 'step8', 'step10', 'step15', 'stand', 'walk'];

/**
 * A drill of one of the two old routines that became ways to play Bot
 * Deathmatch (20 Dec 2026), as Bot Deathmatch with the matching choice. Saved
 * routines and share codes keep the old names and still play the same way.
 */
export function warmupCombined(d: WarmupDrill): WarmupDrill {
  if (d.type === 'walkdm') return { ...d, type: 'dm', variant: 'walk' };
  if (d.type === 'ladder') return { ...d, type: 'dm', variant: /^step\d+$/.test(d.variant ?? '') ? d.variant : 'step5' };
  return d;
}

/** The other way round, for share codes, so a launcher from before still reads them. */
function oldName(d: WarmupDrill): [WarmupDrillType, string] {
  const v = d.variant ?? '';
  if (d.type === 'dm' && v === 'walk') return ['walkdm', ''];
  if (d.type === 'dm' && v.startsWith('step')) return ['ladder', v];
  if (d.type === 'dm') return ['dm', ''];
  return [d.type, v];
}

function whole(value: unknown, low: number, high: number, fallback: number): number {
  const n = Math.round(Number(value));
  return Number.isFinite(n) ? Math.max(low, Math.min(high, n)) : fallback;
}

/**
 * Whether a routine code leaves drills out: My movements drills point at a
 * movement on this PC, so they are shared with the movement's own code
 * (CSWM-, made by the launcher) instead (22 Dec 2026).
 */
export function warmupShareLeavesOut(routine: WarmupRoutine): boolean {
  return routine.drills.some((d) => d.type === 'mymove' || !!d.move);
}

/** The routine as one line of text. */
export function warmupShareCode(routine: WarmupRoutine): string {
  const drills = routine.drills.filter((d) => d.type !== 'mymove').map((d) => [
    oldName(d)[0],
    d.map,
    d.weapon.replace(/^weapon_/, ''),
    d.goal === 'time' ? 1 : 0,
    d.kills,
    d.seconds,
    (d.headshots ? 1 : 0) + (d.offset ? 2 : 0) + (d.noReload ? 4 : 0),
    d.bots,
    d.difficulty,
    d.side === 't' ? 1 : d.side === 'ct' ? 2 : 0,
    Math.max(0, VARIANTS.indexOf(oldName(d)[1])),
  ]);
  const text = JSON.stringify([routine.name, routine.finish === 'stay' ? 1 : 0, drills, FORMAT]);
  let binary = '';
  new TextEncoder().encode(text).forEach((byte) => {
    binary += String.fromCharCode(byte);
  });
  return PREFIX + btoa(binary).replace(/\+/g, '-').replace(/\//g, '_').replace(/=+$/, '');
}

/** A drill type from a code or a saved routine, with the names the first routines used. */
export function warmupKnownType(raw: unknown): WarmupDrillType | null {
  const name = raw === 'spray' ? 'recoil' : raw === 'utility' ? 'nadr' : String(raw ?? '');
  return WARMUP_TYPES.find((known) => known === name) ?? null;
}

/** The routine a share code holds, or null when the text is not a code this launcher can use. */
export function warmupFromShareCode(code: string): WarmupRoutine | null {
  const trimmed = code.trim();
  if (!trimmed.startsWith(PREFIX) || trimmed.length > 6000) return null;
  try {
    const packed = trimmed.slice(PREFIX.length).replace(/-/g, '+').replace(/_/g, '/');
    const binary = atob(packed + '==='.slice((packed.length + 3) % 4));
    const bytes = Uint8Array.from(binary, (c) => c.charCodeAt(0));
    const parsed: unknown = JSON.parse(new TextDecoder().decode(bytes));
    if (!Array.isArray(parsed) || !Array.isArray(parsed[2])) return null;
    if (parsed[3] !== undefined && Number(parsed[3]) !== FORMAT) return null;
    const list = parsed[2] as unknown[];
    if (list.length === 0 || list.length > MAX_DRILLS) return null;
    const drills: WarmupDrill[] = [];
    for (const raw of list) {
      if (!Array.isArray(raw)) return null;
      const type = warmupKnownType(raw[0]);
      const map = String(raw[1] ?? '');
      if (!type || !/^(de|cs)_[a-z0-9_]{1,44}$/.test(map)) return null;
      const mode = warmupMode(type);
      const weapon = WARMUP_WEAPONS.find(([id]) => id === `weapon_${String(raw[2] ?? '')}`);
      const flags = whole(raw[6], 0, 7, 0);
      const side = whole(raw[9], 0, 2, 0);
      drills.push(warmupCombined({
        type,
        map,
        weapon: mode.gun === 'awp' ? 'weapon_awp' : weapon ? weapon[0] : '',
        goal: Number(raw[3]) === 1 ? 'time' : 'kills',
        kills: whole(raw[4], 1, 500, mode.kills),
        seconds: whole(raw[5], 30, 3600, 180),
        headshots: (flags & 1) !== 0,
        offset: (flags & 2) !== 0,
        noReload: (flags & 4) !== 0,
        bots: whole(raw[7], 1, type === 'dm' || type === 'ladder' || type === 'walkdm' ? 15 : 10, mode.bots ? mode.bots[2] : 6),
        difficulty: whole(raw[8], 0, 4, 2),
        side: side === 1 ? 't' : side === 2 ? 'ct' : 'any',
        variant: VARIANTS[whole(raw[10], 0, VARIANTS.length - 1, 0)] ?? '',
      }));
    }
    const name = String(parsed[0] ?? '').replace(/[^A-Za-z0-9 _-]/g, '').slice(0, 40).trim();
    return {
      id: `mine-${Date.now().toString(36)}`,
      name: name || 'Warm-up',
      finish: Number(parsed[1]) === 1 ? 'stay' : 'menu',
      drills,
    };
  } catch {
    return null;
  }
}
