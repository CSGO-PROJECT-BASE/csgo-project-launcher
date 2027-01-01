// The Warm-up page.

import { useCallback, useEffect, useMemo, useRef, useState } from 'react';

import { Panel } from '../components/Panel';
import { ConfirmButton } from '../components/ConfirmButton';
import { bridge } from '../bridge/bridge';
import type {
  BridgeStatus, WarmupDrill, WarmupDrillType, WarmupLog, WarmupLogTask, WarmupMap, WarmupMoveRefusal, WarmupMovement, WarmupRoutine,
} from '../bridge/types';
import { mapThumbnailUrl } from '../assets';
import { useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import {
  WARMUP_COURSE_LEVELS, WARMUP_GROUPS, WARMUP_MODES, WARMUP_WEAPONS as WEAPONS, warmupCourse, warmupDrill,
  warmupCombined, warmupFromShareCode, warmupKnownType, warmupMapFits, warmupMinutes, warmupRouteSwap, warmupMode, warmupPickMap, warmupShareCode,
  warmupShareLeavesOut,
} from '../warmupCode';
import type { WarmupCourseLevel } from '../warmupCode';
import './Warmup.css';
import { mapTitle as sharedMapTitle } from '../radar';

/**
 * The Warm-up page (29 Nov 2026, rebuilt 30 Nov 2026 with every Refrag mode).
 *
 * Three tabs along the top, the way Refrag lays its routines out:
 *   - Library: the ready-made routines as cards (name, what it is for, how
 *     long it takes and the modes in it);
 *   - Bootcamp: a course for every map at Beginner, Intermediate and
 *     Advanced, made from the modes that map has data for;
 *   - My routines: the player's own, routines pasted from a share code, and
 *     the routines the coach made after a match;
 *   - My movements (22 Dec 2026): ways round a map the player recorded in the
 *     game (!start, !finish, !name in the chat) or added from a CSWM- code,
 *     each with Run it, Copy code, Rename and Delete. The launcher keeps them
 *     (warmup/moves and the other warmup/move_ commands).
 * Opening a card shows the routine: its drills (each with its map, gun, goal
 * and bot level), Start, Copy share code and, for the player's own, the
 * editor with every mode grouped as Aim, Map control, AWP, Team play, Utility
 * and Movement. Under that, the routine that is running now and the figures
 * from the last run, with a "Best yet" mark when a drill beat every earlier
 * run.
 *
 * Every drill is on a normal map (no aim or practice maps). The launcher keeps
 * one document for this page on the PC (warmup/read and warmup/save): the
 * player's routines and their last 40 runs. warmup/start hands a routine to
 * the game; warmup/status reads back what the game wrote. The work inside the
 * game is assets/game_routine/cs_routine.
 */

interface Run {
  token: number;
  name: string;
  at: number;
  state: string;
  tasks: WarmupLogTask[];
}

interface Store {
  routines: WarmupRoutine[];
  runs: Run[];
}

type Tab = 'library' | 'bootcamp' | 'mine' | 'moves';

const MAX_DRILLS = 12;
/** Route drills that can walk a movement the player recorded as their route (22 Dec 2026). */
const OWN_ROUTE: ReadonlySet<string> = new Set(['prefire', 'angles', 'xfire', 'rapid', 'clutch']);
const MAX_RUNS = 40;

interface Preset extends WarmupRoutine {
  about: MessageKey;
}

const d = warmupDrill;

/** The ready-made routines. They cannot be changed; "Make my own copy" makes one that can. */
const PRESETS: readonly Preset[] = [
  {
    id: 'preset-daily', name: 'Daily warm-up', finish: 'menu', about: 'wu.preset.daily',
    drills: [
      d('dm', 'de_mirage', { goal: 'time', seconds: 180, difficulty: 2 }),
      d('quickfire', 'de_mirage', { kills: 25 }),
      d('prefire', 'de_mirage', { kills: 20 }),
      d('transfer', 'de_mirage', { kills: 20 }),
    ],
  },
  {
    id: 'preset-walk', name: 'Walk the map', finish: 'menu', about: 'wu.preset.walk',
    drills: [
      d('dm', 'de_mirage', { goal: 'time', seconds: 300, kills: 40, variant: 'walk' }),
      d('dm', 'de_dust2', { goal: 'time', seconds: 300, kills: 40, variant: 'walk' }),
      d('dm', 'de_inferno', { goal: 'time', seconds: 300, kills: 40, variant: 'walk' }),
    ],
  },
  {
    id: 'preset-prefire', name: 'Rifle prefire tour', finish: 'menu', about: 'wu.preset.prefire',
    drills: [
      d('prefire', 'de_mirage', { kills: 25 }),
      d('prefire', 'de_inferno', { kills: 25 }),
      d('xfire', 'de_ancient', { kills: 25 }),
      d('angles', 'de_nuke', { kills: 25 }),
    ],
  },
  {
    id: 'preset-entry', name: 'Entry fragger', finish: 'menu', about: 'wu.preset.entry',
    drills: [
      d('rapid', 'de_mirage', { kills: 30, side: 't' }),
      d('duels', 'de_mirage', { kills: 20, side: 't' }),
      d('trade', 'de_mirage', { kills: 12, side: 't' }),
      d('blitz', 'de_inferno', { kills: 30, side: 't' }),
    ],
  },
  {
    id: 'preset-anchor', name: 'Site anchor', finish: 'menu', about: 'wu.preset.anchor',
    drills: [
      d('quickfire', 'de_nuke', { kills: 25, side: 'ct' }),
      d('defender', 'de_nuke', { kills: 15, side: 'ct' }),
      d('stoppush', 'de_mirage', { kills: 4, side: 'ct' }),
      d('retake', 'de_mirage', { kills: 15 }),
    ],
  },
  {
    id: 'preset-awp', name: 'AWP', finish: 'menu', about: 'wu.preset.awp',
    drills: [
      d('awpflick', 'de_mirage', { kills: 30 }),
      d('awphold', 'de_inferno', { kills: 20 }),
      d('quickscope', 'de_ancient', { kills: 20 }),
      d('dm', 'de_overpass', { kills: 20, weapon: 'weapon_awp', difficulty: 3 }),
    ],
  },
  {
    id: 'preset-pistol', name: 'Pistol round', finish: 'menu', about: 'wu.preset.pistol',
    drills: [
      d('repeek', 'de_mirage', { kills: 15, weapon: 'weapon_usp_silencer', headshots: true }),
      d('duels', 'de_mirage', { kills: 15, weapon: 'weapon_glock' }),
      d('dm', 'de_mirage', { kills: 20, weapon: 'weapon_deagle' }),
    ],
  },
  {
    id: 'preset-aim', name: 'Pure aim', finish: 'menu', about: 'wu.preset.aim',
    drills: [
      d('pop', 'de_mirage', { kills: 40, variant: 'grid' }),
      d('pop', 'de_mirage', { kills: 40, variant: 'micro' }),
      d('aimbotz', 'de_mirage', { kills: 60 }),
      d('recoil', 'de_mirage', { kills: 120 }),
    ],
  },
  {
    id: 'preset-move', name: 'Movement and utility', finish: 'menu', about: 'wu.preset.move',
    drills: [
      d('bhop', 'de_mirage', { kills: 4 }),
      d('nadr', 'de_mirage', { kills: 8, variant: 'smoke' }),
      d('stoppush', 'de_inferno', { kills: 4 }),
    ],
  },
];

const FIRST_PRESET = PRESETS[0] as Preset;

function errorText(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

// 3 Dec 2026: the same map names as the rest of the launcher ("Dust 2",
// "Cobblestone"), not "Dust2" and "Cbble".
function mapTitle(map: string): string {
  return sharedMapTitle(map) || map;
}

function mapArt(map: string): string {
  const bare = map.replace(/^[a-z]{2}_/, '');
  return mapThumbnailUrl(`${bare === 'cbble' ? 'cobblestone' : bare}.jpg`);
}

function clock(seconds: number): string {
  const whole = Math.max(0, Math.round(seconds));
  return `${Math.floor(whole / 60)}:${String(whole % 60).padStart(2, '0')}`;
}

/** A saved drill, brought up to date: older names for the modes, and settings added since. */
/** Bot Deathmatch's goal follows its way to play while it is still the
 *  starting one: 30 kills classic, 40 walking or on the streak ladder, as the
 *  two old routines started (review, 20 Dec 2026). A goal the player set stays. */
function dmGoal(x: WarmupDrill, variant: string): Partial<WarmupDrill> {
  if (x.type !== 'dm') return {};
  const start = (v: string) => (v === '' || v === 'stand' ? 30 : 40);
  return x.kills === start(x.variant ?? '') ? { kills: start(variant) } : {};
}

function freshDrill(raw: WarmupDrill): WarmupDrill | null {
  const type = warmupKnownType(raw.type);
  if (!type) return null;
  return warmupCombined({ ...warmupDrill(type, raw.map), ...raw, type, variant: raw.variant ?? '' });
}

function parseStore(document: string): Store {
  try {
    const parsed = JSON.parse(document) as Partial<Store>;
    return {
      routines: Array.isArray(parsed.routines)
        ? parsed.routines.filter((r) => r && Array.isArray(r.drills))
          .map((r) => ({
            ...r,
            drills: r.drills.map((x) => (x ? freshDrill(x) : null)).filter((x): x is WarmupDrill => x !== null),
          }))
        : [],
      runs: Array.isArray(parsed.runs) ? parsed.runs.filter((r) => r && Array.isArray(r.tasks)) : [],
    };
  } catch {
    return { routines: [], runs: [] };
  }
}

/** Kills a minute for a drill, or 0 when it has no kills or no time. */
function pace(task: WarmupLogTask): number {
  return task.seconds > 0 && task.kills > 0 ? (task.kills * 60) / task.seconds : 0;
}

// The Warm-up page.
export function Warmup({ status }: { status: BridgeStatus }) {
  const t = useT();
  const [store, setStore] = useState<Store | null>(null);
  const [maps, setMaps] = useState<WarmupMap[]>([]);
  const [gameSet, setGameSet] = useState(true);
  const [tab, setTab] = useState<Tab>('library');
  const [pickedId, setPickedId] = useState<string>('');
  const [draft, setDraft] = useState<WarmupRoutine | null>(null);
  const [dirty, setDirty] = useState(false);
  const [log, setLog] = useState<WarmupLog | null>(null);
  const [starting, setStarting] = useState(false);
  const [message, setMessage] = useState('');
  // The token of the routine this page last started, so its "starting" note
  // can go once that routine has ended (4 Dec 2026, play test: the note
  // still said the game was starting after the routine was over).
  const [startedToken, setStartedToken] = useState(0);
  const [error, setError] = useState('');
  const [shareCode, setShareCode] = useState('');
  const [pasted, setPasted] = useState('');
  const [courseMap, setCourseMap] = useState('de_mirage');
  const [adding, setAdding] = useState(false);
  // My movements (22 Dec 2026).
  const [moves, setMoves] = useState<WarmupMovement[]>([]);
  // Kept in the game but not by the launcher (review round 2).
  const [refused, setRefused] = useState<WarmupMoveRefusal[]>([]);
  // Review round 3: the movements file is there but could not be read.
  const [movesUnreadable, setMovesUnreadable] = useState(false);
  const [movesRemoved, setMovesRemoved] = useState(false);
  const [movePasted, setMovePasted] = useState('');
  const [renaming, setRenaming] = useState<{ id: string; name: string } | null>(null);
  const [recordMap, setRecordMap] = useState('de_mirage');
  const storeRef = useRef<Store | null>(null);
  storeRef.current = store;

  const persist = useCallback((next: Store) => {
    storeRef.current = next;
    setStore(next);
    bridge.invoke('warmup/save', { document: JSON.stringify(next) })
      .catch((reason: unknown) => setError(errorText(reason)));
  }, []);

  // A routine that has ended and is not in the list of runs yet joins it.
  const absorb = useCallback((seen: WarmupLog) => {
    const current = storeRef.current;
    if (!current || !seen.found || !seen.token || !seen.tasks || seen.tasks.length === 0) return;
    const over = seen.state !== 'running' || (seen.ageSeconds ?? 0) > 900;
    if (!over || current.runs.some((run) => run.token === seen.token)) return;
    const run: Run = {
      token: seen.token,
      name: seen.name ?? '',
      at: Math.round(Date.now() / 1000) - (seen.ageSeconds ?? 0),
      state: seen.state === 'running' ? 'quit' : seen.state ?? 'quit',
      tasks: seen.tasks,
    };
    persist({ routines: current.routines, runs: [run, ...current.runs].slice(0, MAX_RUNS) });
  }, [persist]);

  useEffect(() => {
    if (status !== 'ready') return undefined;
    let alive = true;
    bridge.invoke('warmup/read')
      .then((result) => {
        if (!alive) return;
        setMaps(result.maps);
        setGameSet(result.gameSet);
        setStore(parseStore(result.document));
        setLog(result.last);
      })
      .catch((reason: unknown) => {
        if (!alive) return;
        setStore({ routines: [], runs: [] });
        setError(errorText(reason));
      });
    return () => { alive = false; };
  }, [status]);

  useEffect(() => {
    if (status !== 'ready') return undefined;
    const timer = window.setInterval(() => {
      bridge.invoke('warmup/status').then(setLog).catch(() => undefined);
    }, 3000);
    return () => window.clearInterval(timer);
  }, [status]);

  useEffect(() => {
    if (log && store) absorb(log);
  }, [log, store, absorb]);

  // The movements: on opening the page, and every five seconds while their
  // tab is open, so one kept in the game shows up here straight away.
  const loadMoves = useCallback(() => {
    bridge.invoke('warmup/moves').then((result) => {
      setMoves(result.moves);
      setRefused(result.refused ?? []);
      setMovesUnreadable(result.unreadable === true);
      if (result.damagedRemoved === true) setMovesRemoved(true);
    }).catch(() => undefined);
  }, []);
  const clearRefused = () => {
    setRefused([]);
    bridge.invoke('warmup/move_refused_clear').catch(() => undefined);
  };
  useEffect(() => {
    if (status !== 'ready') return undefined;
    loadMoves();
    if (tab !== 'moves') return undefined;
    const timer = window.setInterval(loadMoves, 5000);
    return () => window.clearInterval(timer);
  }, [status, tab, loadMoves]);

  useEffect(() => {
    if (startedToken && log?.found && log.token === startedToken && log.state && log.state !== 'running') {
      setMessage('');
      setStartedToken(0);
    }
  }, [log, startedToken]);

  const realMaps = useMemo(() => maps.filter((map) => /^(de|cs)_/.test(map.name)), [maps]);
  const courseMaps = useMemo(() => realMaps.filter((map) => map.bots && map.routes > 0 && map.holds > 0), [realMaps]);
  const mine = useMemo(() => store?.routines ?? [], [store]);

  // Ready-made routines and courses use the maps that are in the game.
  const fitted = useCallback((routine: WarmupRoutine): WarmupRoutine => (
    realMaps.length === 0 ? routine : {
      ...routine,
      drills: routine.drills.map((x) => ({ ...x, map: warmupPickMap(x.type, x.map, realMaps) || x.map })),
    }
  ), [realMaps]);

  const levelName = (level: WarmupCourseLevel) => t(`wu.course.${level}` as MessageKey);
  const course = (map: string, level: WarmupCourseLevel): WarmupRoutine =>
    warmupCourse(map, level, realMaps, t('wu.course.name').replace('{map}', mapTitle(map)).replace('{level}', levelName(level)));

  const isPreset = pickedId.startsWith('preset-');
  const isCourse = pickedId.startsWith('course-');
  const fixed = isPreset || isCourse;
  const saved: WarmupRoutine | null = useMemo(() => {
    if (!pickedId) return null;
    if (isCourse) {
      const [, , ...rest] = pickedId.split('-');
      const level = rest.pop() as WarmupCourseLevel;
      const map = pickedId.slice('course-'.length, pickedId.length - level.length - 1);
      return fitted(warmupCourse(map, level, realMaps,
        t('wu.course.name').replace('{map}', mapTitle(map)).replace('{level}', t(`wu.course.${level}` as MessageKey))));
    }
    const found = [...PRESETS, ...mine].find((routine) => routine.id === pickedId);
    return found ? (isPreset ? fitted(found) : found) : null;
  }, [pickedId, isCourse, isPreset, mine, fitted, realMaps, t]);
  const shown = saved && !fixed && draft && draft.id === pickedId ? draft : saved;

  const pick = (id: string) => {
    setShareCode('');
    setPickedId(id);
    setDraft(null);
    setDirty(false);
    setMessage('');
    setError('');
    setAdding(false);
  };

  const change = (next: WarmupRoutine) => {
    setDraft(next);
    setDirty(true);
    setMessage('');
  };

  const mapsFor = (type: WarmupDrillType): WarmupMap[] => realMaps.filter((map) => warmupMapFits(type, map));

  const addRoutine = (from?: WarmupRoutine) => {
    const current = storeRef.current;
    if (!current) return;
    const fresh: WarmupRoutine = {
      id: `mine-${Date.now().toString(36)}`,
      name: from ? from.name : t('wu.newName'),
      finish: from ? from.finish : 'menu',
      drills: from ? from.drills.map((x) => ({ ...x })) : [],
    };
    persist({ routines: [...current.routines, fresh], runs: current.runs });
    setTab('mine');
    pick(fresh.id);
    if (!from) setAdding(true);
  };

  // The whole routine as one line of text, copied and also shown so it can
  // be copied by hand if Windows refuses the copy.
  const share = () => {
    if (!shown) return;
    // My movements drills stay out of routine codes (22 Dec 2026).
    if (shown.drills.every((x) => x.type === 'mymove')) {
      setShareCode('');
      setMessage('');
      setError(t('wu.moves.notShared'));
      return;
    }
    const code = warmupShareCode(shown);
    setShareCode(code);
    setError('');
    setMessage(warmupShareLeavesOut(shown) ? `${t('wu.shared')} ${t('wu.moves.notShared')}` : t('wu.shared'));
    void navigator.clipboard?.writeText(code).catch(() => undefined);
  };

  // My movements (22 Dec 2026).
  const movesOn = (map: string) => moves.filter((m) => m.map === map);
  const moveName = (id: string | undefined) => moves.find((m) => m.id === id)?.name ?? '';
  const haveMap = (map: string) => realMaps.length === 0 || realMaps.some((m) => m.name === map);
  const runMove = (m: WarmupMovement) => {
    setTab('moves');
    start({ id: 'move-run', name: m.name, finish: 'menu', drills: [warmupDrill('mymove', m.map, { move: m.id, goal: 'kills', kills: 3 })] });
  };
  const recordMove = () => {
    start({ id: 'move-record', name: t('wu.type.mymove'), finish: 'menu', drills: [warmupDrill('mymove', recordMap)] });
  };
  const copyMove = (m: WarmupMovement) => {
    setError('');
    setShareCode(m.code);
    setMessage(t('wu.moves.copied'));
    void navigator.clipboard?.writeText(m.code).catch(() => undefined);
  };
  const deleteMove = (m: WarmupMovement) => {
    bridge.invoke('warmup/move_delete', { id: m.id })
      .then((result) => setMoves(result.moves))
      .catch((reason: unknown) => setError(errorText(reason)));
  };
  const renameMove = () => {
    if (!renaming) return;
    bridge.invoke('warmup/move_rename', { id: renaming.id, name: renaming.name })
      .then((result) => { setMoves(result.moves); setRenaming(null); setError(''); })
      .catch((reason: unknown) => setError(errorText(reason)));
  };
  const importMove = () => {
    setMessage('');
    bridge.invoke('warmup/move_import', { code: movePasted })
      .then((result) => {
        setMoves(result.moves);
        setMovePasted('');
        setError('');
        setMessage(t('wu.moves.added').replace('{name}', result.name).replace('{map}', mapTitle(result.map)));
      })
      .catch((reason: unknown) => setError(errorText(reason)));
  };

  const importCode = () => {
    const current = storeRef.current;
    if (!current) return;
    const routine = warmupFromShareCode(pasted);
    if (!routine) {
      setMessage('');
      setError(t('wu.badCode'));
      return;
    }
    persist({ routines: [...current.routines, routine], runs: current.runs });
    setTab('mine');
    pick(routine.id);
    setPasted('');
    setMessage(t('wu.imported'));
  };

  const save = () => {
    const current = storeRef.current;
    if (!current || fixed || !shown) return;
    const next = { ...shown, name: shown.name.trim().slice(0, 40) || t('wu.newName') };
    persist({ routines: current.routines.map((r) => (r.id === next.id ? next : r)), runs: current.runs });
    setDraft(null);
    setDirty(false);
    setMessage(t('wu.saved'));
  };

  const remove = () => {
    const current = storeRef.current;
    if (!current || fixed) return;
    persist({ routines: current.routines.filter((r) => r.id !== pickedId), runs: current.runs });
    pick('');
  };

  const setDrill = (index: number, patch: Partial<WarmupDrill>) => {
    if (!shown) return;
    change({ ...shown, drills: shown.drills.map((x, i) => (i === index ? { ...x, ...patch } : x)) });
  };
  const move = (index: number, by: number) => {
    if (!shown) return;
    const to = index + by;
    if (to < 0 || to >= shown.drills.length) return;
    const drills = [...shown.drills];
    const moved = drills[index];
    const other = drills[to];
    if (!moved || !other) return;
    drills[index] = other;
    drills[to] = moved;
    change({ ...shown, drills });
  };
  const addDrill = (type: WarmupDrillType) => {
    if (!shown) return;
    const last = shown.drills[shown.drills.length - 1];
    const map = warmupPickMap(type, last ? last.map : 'de_mirage', realMaps) || 'de_mirage';
    change({ ...shown, drills: [...shown.drills, warmupDrill(type, map)] });
    setAdding(false);
  };

  const start = (routine: WarmupRoutine | null) => {
    if (starting || !routine || routine.drills.length === 0) return;
    setStarting(true);
    setError('');
    if (!fixed && dirty) save();
    setMessage('');
    bridge.invoke('warmup/start', { routine })
      .then((result) => {
        setMessage(result.message);
        setStartedToken(result.started ? result.token : 0);
      })
      .catch((reason: unknown) => setError(errorText(reason)))
      .finally(() => setStarting(false));
  };

  const typeName = (type: string): string => {
    const known = warmupKnownType(type);
    return known ? t(`wu.type.${known}` as MessageKey) : type;
  };
  const countName = (type: string): string => t(`wu.count.${warmupMode(type).counts}` as MessageKey);

  const summary = (x: WarmupDrill): string => {
    const mode = warmupMode(x.type);
    const parts: string[] = [mapTitle(x.map)];
    const gun = WEAPONS.find(([id]) => id === x.weapon);
    if (mode.gun !== 'none') parts.push(gun ? gun[1] : t('wu.weapon.any'));
    if (x.goal === 'time') parts.push(t('wu.minutes').replace('{n}', String(Math.round(x.seconds / 60))));
    else parts.push(`${x.kills} ${countName(x.type).toLowerCase()}`);
    if (mode.level) parts.push(x.difficulty === 0 ? t('wu.diff.none') : t(`wu.diff.${x.difficulty - 1}` as MessageKey));
    if (mode.site && (x.variant === 'A' || x.variant === 'B')) parts.push(t('wu.site.one').replace('{site}', x.variant));
    if (mode.variants && x.variant) parts.push(t(`wu.variant.${x.variant}` as MessageKey));
    if (x.headshots && mode.headshots) parts.push(t('wu.hs'));
    if (x.type === 'mymove') parts.splice(1, 0, moveName(x.move) || t('wu.moves.free'));
    else if (OWN_ROUTE.has(x.type) && moveName(x.move)) parts.splice(1, 0, moveName(x.move));
    return parts.join(' · ');
  };

  const running = !!log && log.found && log.state === 'running' && (log.ageSeconds ?? 9999) < 120;
  const lastRun = store?.runs[0];

  // The best pace so far for the same kind of drill on the same map, from earlier runs.
  const bestBefore = (task: WarmupLogTask): number => {
    let best = 0;
    for (const run of (store?.runs ?? []).slice(1)) {
      for (const other of run.tasks) {
        if (other.type === task.type && other.map === task.map && other.status === 'done') {
          best = Math.max(best, pace(other));
        }
      }
    }
    return best;
  };

  // One routine as a card, the way Refrag shows them: the map along the top
  // with how long it takes, then the name, what it is for and its modes.
  // A ready-made routine names its maps in its words. When one of them is not
  // in this player's game, fitted() plays another map instead; the card says so
  // (24 Dec 2026), so the words and the drills never quietly disagree.
  const missingMaps = (preset: WarmupRoutine, played: WarmupRoutine): string[] => {
    const used = new Set(played.drills.map((x) => x.map));
    return Array.from(new Set(preset.drills.map((x) => x.map))).filter((map) => !used.has(map)).map(mapTitle);
  };

  const card = (routine: WarmupRoutine, about: string, onOpen: () => void, missing: string[] = []) => {
    const types = Array.from(new Set(routine.drills.map((x) => x.type)));
    const mapsUsed = Array.from(new Set(routine.drills.map((x) => x.map)));
    const first = mapsUsed[0];
    const extra = types.length - 4;
    return (
      <button key={routine.id} type="button" className="warmup__card" onClick={onOpen}>
        <span className="warmup__card-top">
          {first && mapArt(first) && <img className="warmup__card-art" src={mapArt(first)} alt="" />}
          <span className="warmup__card-shade" aria-hidden="true" />
          <span className="warmup__card-maps">
            {mapsUsed.slice(0, 3).map(mapTitle).join(' · ')}
            {mapsUsed.length > 3 ? ` +${mapsUsed.length - 3}` : ''}
          </span>
          <span className="warmup__card-time">{t('wu.minutes').replace('{n}', String(warmupMinutes(routine)))}</span>
        </span>
        <span className="warmup__card-body">
          <span className="warmup__card-name">{routine.name}</span>
          {about && <span className="warmup__card-about">{about}</span>}
          {missing.length > 0 && (
            <span className="warmup__card-swap">{t('wu.preset.swapped').replace('{maps}', missing.join(', '))}</span>
          )}
          <span className="warmup__chips">
            {types.slice(0, 4).map((type) => <span key={type} className="warmup__chip">{typeName(type)}</span>)}
            {extra > 0 && <span className="warmup__chip warmup__chip--more">+{extra}</span>}
          </span>
          <span className="warmup__card-meta">
            {routine.drills.length} {t('wu.drills').toLowerCase()}
          </span>
        </span>
      </button>
    );
  };

  const tick = (label: string, checked: boolean, onChange: (value: boolean) => void) => (
    <label className="warmup__tick">
      <input type="checkbox" checked={checked} onChange={(event) => onChange(event.target.checked)} />
      <span>{label}</span>
    </label>
  );
  const numberField = (label: string, value: number, low: number, high: number, onChange: (value: number) => void) => (
    <label className="warmup__field warmup__field--small">
      <span>{label}</span>
      <input
        className="field"
        type="number"
        min={low}
        max={high}
        value={value}
        onChange={(event) => onChange(Math.max(low, Math.min(high, Math.round(Number(event.target.value)) || low)))}
      />
    </label>
  );
  const choice = (label: string, value: string, options: ReadonlyArray<readonly [string, string]>, onChange: (value: string) => void) => (
    <label className="warmup__field">
      <span>{label}</span>
      <select className="field" value={value} onChange={(event) => onChange(event.target.value)}>
        {options.map(([v, text]) => <option key={v} value={v}>{text}</option>)}
      </select>
    </label>
  );

  const editable = !!shown && !fixed;

  // The settings of one drill.
  const drillFields = (x: WarmupDrill, index: number) => {
    const mode = warmupMode(x.type);
    const list = mapsFor(x.type);
    return (
      <div className="warmup__fields">
        <label className="warmup__field">
          <span>{t('wu.map')}</span>
          <select
            className="field"
            value={x.map}
            onChange={(event) => setDrill(index, x.type === 'mymove' && moves.find((m) => m.id === x.move)?.map !== event.target.value
              ? { map: event.target.value, move: '', goal: 'time' }
              : OWN_ROUTE.has(x.type) && x.move && moves.find((m) => m.id === x.move)?.map !== event.target.value
                ? { map: event.target.value, move: '' }
                : { map: event.target.value })}
          >
            {!list.some((map) => map.name === x.map) && <option value={x.map}>{mapTitle(x.map)}</option>}
            {list.map((map) => <option key={map.name} value={map.name}>{mapTitle(map.name)}</option>)}
          </select>
        </label>
        {x.type === 'mymove' && choice(t('wu.moves.pick'), x.move ?? '',
          [['', t('wu.moves.free')], ...movesOn(x.map).map((m) => [m.id, m.name] as const)],
          (picked) => setDrill(index, picked ? { move: picked, goal: 'kills', kills: x.goal === 'kills' ? x.kills : 3 } : { move: '', goal: 'time' }))}
        {OWN_ROUTE.has(x.type) && movesOn(x.map).length > 0 && choice(t('wu.moves.route'), x.move ?? '',
          [['', t('wu.moves.mapRoutes')], ...movesOn(x.map).map((m) => [m.id, m.name] as const)],
          (picked) => setDrill(index, { move: picked }))}
        {mode.gun === 'any' && (
          <label className="warmup__field">
            <span>{t('wu.weapon')}</span>
            <select className="field" value={x.weapon} onChange={(event) => setDrill(index, { weapon: event.target.value })}>
              <option value="">{t('wu.weapon.any')}</option>
              {WEAPONS.map(([id, name]) => <option key={id} value={id}>{name}</option>)}
            </select>
          </label>
        )}
        {!(x.type === 'mymove' && !x.move) && choice(t('wu.goal'), x.goal, [['kills', countName(x.type)], ['time', t('wu.goal.time')]],
          (goal) => setDrill(index, { goal: goal === 'time' ? 'time' : 'kills' }))}
        {x.goal === 'kills'
          ? numberField(countName(x.type), x.kills, 1, 500, (kills) => setDrill(index, { kills }))
          : numberField(t('wu.goal.time'), Math.round(x.seconds / 60), 1, 60, (minutes) => setDrill(index, { seconds: minutes * 60 }))}
        {mode.bots && numberField(t('wu.bots'), x.bots, mode.bots[0], mode.bots[1], (bots) => setDrill(index, { bots }))}
        {mode.level && choice(t('wu.difficulty'), String(x.difficulty),
          [['0', t('wu.diff.none')], ...[1, 2, 3, 4].map((level) => [String(level), t(`wu.diff.${level - 1}` as MessageKey)] as const)],
          (value) => setDrill(index, { difficulty: Number(value) }))}
        {mode.side && choice(t('wu.side'), x.side, [['any', t('wu.side.any')], ['t', 'T'], ['ct', 'CT']],
          (side) => setDrill(index, { side: side === 't' ? 't' : side === 'ct' ? 'ct' : 'any' }))}
        {mode.site && choice(t('wu.site'), x.variant === 'A' || x.variant === 'B' ? x.variant : '',
          [['', t('wu.site.any')], ['A', 'A'], ['B', 'B']], (site) => setDrill(index, { variant: site }))}
        {mode.variants && choice(t(mode.id === 'dm' ? 'wu.variant.play' : 'wu.variant'), x.variant || mode.variants[0] || '',
          mode.variants.map((v) => [v, t(`wu.variant.${v}` as MessageKey)] as const), (variant) => setDrill(index, { variant, ...dmGoal(x, variant) }))}
        {mode.headshots && tick(t('wu.hs'), x.headshots, (headshots) => setDrill(index, { headshots }))}
        {mode.noReload && tick(t('wu.noReload'), x.noReload, (noReload) => setDrill(index, { noReload }))}
        {(() => {
          // 23 Dec 2026: said plainly when the map has no routes for what was asked for.
          const swap = warmupRouteSwap(x.type, x.side, x.variant ?? '', realMaps.find((map) => map.name === x.map));
          if (!swap) return null;
          const name = (side: string) => (side === 't' ? 'T' : 'CT');
          const text = swap.site
            ? t('wu.site.none').replace(/\{side\}/g, name(swap.side)).replace('{site}', swap.site).replace('{other}', swap.playsSite)
            : t('wu.side.none').replace('{side}', name(swap.side)).replace('{other}', name(swap.playsSide));
          return (
            <p className="warmup__about warmup__about--warn" role="note">{text}</p>
          );
        })()}
        {/* 23 Dec 2026: in Prefires the Bots number is a soft limit (the owner said yes). */}
        {x.type === 'prefire' && mode.bots && <p className="warmup__about">{t('wu.bots.prefire')}</p>}
        <p className="warmup__about">{t(`wu.about.${x.type}` as MessageKey)}</p>
      </div>
    );
  };

  const modePicker = (
    <div className="warmup__modes">
      {WARMUP_GROUPS.map((group) => (
        <div key={group} className="warmup__mode-group">
          <p className="overline">{t(`wu.group.${group}` as MessageKey)}</p>
          <div className="warmup__mode-row">
            {WARMUP_MODES.filter((mode) => mode.group === group && !mode.hidden).map((mode) => (
              <button
                key={mode.id}
                type="button"
                className="warmup__mode"
                disabled={realMaps.length > 0 && mapsFor(mode.id).length === 0}
                onClick={() => addDrill(mode.id)}
              >
                <span className="warmup__mode-name">{typeName(mode.id)}</span>
                <span className="warmup__mode-about">{t(`wu.about.${mode.id}` as MessageKey)}</span>
              </button>
            ))}
          </div>
        </div>
      ))}
    </div>
  );

  const detail = shown && (
    <section className="warmup__main">
      <button type="button" className="warmup__back" onClick={() => pick('')}>← {t('wu.back')}</button>
      <div className="warmup__head">
        {editable ? (
          <input
            className="field warmup__name"
            value={shown.name}
            maxLength={40}
            aria-label={t('wu.name')}
            onChange={(event) => change({ ...shown, name: event.target.value })}
          />
        ) : (
          <h3 className="warmup__title">{shown.name}</h3>
        )}
        <div className="warmup__head-actions">
          {editable && dirty && (
            <button type="button" className="btn btn--secondary" onClick={save}>{t('wu.save')}</button>
          )}
          {fixed && (
            <button type="button" className="btn btn--secondary" disabled={!store} onClick={() => addRoutine(shown)}>
              {t('wu.copy')}
            </button>
          )}
          {editable && (
            // Two clicks, like every other delete in the launcher: one click
            // threw a whole routine away with no way back (4 Dec 2026, play test).
            <ConfirmButton onConfirm={remove}>{t('wu.delete')}</ConfirmButton>
          )}
          <button type="button" className="btn btn--secondary" disabled={shown.drills.length === 0} onClick={share}>
            {t('wu.share')}
          </button>
          <button
            type="button"
            className="btn btn--primary warmup__start"
            disabled={starting || shown.drills.length === 0 || !gameSet}
            onClick={() => start(shown)}
          >
            {starting ? t('wu.starting') : t('wu.start')}
          </button>
        </div>
      </div>
      <p className="row__meta">
        {t('wu.minutes').replace('{n}', String(warmupMinutes(shown)))} · {shown.drills.length} {t('wu.drills').toLowerCase()}
      </p>
      {message && <p className="notice notice--positive">{message}</p>}
      {shareCode && (
        <input
          className="field warmup__code"
          readOnly
          value={shareCode}
          aria-label={t('wu.share')}
          onFocus={(event) => event.target.select()}
        />
      )}
      {error && <p className="notice notice--warning">{error}</p>}

      {shown.drills.length === 0 && <p className="row__meta">{t('wu.empty')}</p>}
      <ol className="warmup__drills">
        {shown.drills.map((x, index) => (
          <li key={index} className="warmup__drill">
            <div className="warmup__drill-top">
              {mapArt(x.map) && <img className="warmup__drill-art" src={mapArt(x.map)} alt="" />}
              <span className="warmup__drill-number">{index + 1}</span>
              <div className="warmup__drill-text">
                <span className="warmup__drill-name">{typeName(x.type)}</span>
                <span className="warmup__drill-sum">{summary(x)}</span>
              </div>
              {editable && (
                <div className="warmup__drill-tools">
                  <button type="button" className="warmup__tool" title={t('wu.up')} aria-label={t('wu.up')} disabled={index === 0} onClick={() => move(index, -1)}>↑</button>
                  <button type="button" className="warmup__tool" title={t('wu.down')} aria-label={t('wu.down')} disabled={index === shown.drills.length - 1} onClick={() => move(index, 1)}>↓</button>
                  <button type="button" className="warmup__tool" title={t('wu.remove')} aria-label={t('wu.remove')} onClick={() => change({ ...shown, drills: shown.drills.filter((_, i) => i !== index) })}>×</button>
                </div>
              )}
            </div>
            {editable ? drillFields(x, index) : <p className="warmup__about warmup__about--fixed">{t(`wu.about.${x.type}` as MessageKey)}</p>}
          </li>
        ))}
      </ol>

      {editable && (
        <div className="warmup__add">
          {shown.drills.length >= MAX_DRILLS ? (
            <p className="row__meta">{t('wu.full')}</p>
          ) : adding ? (
            <>
              <p className="overline">{t('wu.chooseMode')}</p>
              {modePicker}
            </>
          ) : (
            <button type="button" className="btn btn--secondary" onClick={() => setAdding(true)}>{t('wu.addDrill')}</button>
          )}
          <label className="warmup__field warmup__finish">
            <span>{t('wu.finish')}</span>
            <select className="field" value={shown.finish} onChange={(event) => change({ ...shown, finish: event.target.value === 'stay' ? 'stay' : 'menu' })}>
              <option value="menu">{t('wu.finish.menu')}</option>
              <option value="stay">{t('wu.finish.stay')}</option>
            </select>
          </label>
        </div>
      )}
      <p className="row__meta warmup__howto">{t('wu.howto')}</p>
    </section>
  );

  const browse = (
    <section className="warmup__main">
      {message && <p className="notice notice--positive">{message}</p>}
      {error && <p className="notice notice--warning">{error}</p>}
      {tab === 'library' && (
        <div className="warmup__cards">
          {PRESETS.map((preset) => {
            const played = fitted(preset);
            return card(played, t(preset.about), () => pick(preset.id), missingMaps(preset, played));
          })}
        </div>
      )}
      {tab === 'bootcamp' && (
        <>
          <p className="row__meta">{t('wu.course.sub')}</p>
          {/* The maps as picture tiles, the picked one lit up. */}
          <div className="warmup__maps" role="radiogroup" aria-label={t('wu.map')}>
            {(courseMaps.length > 0 ? courseMaps : [{ name: courseMap, bots: true, routes: 1, holds: 1 }]).map((map) => (
              <button
                key={map.name}
                type="button"
                role="radio"
                aria-checked={map.name === courseMap}
                className={map.name === courseMap ? 'warmup__map warmup__map--on' : 'warmup__map'}
                onClick={() => setCourseMap(map.name)}
              >
                {mapArt(map.name) && <img className="warmup__map-art" src={mapArt(map.name)} alt="" />}
                <span className="warmup__map-name">{mapTitle(map.name)}</span>
              </button>
            ))}
          </div>
          <div className="warmup__cards">
            {WARMUP_COURSE_LEVELS.map((level) => card(
              course(courseMap, level),
              t(`wu.course.about.${level}` as MessageKey),
              () => pick(`course-${courseMap}-${level}`),
            ))}
          </div>
        </>
      )}
      {tab === 'moves' && (
        <>
          <p className="row__meta">{t('wu.moves.sub')}</p>
          <p className="warmup__about">{t('wu.moves.howto')}</p>
          {movesRemoved && (
            <div className="notice notice--warning warmup__refused">
              <p>{t('wu.moves.damagedRemoved')}</p>
            </div>
          )}
          {movesUnreadable && (
            <div className="notice notice--warning warmup__refused">
              <p>{t('wu.moves.unreadable')}</p>
            </div>
          )}
          {refused.length > 0 && (
            <div className="notice notice--warning warmup__refused">
              {refused.map((r) => (
                <p key={`${r.at}-${r.map}-${r.name}`}>
                  {t('wu.moves.refused').replace('{name}', r.name).replace('{map}', mapTitle(r.map))}{' '}
                  {t(`wu.moves.why.${r.why}` as MessageKey)}
                </p>
              ))}
              <button type="button" className="btn btn--secondary" onClick={clearRefused}>{t('wu.moves.refusedOk')}</button>
            </div>
          )}
          {shareCode && (
            <input
              className="field warmup__code"
              readOnly
              value={shareCode}
              aria-label={t('wu.moves.copy')}
              onFocus={(event) => event.target.select()}
            />
          )}
          <div className="warmup__mine-tools">
            <label className="warmup__field">
              <span>{t('wu.moves.recordOn')}</span>
              <select className="field" value={recordMap} onChange={(event) => setRecordMap(event.target.value)}>
                {!mapsFor('mymove').some((map) => map.name === recordMap) && <option value={recordMap}>{mapTitle(recordMap)}</option>}
                {mapsFor('mymove').map((map) => <option key={map.name} value={map.name}>{mapTitle(map.name)}</option>)}
              </select>
            </label>
            <button type="button" className="btn btn--secondary" disabled={starting || !gameSet} onClick={recordMove}>
              {t('wu.moves.record')}
            </button>
            <input
              className="field warmup__paste"
              value={movePasted}
              placeholder={t('wu.moves.paste')}
              aria-label={t('wu.moves.paste')}
              maxLength={16000}
              onChange={(event) => setMovePasted(event.target.value)}
            />
            <button type="button" className="btn btn--secondary" disabled={movePasted.trim() === ''} onClick={importMove}>
              {t('wu.moves.add')}
            </button>
          </div>
          {moves.length === 0 ? (
            <p className="row__meta">{t('wu.moves.none')}</p>
          ) : (
            <ul className="warmup__moves">
              {moves.map((m) => (
                <li key={m.id} className="warmup__move">
                  {mapArt(m.map) && <img className="warmup__drill-art" src={mapArt(m.map)} alt="" />}
                  <div className="warmup__drill-text">
                    {renaming && renaming.id === m.id ? (
                      <input
                        className="field warmup__move-rename"
                        value={renaming.name}
                        maxLength={24}
                        aria-label={t('wu.moves.rename')}
                        onChange={(event) => setRenaming({ id: m.id, name: event.target.value })}
                        onKeyDown={(event) => { if (event.key === 'Enter') renameMove(); if (event.key === 'Escape') setRenaming(null); }}
                      />
                    ) : (
                      <span className="warmup__drill-name">{m.name}</span>
                    )}
                    <span className="warmup__drill-sum">
                      {[mapTitle(m.map), t('wu.moves.seconds').replace('{n}', m.seconds.toFixed(1)),
                        ...(m.from === 'code' ? [t('wu.moves.fromCode')] : [])].join(' · ')}
                      {!haveMap(m.map) && ` · ${t('wu.moves.needMap').replace('{map}', mapTitle(m.map))}`}
                    </span>
                  </div>
                  <div className="warmup__move-tools">
                    {renaming && renaming.id === m.id ? (
                      <button type="button" className="btn btn--secondary" onClick={renameMove}>{t('wu.save')}</button>
                    ) : (
                      <button type="button" className="btn btn--secondary" onClick={() => setRenaming({ id: m.id, name: m.name })}>{t('wu.moves.rename')}</button>
                    )}
                    <button type="button" className="btn btn--secondary" onClick={() => copyMove(m)}>{t('wu.moves.copy')}</button>
                    <ConfirmButton onConfirm={() => deleteMove(m)}>{t('wu.delete')}</ConfirmButton>
                    <button type="button" className="btn btn--secondary" disabled={starting || !gameSet || !haveMap(m.map)} onClick={() => runMove(m)}>
                      {t('wu.moves.run')}
                    </button>
                  </div>
                </li>
              ))}
            </ul>
          )}
        </>
      )}
      {tab === 'mine' && (
        <>
          <div className="warmup__mine-tools">
            <button type="button" className="btn btn--primary" disabled={!store} onClick={() => addRoutine()}>
              {t('wu.new')}
            </button>
            <input
              className="field warmup__paste"
              value={pasted}
              placeholder={t('wu.paste')}
              aria-label={t('wu.paste')}
              onChange={(event) => setPasted(event.target.value)}
            />
            <button type="button" className="btn btn--secondary" disabled={!store || pasted.trim() === ''} onClick={importCode}>
              {t('wu.import')}
            </button>
          </div>
          {mine.length === 0 ? (
            <p className="row__meta">{t('wu.noMine')}</p>
          ) : (
            <div className="warmup__cards">
              {mine.map((routine) => card(routine, '', () => pick(routine.id)))}
            </div>
          )}
        </>
      )}
    </section>
  );

  return (
    <Panel title={t('wu.title')} subtitle={t('wu.sub')}>
      {!gameSet && <p className="notice notice--warning">{t('wu.noGame')}</p>}
      <div className="warmup warmup--v2">
        <div className="warmup__tabs" role="tablist">
          {(['library', 'bootcamp', 'mine', 'moves'] as const).map((name) => (
            <button
              key={name}
              type="button"
              role="tab"
              aria-selected={tab === name}
              className={tab === name ? 'warmup__tab warmup__tab--on' : 'warmup__tab'}
              onClick={() => { setTab(name); pick(''); setRenaming(null); }}
            >
              {t(`wu.tab.${name}` as MessageKey)}
            </button>
          ))}
        </div>

        {shown ? detail : browse}

        {running && log && (
          <div className="warmup__running" aria-live="polite">
            <span className="warmup__pulse" aria-hidden="true" />
            <div>
              <p className="overline">{t('wu.running')}</p>
              <p className="warmup__running-line">
                {t('wu.running.line').replace('{n}', String((log.current ?? 0) + 1)).replace('{total}', String(log.total || '?'))}
                {log.currentType ? ` · ${typeName(log.currentType)}` : ''}
                {log.currentMap ? ` · ${mapTitle(log.currentMap)}` : ''}
              </p>
            </div>
          </div>
        )}

        <div className="warmup__results">
          <p className="overline">{t('wu.last')}{lastRun?.name ? ` · ${lastRun.name}` : ''}</p>
          {!lastRun ? (
            <p className="row__meta">{t('wu.noRuns')}</p>
          ) : (
            <table className="warmup__table">
              <thead>
                <tr>
                  <th>{t('wu.col.drill')}</th>
                  <th>{t('wu.col.kills')}</th>
                  <th>{t('wu.col.time')}</th>
                  <th>{t('wu.col.kpm')}</th>
                  <th>{t('wu.col.hs')}</th>
                  <th>{t('wu.col.deaths')}</th>
                  <th>{t('wu.col.react')}</th>
                </tr>
              </thead>
              <tbody>
                {lastRun.tasks.map((task) => {
                  // 3 Dec 2026: only kill modes have kills a minute; Utility Hub
                  // counts lineups and Movement counts spots, so those show
                  // the number with its own word instead.
                  const killMode = warmupMode(task.type).counts === 'kills';
                  const now = killMode ? pace(task) : 0;
                  const before = bestBefore(task);
                  const record = task.status === 'done' && now > 0 && before > 0 && now > before;
                  return (
                    <tr key={task.index}>
                      <td>
                        <span className="warmup__cell-name">{typeName(task.type)}</span>
                        <span className="warmup__cell-meta">
                          {`${mapTitle(task.map)} · `}
                          {t(task.status === 'done' ? 'wu.status.done' : task.status === 'skip' ? 'wu.status.skip' : 'wu.status.quit')}
                        </span>
                      </td>
                      <td>{killMode ? task.kills : `${task.kills} ${countName(task.type).toLowerCase()}`}</td>
                      <td>{clock(task.seconds)}</td>
                      <td>
                        {now > 0 ? now.toFixed(1) : '-'}
                        {record && <span className="warmup__best">{t('wu.best')}</span>}
                      </td>
                      <td>{killMode && task.kills > 0 && task.headshots ? `${Math.round((task.headshots * 100) / task.kills)}%` : '-'}</td>
                      <td>{task.deaths}</td>
                      <td>{task.averageMs > 0 ? `${(task.averageMs / 1000).toFixed(2)} s` : '-'}</td>
                    </tr>
                  );
                })}
              </tbody>
            </table>
          )}
        </div>
      </div>
    </Panel>
  );
}

export { FIRST_PRESET as WARMUP_FIRST_PRESET };
