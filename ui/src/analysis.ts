import type { MessageKey } from './i18n/catalog';

/**
 * Match analysis (4 Oct 2026): the figures read out of a match recording by
 * the reader on the game server box (plugin/tools/demo-stats) and stored by
 * the host (match_analysis.cpp). The shapes here are that reader's output.
 *
 * Every percentage is 0 to 100. A figure with nothing behind it (no flashes
 * thrown, too few rifle shots) is simply absent, and is shown as a dash.
 */

export type Metrics = Record<string, number | undefined>;

export interface AnalysisKill {
  /** Seconds since the round went live. */
  t: number;
  killer?: string;
  victim: string;
  assister?: string;
  weapon: string;
  hs?: boolean;
  wallbang?: boolean;
  smoke?: boolean;
  noscope?: boolean;
  blind?: boolean;
  flashAssist?: boolean;
  opening?: boolean;
  trade?: boolean;
  teamKill?: boolean;
  killerSide?: 'T' | 'CT';
  kx: number;
  ky: number;
  kz?: number;
  vx: number;
  vy: number;
  vz: number;
  /** Where the killer and the victim stood, by the map's own place names. */
  kp?: string;
  vp?: string;
  /** How far the kill moved the killer's team towards winning the round, 0 to 1. */
  swing: number;
}

export interface AnalysisRoundPlayer {
  side: 'T' | 'CT';
  k: number;
  d: number;
  a: number;
  dmg: number;
  survived: boolean;
  equip: number;
  swing: number;
  cr?: Record<string, number>;
}

export interface AnalysisRound {
  n: number;
  winner: 'T' | 'CT';
  /** 0 or 1: which of the two teams took the round. */
  winTeam: number;
  reason: 'kills' | 'bomb' | 'defuse' | 'time' | 'surrender' | 'other';
  seconds: number;
  tEquip: number;
  ctEquip: number;
  tBuy: 'pistol' | 'eco' | 'force' | 'full';
  ctBuy: 'pistol' | 'eco' | 'force' | 'full';
  /** Which team was on the T side this round. */
  tTeam: number;
  /** How much the round mattered to the match: 1 is an average round (reader version 8 on). */
  weight?: number;
  planted?: boolean;
  site?: string;
  kills: AnalysisKill[];
  /** Absent from an analysis made by the first reader. */
  nades?: AnalysisNade[];
  players: Record<string, AnalysisRoundPlayer>;
}

export interface AnalysisWeapon {
  weapon: string;
  kills: number;
  headshots: number;
  shots: number;
  hits: number;
  damage: number;
}

export interface AnalysisClutch {
  round: number;
  against: number;
  won: boolean;
  kills: number;
}

export interface AnalysisPlayer {
  steamId: string;
  name: string;
  bot?: boolean;
  team: number;
  metrics: Metrics;
  t: Metrics;
  ct: Metrics;
  weapons: AnalysisWeapon[];
  clutches: AnalysisClutch[];
  review?: AnalysisReview[];
  highlight?: AnalysisHighlight;
  versus?: Record<string, number>;
}

export interface AnalysisTeam {
  name: string;
  score: number;
  startSide: 'T' | 'CT';
  players: string[];
}

export interface MatchAnalysisBody {
  version: number;
  map: string;
  tickRate: number;
  partial?: boolean;
  warnings?: string[];
  rounds: AnalysisRound[];
  teams: AnalysisTeam[];
  players: AnalysisPlayer[];
}

/** matches/analysis. `state` says why there is none: still coming, or never. */
export interface MatchAnalysisResult {
  ok: boolean;
  state?: 'pending' | 'none';
  community?: Community;
  hasReplay?: boolean;
  analysis?: MatchAnalysisBody;
  /** The after-match coach for each player, by Steam id (2 Nov 2026, match_coach.cpp). */
  coach?: Record<string, Coach>;
}

/** One moment the coach points at: the round and seconds since it went live. */
export interface CoachMoment {
  round: number;
  t: number;
}

/**
 * One thing the coach says. `id` names the figure (openingWinPct, adr,
 * teamKill, weakT ...); `better` is "better than this many in 10" maps by
 * players of the same rank (or everyone), -1 when unknown. For figures that
 * are "count of total" (opening duels won and so on) count and total say so.
 * For weakT and weakCT, value is the weaker side's rating and count the
 * stronger side's in hundredths.
 */
export interface CoachPoint {
  id: string;
  value: number;
  better: number;
  count?: number;
  total?: number;
  moments: CoachMoment[];
  /** 18 Nov 2026 (coach version 2): the player's own average over their recent maps. */
  usual?: number;
  /** The goal for the next match (things to work on). */
  target?: number;
  /** How many rounds were behind this point, and how many of them the team lost. */
  rounds?: number;
  lostRounds?: number;
  /** 'T' or 'CT' when the point is about one side only. */
  side?: string;
  /** Where on the map it kept happening, by the map's own place name ("BombsiteA"). */
  where?: { place: string; count: number; of: number };
}

/** One line of the coach's opening words: formUp, bestInMaps, topOfTeam, notConverted ... */
export interface CoachStory {
  id: string;
  value: number;
  other: number;
  count: number;
  total: number;
}

export interface CoachKeyRound {
  round: number;
  t: number;
  kills: number;
  damage: number;
  equip: number;
  won: boolean;
  /** Worst round only: diedFirst, noDamage, alone, down. */
  why?: string;
}

/**
 * 22 Dec 2026, the personal coach (coach version 3, match_coach_personal.cpp):
 * the role on each side, as the player set it and as the coach sees it.
 * kind: set (the player picked it), map (clear this map), main (10 of the
 * last 15 maps), leaning (5 to 9 maps), flex (two roles), allround.
 */
export interface CoachRoleLine {
  side: 'T' | 'CT';
  role: string;
  kind: string;
  other?: string;
  /** The window's role when this map's role differed from it. */
  usual?: string;
  /** The role the player set ('' when they let the coach work it out). */
  set?: string;
  /** What the coach thinks they play: always shown next to a role they set. */
  seen: string;
  /** How many of their maps the window was made of. */
  maps: number;
}

/** One personal point: a fix ranked by the rounds it cost, a praise, or a team kill. */
export interface CoachPersonalPoint {
  id: string;
  kind: 'fix' | 'praise' | 'teamKill' | 'aim';
  side: string;
  role: string;
  /** The tip's key after coach.tip. (the role's own wording). */
  tip: string;
  /** About how many rounds it cost. */
  value: number;
  habit?: boolean;
  habitMaps?: number;
  habitOf?: number;
  count: number;
  moment: CoachMoment;
  place?: string;
  /** The moment sentence's key after coach.moment. */
  what: string;
  moments: CoachMoment[];
  /** A warm-up drill: "type" or "type:variant". */
  drill?: string;
  before?: number;
  now?: number;
  /** Praise: own, lobby, round (a good round), or the group it was measured against ("T|entry|B"). */
  group?: string;
  /** Coach check (22 Dec 2026): numbers for the lines ({m} of your {n} ...). */
  vals?: Record<string, number>;
  /** Proof lines, keys after coach.proof. ("That was 3 of your 7 first duels."). */
  proof?: string[];
  /** The same point as last map: one line, the tip is not repeated. */
  still?: boolean;
}

export interface Coach {
  ok: boolean;
  /** Version 3: the personal coach. */
  roles?: CoachRoleLine[];
  igl?: boolean;
  points?: CoachPersonalPoint[];
  /** Coach check: short, nothing, noClear or rough (coach.note.<note>). */
  note?: string;
  /** Asked after 5 maps where the role they set and what they play disagree. */
  roleCheck?: { side: 'T' | 'CT'; set: string; seen: string; maps: number };
  /** 2 for the rebuilt coach (18 Nov 2026); absent from the first one. */
  version?: number;
  verdict?: 'great' | 'good' | 'average' | 'tough' | 'rough';
  rating?: number;
  ratingBetter?: number;
  /** The rank letter the player was measured against, or '' for everyone. */
  against?: string;
  rounds?: number;
  good?: CoachPoint[];
  work?: CoachPoint[];
  /** How many of the player's own earlier maps "usual" is made of, and their usual and best rating. */
  formMaps?: number;
  usualRating?: number;
  bestRating?: number;
  /** 1 = best rating on the team. */
  teamPlace?: number;
  teamSize?: number;
  story?: CoachStory[];
  /** The id of the work point to fix first. */
  focus?: string;
  /** The practice plan. minutes 0: something to do in the next match. */
  drills?: Array<{ id: string; minutes: number }>;
  /** How the player did on the focus the coach gave them on their previous map. */
  followUp?: {
    id: string;
    before: number;
    now: number;
    target?: number;
    state: 'met' | 'better' | 'same' | 'worse';
    /** Version 3: before and now are shares (show them as "in 10"). */
    share?: boolean;
  };
  bestRound?: CoachKeyRound;
  worstRound?: CoachKeyRound;
}

export interface PlayerAnalysisMap {
  matchId: string;
  map: string;
  at: number;
  rounds: number;
  kills: number;
  deaths: number;
  won: boolean;
  rating?: number;
  adr?: number;
  kast?: number;
  /** Every other figure the host keeps for the map, by its key. */
  [key: string]: string | number | boolean | undefined;
}

/** profile/analysis: a player's last maps, their average and the community's. */
export interface PlayerAnalysisResult {
  ok: boolean;
  /** Which maps these are (14 Nov 2026): '5v5', 'wingman', or 'all' together. Absent from older hosts. */
  mode?: '5v5' | 'wingman' | 'all';
  maps?: number;
  you?: Metrics;
  community?: Community;
  recent?: PlayerAnalysisMap[];
  byMap?: PlayerMapLine[];
  /** Counts behind the playstyle and the timings, added up over the same maps. */
  style?: Metrics;
  /** The same counts for everybody over the last 30 days. */
  communityStyle?: Metrics;
  /** Names for the Steam ids the counts mention (teammates and rivals). */
  people?: Record<string, string>;
  /**
   * The same as `community`, for the players of this player's own rank letter
   * only ("tier" inside it is the letter). Absent while they are in placements.
   */
  rank?: Community;
  /** The same as `communityStyle`, for that rank letter only. */
  rankStyle?: Metrics;
}

/** The player's own coach role ('' = let the coach work it out) and the coach's suggestion for each side. */
export interface CoachRoleChoice {
  t: string;
  ct: string;
  igl: boolean;
  maps: number;
  seenT?: { role: string; kind: string; other: string };
  seenCT?: { role: string; kind: string; other: string };
}

/** The rank letter a `rank` block is for ("A" to "E"), or '' when there is none. */
export function rankLetter(rank: Community | undefined): string {
  const tier = (rank as { tier?: unknown } | undefined)?.tier;
  return typeof tier === 'string' ? tier : '';
}

export interface MetricDef {
  key: string;
  label: MessageKey;
  unit: '' | '%' | 'ms' | '°' | 's' | '$';
  digits: number;
  /** Whether a bigger number is the better one. */
  better: 'high' | 'low';
}

const def = (
  key: string,
  unit: MetricDef['unit'],
  digits: number,
  better: MetricDef['better'] = 'high',
): MetricDef => ({
  key,
  label: `an.m.${key}` as MessageKey,
  unit,
  digits,
  better,
});

export const OVERALL_METRICS: MetricDef[] = [
  def('rating', '', 2),
  def('adr', '', 0),
  def('kast', '%', 0),
  def('swing', '', 1),
  def('headshotPct', '%', 0),
  def('survivedPct', '%', 0),
];

export const AIM_METRICS: MetricDef[] = [
  def('accuracy', '%', 0),
  def('spottedAccuracy', '%', 0),
  def('headAccuracy', '%', 0),
  def('sprayAccuracy', '%', 0),
  def('counterStrafe', '%', 0),
  def('reactionMs', 'ms', 0, 'low'),
  def('crosshairDegrees', '°', 1, 'low'),
];

export const UTILITY_METRICS: MetricDef[] = [
  def('enemiesPerFlash', '', 2),
  def('blindPerFlash', 's', 1),
  def('teamPerFlash', '', 2, 'low'),
  def('damagePerHe', '', 0),
  def('utilityAdr', '', 1),
  def('unusedUtility', '$', 0, 'low'),
];

export const DUEL_METRICS: MetricDef[] = [
  def('openingWinPct', '%', 0),
  def('openingAttemptPct', '%', 0),
  def('tradeKillPct', '%', 0),
  def('tradedDeathPct', '%', 0),
  def('clutchWinPct', '%', 0),
];

export const ALL_METRICS: MetricDef[] = [...OVERALL_METRICS, ...AIM_METRICS, ...UTILITY_METRICS, ...DUEL_METRICS];

export function formatMetric(metric: MetricDef, value: number | undefined): string {
  if (value === undefined || !Number.isFinite(value)) {
    return '—';
  }
  const text = value.toFixed(metric.digits);
  if (metric.unit === '$') return `$${text}`;
  if (metric.unit === 'ms') return `${text} ms`;
  if (metric.key === 'swing' && value > 0) return `+${text}`;
  return `${text}${metric.unit}`;
}

/**
 * How far above or below the comparison a figure is, as a share of it:
 * positive is better, whichever way round the figure runs. Null when either
 * side is missing or the comparison is zero.
 */
export function standing(metric: MetricDef, value: number | undefined, compare: number | undefined): number | null {
  if (value === undefined || compare === undefined || !Number.isFinite(value) || !Number.isFinite(compare)) {
    return null;
  }
  // Swing is centred on zero, so it is compared by plain difference (in
  // points of round swing) against a typical spread of five.
  if (metric.key === 'swing') {
    return (value - compare) / 5;
  }
  if (Math.abs(compare) < 1e-9) {
    return null;
  }
  const share = (value - compare) / Math.abs(compare);
  return metric.better === 'high' ? share : -share;
}

/* --- Round two (4 Oct 2026): grenades, moments, replay, rankings ---------- */

export interface AnalysisNade {
  type: 'flash' | 'he' | 'smoke' | 'fire' | 'decoy';
  by: string;
  side: 'T' | 'CT';
  /** Thrown, seconds since the round went live. */
  t: number;
  x0: number;
  y0: number;
  z0: number;
  /** Went off (absent when the recording never saw it land). */
  t1?: number;
  x: number;
  y: number;
  z: number;
  /** How long the smoke or fire lasted. */
  seconds?: number;
  enemies?: number;
  mates?: number;
  blind?: number;
  damage?: number;
}

/** A moment worth another look: a mistake, or (good) a highlight. */
export interface AnalysisReview {
  round: number;
  t: number;
  kind:
    | 'teamFlash'
    | 'teamKill'
    | 'teamDamage'
    | 'unusedUtility'
    | 'isolatedDeath'
    | 'multiKill'
    | 'clutchWon'
    | 'wallbang'
    | 'smokeKill'
    | 'noScope';
  good?: boolean;
  n?: number;
  other?: string;
}

/** A player's best moment of the map. Times are seconds into the round. */
export interface AnalysisHighlight {
  round: number;
  from: number;
  to: number;
  kills: number;
  kind: 'ace' | 'multiKill' | 'clutch';
  versus?: number;
  score: number;
  /** The headline for the clip's title card ("HEADSHOT FRENZY", "4K"). Reader version 5 and later. */
  title?: string;
  /** Up to three short extras under it ("3 headshots", "AK-47"). */
  tags?: string[];
}

export interface ReplayPlayer {
  id: string;
  side: 'T' | 'CT';
  first: number;
  /** First value, then the change each frame. */
  x: number[];
  y: number[];
  z?: number[];
  /** Steps of 3 degrees. */
  yaw: number[];
  hp: Array<[number, number]>;
  weapon: Array<[number, string]>;
  blind: Array<[number, number]>;
}

export interface ReplayNade {
  type: AnalysisNade['type'];
  by: string;
  first: number;
  path: number[];
}

export interface ReplayRound {
  n: number;
  frames: number;
  endsAt: number;
  players: ReplayPlayer[];
  nades: ReplayNade[];
  /** [frame, kind, a, b]; see the reader (0 carried, 1 lying, 2 planted, 3 defused, 4 exploded). */
  bomb: Array<[number, number, number, number]>;
}

export interface ReplayBody {
  version: number;
  map: string;
  perSecond: number;
  rounds: ReplayRound[];
}

/** matches/replay. */
export interface ReplayResult {
  ok: boolean;
  replay?: ReplayBody;
}

/** profile/perks. */
export interface Perks {
  staff: boolean;
  supporter: boolean;
  role: string;
  /**
   * 7 Oct 2026: who may make highlight clips, as the owners have it switched
   * (Admin, Donator perks), and the answer for this account. A launcher from
   * before the switch sends neither; then it is staff and members.
   */
  clips?: 'members' | 'daily' | 'everyone' | 'off';
  mayClip?: boolean;
  /**
   * 19 Nov 2026, free and paid limits. `member` is staff or a membership.
   * Each lock in `limits` is already worked out for this account: true only
   * when it applies to them. An older launcher or host sends none, and then
   * nothing is locked.
   */
  member?: boolean;
  limits?: PerkLimits;
  /** Clips this account can still make today: -1 as many as they like. */
  clipsLeft?: number;
}

export interface PerkLimits {
  /** The 2D replay is locked for matches older than replayHours (0: all). */
  replay: boolean;
  replayHours: number;
  /** The Stats page's deeper tabs are locked. */
  stats: boolean;
  /** Only the verdict and the focus of the coach are shown. */
  coach: boolean;
  /** Clips a day for players without a membership. */
  freeClips: number;
}

export interface PlayerMapLine {
  map: string;
  played: number;
  won: number;
  rating?: number;
  adr?: number;
  kast?: number;
  tRating?: number;
  ctRating?: number;
}

/** The community's spread of one figure: the values 10%, 20% ... 90% fall below. */
export type Deciles = Record<string, number[] | undefined>;

/** The community block as the host sends it: averages, plus the spread. */
export type Community = { [key: string]: number | Deciles | undefined } & { deciles?: Deciles };

/** Just the averages out of a community block. */
export function communityAverages(community: Community | undefined): Metrics {
  const out: Metrics = {};
  for (const [key, value] of Object.entries(community ?? {})) {
    if (typeof value === 'number') out[key] = value;
  }
  return out;
}

/**
 * What share of player maps a value beats, 0 to 100, read off the community
 * spread; null when there is no spread yet. For a figure where lower is
 * better the share is turned round, so a bigger answer is always better.
 */
export function beats(metric: MetricDef, value: number | undefined, deciles: Deciles | undefined): number | null {
  const spread = deciles?.[metric.key];
  if (value === undefined || !Number.isFinite(value) || !spread || spread.length !== 9) {
    return null;
  }
  let below = 5;
  for (let i = 0; i < 9; i++) {
    if (value >= spread[i]!) below = 10 * (i + 1) + 5;
  }
  if (value < spread[0]!) below = 5;
  const share = Math.min(95, below);
  return metric.better === 'high' ? share : 100 - share;
}

/** Seconds as m:ss. */
export function clock(seconds: number): string {
  const whole = Math.max(0, Math.floor(seconds));
  return `${Math.floor(whole / 60)}:${String(whole % 60).padStart(2, '0')}`;
}

/** clips/make and clips/status: how the video clip of a highlight is going. */
export interface ClipStatus {
  state: 'idle' | 'working' | 'filming' | 'encoding' | 'done' | 'failed';
  message: string;
  /** The finished video, or the folder of pictures when there is no encoder. */
  file: string;
  /** How far along the filming is, 0 to 100. */
  percent?: number;
}

/* --- Good, alright, bad (4 Oct 2026, late) --------------------------------
 * Every figure is coloured the same way wherever it is shown: green for a
 * good one, blue for an alright one, red for a poor one. The headline figures
 * have fixed lines (the same ones on every scoreboard, so a 1.20 rating is
 * green whoever is looking); the rest are judged against the community. */

export type Grade = 'good' | 'ok' | 'bad';

/** [poor below this, good from this]. For figures where higher is better. */
const GRADE_LINES: Record<string, [number, number]> = {
  rating: [0.9, 1.1],
  tRating: [0.9, 1.1],
  ctRating: [0.9, 1.1],
  adr: [65, 85],
  tAdr: [65, 85],
  ctAdr: [65, 85],
  kast: [62, 74],
  swing: [-1, 1],
  headshotPct: [30, 50],
  kd: [0.85, 1.15],
};

/**
 * Figures that say HOW somebody plays, not how well: they are never coloured.
 * Being in the opening duel a lot is a style (an entry player), not a merit.
 */
export const PLAIN_FIGURES: ReadonlySet<string> = new Set(['openingAttemptPct']);

export function grade(
  metric: MetricDef,
  value: number | undefined,
  deciles?: Deciles,
  compare?: number,
): Grade | null {
  if (value === undefined || !Number.isFinite(value) || PLAIN_FIGURES.has(metric.key)) return null;
  const lines = GRADE_LINES[metric.key];
  if (lines) {
    return value < lines[0] ? 'bad' : value >= lines[1] ? 'good' : 'ok';
  }
  const share = beats(metric, value, deciles);
  if (share !== null) {
    return share >= 65 ? 'good' : share <= 35 ? 'bad' : 'ok';
  }
  const lead = standing(metric, value, compare);
  if (lead !== null) {
    return lead > 0.1 ? 'good' : lead < -0.1 ? 'bad' : 'ok';
  }
  return null;
}

/** The class that colours a figure by its grade ('' when it has none). */
export function gradeClass(value: Grade | null): string {
  return value ? ` grade--${value}` : '';
}

/** A won-against-lost pair such as opening duels: ahead, level or behind. */
export function gradePair(won: number | undefined, lost: number | undefined): Grade | null {
  if (won === undefined || lost === undefined || won + lost === 0) return null;
  return won > lost ? 'good' : won < lost ? 'bad' : 'ok';
}

/* --- Gains and losses ------------------------------------------------------ */

/**
 * How a figure has moved: the average of the newest maps against the average
 * of the ones before them. `recent` is newest first, as the host sends it.
 * Null when there are too few maps to say.
 */
export function trend(
  recent: Array<Record<string, unknown>> | undefined,
  key: string,
): { latest: number; earlier: number; change: number; n: number } | null {
  const values = (recent ?? [])
    .map((entry) => entry[key])
    .filter((value): value is number => typeof value === 'number' && Number.isFinite(value));
  const n = Math.min(5, Math.floor(values.length / 2));
  if (n < 2) return null;
  const mean = (list: number[]) => list.reduce((sum, value) => sum + value, 0) / list.length;
  const latest = mean(values.slice(0, n));
  const earlier = mean(values.slice(n));
  return { latest, earlier, change: latest - earlier, n };
}

/* --- Playstyle and timings -------------------------------------------------
 * The host adds up plain counts over the player's maps (match_analysis.cpp,
 * style_counts); the dividing is done here. */

/** How many 15 second slices of the round kills and deaths are sorted into. */
export const TIME_SLICES = 7;
/** Rounds needed before a playstyle is named. */
export const STYLE_MIN_ROUNDS = 40;

export interface StyleFigures {
  maps: number;
  rounds: number;
  /** Seconds into the round of the first kill or death the player is part of. */
  firstFight?: number;
  tFirstFight?: number;
  ctFirstFight?: number;
  deathTime?: number;
  killTime?: number;
  /** Shares are 0 to 1. */
  awpShare?: number;
  tOpening?: number;
  ctOpening?: number;
  isolatedShare?: number;
  lastAliveShare?: number;
  lateKillShare?: number;
  utilityPerRound?: number;
  flashAssistsPerMap?: number;
  tradeShare?: number;
  spotShare?: number;
  tSurvived?: number;
  ctSurvived?: number;
  /** Average distance to the nearest living teammate, in game units (reader version 5 on). */
  tMateDist?: number;
  ctMateDist?: number;
  /** How many of the maps have the true first contact (first damage) rather than the first kill or death. */
  exactMaps: number;
  killSlices: number[];
  deathSlices: number[];
  weapons: { rifle: number; awp: number; smg: number; pistol: number; other: number };
}

export function styleFigures(style: Metrics | undefined): StyleFigures {
  const n = (key: string) => {
    const value = style?.[key];
    return typeof value === 'number' && Number.isFinite(value) ? value : 0;
  };
  const div = (a: number, b: number) => (b > 0 ? a / b : undefined);
  const slices = (prefix: string) => Array.from({ length: TIME_SLICES }, (_, i) => n(`${prefix}${i}`));
  return {
    maps: n('maps'),
    rounds: n('rounds'),
    firstFight: div(n('firstSum'), n('firstN')),
    tFirstFight: div(n('tFirstSum'), n('tFirstN')),
    ctFirstFight: div(n('ctFirstSum'), n('ctFirstN')),
    deathTime: div(n('deathTimeSum'), n('deathsTimed')),
    killTime: div(n('killTimeSum'), n('killsTimed')),
    awpShare: div(n('awpKills'), n('killsTimed')),
    tOpening: div(n('tOpeningKills') + n('tOpeningDeaths'), n('tRounds')),
    ctOpening: div(n('ctOpeningKills') + n('ctOpeningDeaths'), n('ctRounds')),
    isolatedShare: div(n('tIsolatedDeaths'), n('tDeaths')),
    lastAliveShare: div(n('tLastAlive'), n('tRounds')),
    lateKillShare: div(n('tLateKills'), n('tKillsTimed')),
    utilityPerRound: div(n('flashesThrown') + n('smokesThrown') + n('heThrown') + n('firesThrown'), n('rounds')),
    flashAssistsPerMap: div(n('flashAssists'), n('maps')),
    tradeShare: div(n('tradeKills'), n('tradeChances')),
    spotShare: n('ctPlaceEvents') >= 5 ? div(n('ctPlaceTop'), n('ctPlaceEvents')) : undefined,
    tSurvived: div(n('tSurvived'), n('tRounds')),
    ctSurvived: div(n('ctSurvived'), n('ctRounds')),
    tMateDist: div(n('tMateDistSum'), n('tMateDistN')),
    ctMateDist: div(n('ctMateDistSum'), n('ctMateDistN')),
    exactMaps: n('exactMaps'),
    killSlices: slices('kb'),
    deathSlices: slices('db'),
    weapons: {
      rifle: n('rifleKills'),
      awp: n('awpKills'),
      smg: n('smgKills'),
      pistol: n('pistolKills'),
      other: n('otherKills') + n('sniperKills'),
    },
  };
}

export type RoleId = 'awper' | 'entry' | 'lurker' | 'anchor' | 'support';
export interface RoleFit {
  id: RoleId;
  /** 0 to 100: how well the player's maps fit this role. */
  score: number;
}

/**
 * How well the player fits each role, best first.
 *
 *   AWPer    a large share of their kills are with the AWP.
 *   Entry    on the T side they take the first fight of the round, and early.
 *   Lurker   on the T side they die away from the team, get kills late, and
 *            are often the last one alive.
 *   Anchor   on the CT side their fights are in one spot, they do not go
 *            looking for the first fight, and they stay alive.
 *   Support  they throw the most grenades, get flash assists, and trade the
 *            teammate who went in first.
 *
 * Each part is placed between a "not at all" figure and a "very much so"
 * figure; the lines were set from ordinary five against five play.
 *
 * With `others` (everybody's figures) and maps read by reader version 5, the
 * lurker also takes in how far from the team the player is on the T side,
 * against how far everybody else is: that is the plainest sign of a lurker.
 */
export function roleFits(figures: StyleFigures, others?: StyleFigures): RoleFit[] {
  const scale = (value: number | undefined, from: number, to: number) =>
    value === undefined ? 0 : Math.max(0, Math.min(1, (value - from) / (to - from)));
  const fits: RoleFit[] = [
    { id: 'awper', score: scale(figures.awpShare, 0.1, 0.45) },
    {
      id: 'entry',
      score: 0.65 * scale(figures.tOpening, 0.15, 0.35) + 0.35 * scale(figures.tFirstFight, 48, 24),
    },
    {
      id: 'lurker',
      score:
        0.35 * scale(figures.isolatedShare, 0.15, 0.45) +
        0.35 * scale(figures.lastAliveShare, 0.12, 0.32) +
        0.3 * scale(figures.lateKillShare, 0.2, 0.5),
    },
    {
      id: 'anchor',
      score:
        0.5 * scale(figures.spotShare, 0.25, 0.55) +
        0.25 * scale(figures.ctOpening, 0.3, 0.1) +
        0.25 * scale(figures.ctSurvived, 0.25, 0.5),
    },
    {
      id: 'support',
      score:
        0.4 * scale(figures.utilityPerRound, 1.2, 2.8) +
        0.25 * scale(figures.flashAssistsPerMap, 0.5, 3) +
        0.2 * scale(figures.tradeShare, 0.15, 0.45) +
        0.15 * scale(figures.tOpening, 0.25, 0.1),
    },
  ];
  if (figures.tMateDist !== undefined && others?.tMateDist !== undefined && others.tMateDist > 0) {
    const lurker = fits.find((fit) => fit.id === 'lurker')!;
    lurker.score = 0.6 * lurker.score + 0.4 * scale(figures.tMateDist / others.tMateDist, 1.0, 1.5);
  }
  return fits
    .map((fit) => ({ id: fit.id, score: Math.round(fit.score * 100) }))
    .sort((a, b) => b.score - a.score);
}

/* --- Skill ratings out of 100 (5 Oct 2026) ---------------------------------
 * Six parts of a player's game, each rated 0 to 100: aim, utility,
 * positioning, trading, opening duels and clutches.
 *
 * THE SCALE IS FIXED, NOT RELATIVE. 100 is the level of the very best pro
 * players (donk, ZywOo, m0NESY), not "the best player on CS:GO Project".
 * 0 is somebody who has only just started. A rating therefore does not move
 * because other players got better or worse, and an ordinary good player
 * sits somewhere in the middle, not near the top.
 *
 * Every figure that goes into a rating has two marks: a "floor" (worth 0) and
 * a "pro" mark (worth 100). The figure is placed between the two, and the
 * rating is the weighted average of its figures. A figure with nothing behind
 * it (no flashbangs thrown) is left out and the other weights are stretched.
 *
 * WHERE THE PRO MARKS COME FROM: they are measured, not guessed. 21 maps of
 * the 2023 Paris Major (the last CS:GO Major, the same version of the game as
 * ours: 578 rounds, 65 players from 13 teams, Challengers stage to grand final)
 * were put through OUR reader (plugin/tools/demo-stats), so a pro's figure
 * and a player's figure are measured in exactly the same way. Each pro mark
 * is the level the best quarter of those pros reach, so a typical Major pro
 * rates about 70 to 80 and the best of them about 100. A floor that real
 * pros fell below was lowered. The measured figures are in the project doc
 * "changes-2026-10-06-pro-marks-from-paris-major-demos". Every mark is in
 * SKILL_LINES below, in one place.
 */

export type SkillId = 'aim' | 'utility' | 'position' | 'trading' | 'opening' | 'clutch';

export interface SkillPart {
  label: MessageKey;
  /** Fills {n} in the label (the clutch rows: "1 against {n}"). */
  n?: number;
  /** The player's figure, written out; a dash when there is none. */
  value: string;
  /** The pro mark, written out. */
  pro: string;
  /** 0 to 100, or null when the player has no figure. */
  score: number | null;
  /** Drawn without a colour: too few tries behind it to call it good or bad. */
  plain?: boolean;
}

export interface SkillRating {
  id: SkillId;
  label: MessageKey;
  /** 0 to 100, or null when there is too little to go on. */
  score: number | null;
  parts: SkillPart[];
}

interface SkillLine {
  label: MessageKey;
  /** Worth 0. */
  floor: number;
  /** Worth 100: what the very best players manage. */
  pro: number;
  weight: number;
  read: (you: Metrics, count: (key: string) => number) => number | undefined;
  show: (value: number) => string;
}

const metricLine = (key: string, floor: number, pro: number, weight: number): SkillLine => {
  const metric = ALL_METRICS.find((entry) => entry.key === key)!;
  return {
    label: metric.label,
    floor,
    pro,
    weight,
    read: (you) => you[key],
    show: (value) => formatMetric(metric, value),
  };
};
/** a / b out of the plain counts, as a percentage; nothing under `least` of b. */
const shareLine = (
  label: MessageKey,
  a: string,
  b: string,
  least: number,
  floor: number,
  pro: number,
  weight: number,
): SkillLine => ({
  label,
  floor,
  pro,
  weight,
  read: (_you, count) => (count(b) >= least ? (count(a) * 100) / count(b) : undefined),
  show: (value) => `${Math.round(value)}%`,
});

const SKILL_LINES: Array<{ id: Exclude<SkillId, 'clutch'>; label: MessageKey; lines: SkillLine[] }> = [
  {
    id: 'aim',
    label: 'an.tab.aim',
    lines: [
      metricLine('spottedAccuracy', 22, 46, 0.2),
      metricLine('headAccuracy', 6, 21, 0.2),
      metricLine('crosshairDegrees', 12, 3.8, 0.2),
      metricLine('counterStrafe', 30, 72, 0.15),
      metricLine('reactionMs', 420, 155, 0.15),
      metricLine('sprayAccuracy', 6, 19, 0.1),
    ],
  },
  {
    id: 'utility',
    label: 'an.tab.utility',
    lines: [
      metricLine('enemiesPerFlash', 0.15, 0.65, 0.2),
      metricLine('blindPerFlash', 0.4, 2.1, 0.15),
      metricLine('damagePerHe', 1, 12, 0.15),
      metricLine('utilityAdr', 0.5, 6, 0.15),
      {
        label: 'st.style.f.utility',
        floor: 0.8,
        pro: 2.4,
        weight: 0.15,
        read: (_you, count) =>
          count('rounds') > 0
            ? (count('flashesThrown') + count('smokesThrown') + count('heThrown') + count('firesThrown')) / count('rounds')
            : undefined,
        show: (value) => value.toFixed(1),
      },
      metricLine('teamPerFlash', 0.6, 0.15, 0.1),
      metricLine('unusedUtility', 500, 190, 0.1),
    ],
  },
  {
    id: 'position',
    label: 'st.sec.position',
    lines: [
      shareLine('an.m.survivedPct', 'survived', 'rounds', 1, 15, 41, 0.45),
      shareLine('st.skill.p.diedFirst', 'openingDeaths', 'rounds', 1, 20, 7, 0.35),
      // Rare for anybody (the reader only counts a death as alone when two or
      // more teammates were alive and none was near), so it weighs least.
      shareLine('st.skill.p.isolated', 'isolatedDeaths', 'deaths', 10, 20, 2.5, 0.2),
    ],
  },
  {
    id: 'trading',
    label: 'st.skill.trading',
    lines: [
      shareLine('an.m.tradeKillPct', 'tradeKills', 'tradeChances', 8, 5, 21, 0.6),
      shareLine('an.m.tradedDeathPct', 'tradedDeaths', 'tradeableDeaths', 8, 10, 33, 0.4),
    ],
  },
  {
    id: 'opening',
    label: 'st.skill.opening',
    lines: [
      {
        label: 'an.m.openingWinPct',
        floor: 35,
        pro: 60,
        weight: 0.7,
        read: (_you, count) => {
          const duels = count('openingKills') + count('openingDeaths');
          return duels >= 8 ? (count('openingKills') * 100) / duels : undefined;
        },
        show: (value) => `${Math.round(value)}%`,
      },
      {
        label: 'st.skill.p.openKills',
        floor: 0.03,
        pro: 0.13,
        weight: 0.3,
        read: (_you, count) => (count('rounds') > 0 ? count('openingKills') / count('rounds') : undefined),
        show: (value) => value.toFixed(2),
      },
    ],
  },
];

/**
 * The share of clutches won that is worth 100, and the share worth 0:
 * 1 against 1, against 2 ... against 5.
 *
 * Duels are won and lost against the players in the same match, so in any
 * lobby half of the 1 against 1 clutches are won by somebody. The marks are
 * set so that such an ordinary share lands near the middle, and only a player
 * who wins far more than their share gets near 100.
 *
 * What the pros at the 2023 Paris Major actually won, between them, in the
 * 21 maps read: 41 of 65 (63%) 1 against 1, 18 of 111 (16%) 1 against 2,
 * 8 of 160 (5%) 1 against 3, 2 of 147 (1%) 1 against 4 and none of 95
 * 1 against 5. That is the ordinary share; the marks sit above it.
 */
const PRO_CLUTCH = [0.7, 0.25, 0.11, 0.04, 0.01];
const FLOOR_CLUTCH = [0.3, 0.05, 0.01, 0, 0];
/** Clutches needed before they are rated. */
const CLUTCH_MIN = 4;

/** Green from here, red below the second figure. */
export function skillGrade(score: number | null): Grade | null {
  return score === null ? null : score >= 65 ? 'good' : score < 35 ? 'bad' : 'ok';
}

/**
 * The six ratings, in the order they are drawn. `you` is the averages block
 * and `style` the plain counts from profile/analysis; the community's or a
 * rank's blocks give that group's ratings the same way.
 */
export function skillRatings(you: Metrics | undefined, style: Metrics | undefined): SkillRating[] {
  const count = (key: string) => {
    const value = style?.[key];
    return typeof value === 'number' && Number.isFinite(value) ? value : 0;
  };
  const enough = count('rounds') >= STYLE_MIN_ROUNDS;
  const ratings: SkillRating[] = SKILL_LINES.map((group) => {
    let total = 0;
    let all = 0;
    let had = 0;
    const parts = group.lines.map((line): SkillPart => {
      all += line.weight;
      const value = line.read(you ?? {}, count);
      const pro = line.show(line.pro);
      if (value === undefined || !Number.isFinite(value)) {
        return { label: line.label, value: '—', pro, score: null };
      }
      const score = Math.max(0, Math.min(1, (value - line.floor) / (line.pro - line.floor))) * 100;
      total += score * line.weight;
      had += line.weight;
      return { label: line.label, value: line.show(value), pro, score: Math.round(score) };
    });
    // At least half of what the rating is made of has to be there.
    const score = enough && had >= all * 0.5 ? Math.round(total / had) : null;
    return { id: group.id, label: group.label, score, parts };
  });

  // Clutches: the ones won, against how many a top pro would be expected to
  // win out of the very same situations. Winning a 1 against 3 is worth far
  // more than winning a 1 against 1, with no extra sums.
  let tried = 0;
  let won = 0;
  let expected = 0;
  let least = 0;
  const parts: SkillPart[] = [];
  for (let n = 1; n <= 5; n++) {
    const tries = count(`c${n}N`);
    const wins = count(`c${n}W`);
    tried += tries;
    won += wins;
    expected += tries * PRO_CLUTCH[n - 1]!;
    least += tries * FLOOR_CLUTCH[n - 1]!;
    const pro = `${Math.round(PRO_CLUTCH[n - 1]! * 100)}%`;
    parts.push(
      tries > 0
        ? {
            label: 'st.clutch.row',
            n,
            value: `${wins} / ${tries}`,
            pro,
            score: Math.round(
              Math.max(0, Math.min(1, (wins / tries - FLOOR_CLUTCH[n - 1]!) / (PRO_CLUTCH[n - 1]! - FLOOR_CLUTCH[n - 1]!))) * 100,
            ),
            // One row is a handful of rounds: it is shown, not judged.
            plain: true,
          }
        : { label: 'st.clutch.row', n, value: '—', pro, score: null },
    );
  }
  ratings.push({
    id: 'clutch',
    label: 'st.clutch.title',
    score:
      enough && tried >= CLUTCH_MIN && expected > least
        ? Math.round(Math.max(0, Math.min(1, (won - least) / (expected - least))) * 100)
        : null,
    parts,
  });
  return ratings;
}


