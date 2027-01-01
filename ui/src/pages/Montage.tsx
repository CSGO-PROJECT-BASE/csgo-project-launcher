// The Montage Maker.

import { useCallback, useEffect, useMemo, useRef, useState } from 'react';

import { ConfirmButton } from '../components/ConfirmButton';
import { Panel } from '../components/Panel';
import { SettingSwitch } from '../components/SettingSwitch';
import { bridge } from '../bridge/bridge';
import type {
  MontageMovieParts,
  BridgeStatus, DemoFile, MontageCameraSession, MontageDownload, MontageFile, MontageKill, MontageListItem,
  MontageOptions,
  MontageServerRecording, MontageStatus, MontageView,
} from '../bridge/types';
import { mapThumbnailUrl } from '../assets';
import { useT } from '../i18n/i18n';
import { explainRecordingError } from '../recordingErrors';
import './Montage.css';

/**
 * The Montage page (28 Nov 2026, Misc menu): raw footage for frag movies, the
 * job HLAE did for CS:GO, with buttons instead of console commands.
 *
 * It is a separate thing from a highlight clip. A highlight clip is one
 * finished video of one best moment, with a title card and the CS:GO
 * Project ending. This page films the kills the player PICKS, each as its own
 * file, clean: no title card, no ending, no HUD, only the player's own kills
 * in the kill feed, at 400 pictures a second and a field of view of 110
 * unless they change it. An editor cuts the files together.
 *
 * Three steps down the page:
 *   1. Pick a recording: the player's own recordings from demos/list, and any
 *      game server recordings on this PC (tagged "Server recording").
 *   2. Pick the kills: every kill they made in it (montage/read), with
 *      filters, ticked one by one or all at once.
 *   3. Choose the look, and press Film (montage/film). The launcher films out
 *      of sight; the page follows it with montage/status.
 * Then the finished footage (montage/list), which lives in csgo\cs_montage.
 *
 * Later on 28 Nov 2026, the rest of what HLAE does: whose eyes or which
 * camera (the victim's eyes, third person, and camera shots that keep clear
 * of walls, or the player's own camera points), the gun on or off, the
 * picture size, MP4 or ProRes or the pictures themselves, motion blur, and
 * extra layers (depth, and the scene without the other players). Every view
 * but the player's own eyes needs a game server's recording: a recording
 * from the player's own game only holds what they saw. So step 1 also has
 * "Server recordings of your matches": the player's own matches from the
 * last two weeks (montage/server-recordings, asked of the host), each with a
 * Download button (montage/get-recording). A downloaded one joins the list
 * of recordings above it.
 *
 * 29 Nov 2026, two more:
 *   - A quick preview: the same kills, view and layers filmed small and at
 *     30 pictures a second (montage/film with preview), to check the camera
 *     and the layers before the long film. Its videos are listed with a Watch
 *     button (montage/previews, montage/watch-preview) and replaced by the
 *     next preview.
 *   - The film list: the picked kills of several recordings, added one
 *     recording at a time and filmed one after another with the look chosen
 *     in step 3 (montage/film-list), so a night's filming needs one press.
 *     Each recording keeps its own view and camera points. The list is kept
 *     on this PC until it is filmed or cleared.
 *   - Camera points set inside the game: "Set points in the game" opens the
 *     server recording in the game with K saving where the camera is and J
 *     taking the last one back (montage/camera-start). When the game is
 *     closed the points come into the camera points box
 *     (montage/camera-status).
 *
 * Supporter and above, and staff (montage/access).
 */

type Filter = 'all' | 'hs' | 'multi' | 'clutch' | 'special';

const FRAME_RATES = [60, 120, 240, 300, 400, 600, 800, 1000];
const HEIGHTS = [720, 1080, 1440, 2160];
/** The tempos a frag movie can be cut to (12 Dec 2026); 0 is no beat. */
const MOVIE_TEMPOS = [0, 90, 100, 110, 120, 128, 140, 150, 160, 174];
const VIEWS: readonly MontageView[] = [
  'eyes', 'victim', 'third', 'orbit', 'flyin', 'topdown', 'side', 'reverse', 'custom',
];
/** The camera shots the launcher plans itself, which the distance and height sliders shape. */
const PLANNED: readonly MontageView[] = ['orbit', 'flyin', 'topdown', 'side', 'reverse'];
const VIEW_WORDS = {
  eyes: 'mt.view.eyes',
  victim: 'mt.view.victim',
  third: 'mt.view.third',
  orbit: 'mt.view.orbit',
  flyin: 'mt.view.flyin',
  topdown: 'mt.view.topdown',
  side: 'mt.view.side',
  reverse: 'mt.view.reverse',
  custom: 'mt.view.custom',
} as const;

const DEFAULT_OPTIONS: MontageOptions = {
  framesPerSecond: 400,
  fieldOfView: 110,
  hud: 1,
  everyKill: false,
  crosshair: true,
  watermark: false,
  secondsBefore: 4,
  secondsAfter: 2,
  quality: 0,
  showGun: true,
  voiceChat: false,
  format: 0,
  blur: 0,
  height: 1080,
  layerDepth: false,
  layerNoPlayers: false,
  view: 'eyes',
  cameraDistance: 1,
  cameraHeight: 0,
  cameraSweep: 140,
  cameraSide: 1,
  cameraFiles: false,
  layerGreen: false,
  layerGun: false,
  layerXray: false,
  sameGame: true,
  output: 0,
  // 17 Dec 2026: Hype (look 3) is the look a new player starts on.
  movieLook: 3,
  movieTempo: 0,
  movieDepth: true,
  moviePlayers: true,
  movieSpeed: true,
  movieOrder: 0,
  movieTitle: '',
  movieEnding: true,
  movieMusic: '',
  movieVictims: true,
  movieXray: false,
  movieXrayEnemy: '#FFFFFF',
  movieXrayTeam: '#FFFFFF',
  movieXrayAuto: true,
};

/** A colour as #RRGGBB, or white. */
function chamsColour(value: unknown): string {
  return typeof value === 'string' && /^#[0-9a-fA-F]{6}$/.test(value) ? value.toUpperCase() : '#FFFFFF';
}

const OPTIONS_KEY = 'cs.montage.options';

/**
 * What the footage is really filmed at when motion blur is on (2 Dec 2026):
 * the launcher blends a whole number of filmed pictures, at least four, into
 * each finished one (clips::montage_checked does the same sum), so 400 with
 * blur to 60 is filmed at 420 and 60 with blur to 60 at 240.
 */
function blurFilmedRate(framesPerSecond: number, blur: number): number {
  const each = Math.max(4, Math.ceil(framesPerSecond / blur));
  return Math.min(960, each * blur);
}

/** The look the player last chose, so they set it up once. Never the watermark's "on": it starts off every time it is not saved as on. */
function savedOptions(): MontageOptions {
  try {
    const raw = window.localStorage.getItem(OPTIONS_KEY);
    if (!raw) return DEFAULT_OPTIONS;
    const saved = JSON.parse(raw) as Partial<MontageOptions>;
    const number = (value: unknown, fallback: number, low: number, high: number) =>
      typeof value === 'number' && Number.isFinite(value) ? Math.min(high, Math.max(low, value)) : fallback;
    return {
      framesPerSecond: FRAME_RATES.includes(saved.framesPerSecond ?? 0) ? (saved.framesPerSecond as number) : 400,
      fieldOfView: Math.round(number(saved.fieldOfView, 110, 90, 130)),
      hud: Math.round(number(saved.hud, 1, 0, 2)),
      everyKill: saved.everyKill === true,
      crosshair: saved.crosshair !== false,
      watermark: saved.watermark === true,
      secondsBefore: number(saved.secondsBefore, 4, 1, 15),
      secondsAfter: number(saved.secondsAfter, 2, 0.5, 10),
      quality: saved.quality === 1 ? 1 : 0,
      showGun: saved.showGun !== false,
      voiceChat: saved.voiceChat === true,
      format: saved.format === 1 || saved.format === 2 ? saved.format : 0,
      blur: saved.blur === 30 || saved.blur === 60 ? saved.blur : 0,
      height: HEIGHTS.includes(saved.height ?? 0) ? (saved.height as number) : 1080,
      layerDepth: saved.layerDepth === true,
      layerNoPlayers: saved.layerNoPlayers === true,
      view: VIEWS.includes(saved.view as MontageView) ? (saved.view as MontageView) : 'eyes',
      cameraDistance: number(saved.cameraDistance, 1, 0.4, 3),
      cameraHeight: Math.round(number(saved.cameraHeight, 0, -60, 600)),
      cameraSweep: Math.round(number(saved.cameraSweep, 140, -360, 360)) || 140,
      cameraSide: saved.cameraSide === -1 ? -1 : 1,
      cameraFiles: saved.cameraFiles === true,
      layerGreen: saved.layerGreen === true,
      layerGun: saved.layerGun === true,
      layerXray: saved.layerXray === true,
      sameGame: saved.sameGame !== false,
      output: saved.output === 1 || saved.output === 2 || saved.output === 3 ? saved.output : 0,
      movieLook:
        saved.movieLook === 0 || saved.movieLook === 1 || saved.movieLook === 2 || saved.movieLook === 3
          ? saved.movieLook
          : 3,
      movieTempo: MOVIE_TEMPOS.includes(saved.movieTempo ?? -1) ? (saved.movieTempo as number) : 0,
      movieDepth: saved.movieDepth !== false,
      moviePlayers: saved.moviePlayers !== false,
      movieSpeed: saved.movieSpeed !== false,
      movieOrder: saved.movieOrder === 1 ? 1 : 0,
      movieTitle: typeof saved.movieTitle === 'string' ? saved.movieTitle.slice(0, 60) : '',
      movieEnding: saved.movieEnding !== false,
      movieMusic: typeof saved.movieMusic === 'string' ? saved.movieMusic.slice(0, 200) : '',
      movieVictims: saved.movieVictims !== false,
      movieXray: saved.movieXray === true,
      movieXrayEnemy: chamsColour(saved.movieXrayEnemy),
      movieXrayTeam: chamsColour(saved.movieXrayTeam),
      movieXrayAuto: saved.movieXrayAuto !== false,
    };
  } catch {
    return DEFAULT_OPTIONS;
  }
}

function rememberOptions(options: MontageOptions) {
  try {
    window.localStorage.setItem(OPTIONS_KEY, JSON.stringify(options));
  } catch {
    // Nothing to do: the look is simply not remembered.
  }
}

function shortWhen(seconds: number): string {
  if (!seconds) return '';
  return new Date(seconds * 1000).toLocaleString(undefined, {
    day: 'numeric', month: 'short', hour: '2-digit', minute: '2-digit',
  });
}

function size(bytes: number): string {
  if (bytes >= 1024 * 1024 * 1024) return `${(bytes / (1024 * 1024 * 1024)).toFixed(1)} GB`;
  return bytes >= 1024 * 1024 ? `${Math.round(bytes / (1024 * 1024))} MB` : `${Math.max(1, Math.round(bytes / 1024))} KB`;
}

function picture(map: string): string {
  const name = map.split('/').pop()?.replace(/^[a-z]{2}_/, '') ?? '';
  return name ? mapThumbnailUrl(`${name}.jpg`) : '';
}

/** "de_mirage" as "Mirage". */
function mapTitle(map: string): string {
  const name = (map.split('/').pop() ?? '')
    .replace(/^[a-z]{2}_/, '')
    .replace(/_/g, ' ')
    .replace(/([a-z])(\d)/, '$1 $2');
  return name ? name.charAt(0).toUpperCase() + name.slice(1) : map;
}

function errorText(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

/** "1:07" into the round. */
function roundClock(seconds: number): string {
  const whole = Math.max(0, Math.round(seconds));
  return `${Math.floor(whole / 60)}:${String(whole % 60).padStart(2, '0')}`;
}

/**
 * How many files the picked kills come to and how long they run: each kill
 * gets `before` seconds in front and `after` behind, and kills whose stretches
 * touch (or are under a second apart) are filmed as one. The same sum the
 * launcher does (clips::montage_pieces); this one is only for the summary line.
 * With `roundOf` (one video per round) kills of the same round share a file.
 */
export function footageOf(
  ticks: number[], tickRate: number, before: number, after: number,
  roundOf?: (tick: number) => number,
): { files: number; seconds: number } {
  const rate = tickRate >= 16 && tickRate <= 256 ? tickRate : 64;
  const sorted = [...new Set(ticks.filter((tick) => tick > 0))].sort((a, b) => a - b);
  const lead = Math.round(before * rate);
  const tail = Math.round(after * rate);
  const join = Math.round(rate);
  let files = 0;
  let total = 0;
  let from = 0;
  let to = 0;
  let lastRound = -1;
  for (const tick of sorted) {
    const start = Math.max(2, tick - lead);
    const end = tick + tail;
    // One video per round (2 Dec 2026): a kill in the same round as the
    // stretch before it joins that stretch, gaps included
    // (montage_pieces_by_round in the launcher).
    const round = roundOf ? roundOf(tick) : -1;
    const sameRound = round > 0 && round === lastRound;
    lastRound = round;
    if (files > 0 && (start <= to + join || sameRound)) {
      to = Math.max(to, end);
    } else {
      if (files > 0) total += to - from;
      files += 1;
      from = start;
      to = end;
    }
  }
  if (files > 0) total += to - from;
  return { files, seconds: total / rate };
}

/**
 * The player's own camera points, out of what they pasted. Up to 64.
 *
 * Every line with five numbers on it is a point (x, y, z, pitch, yaw), which
 * is how the game's spec_pos command prints them; anything else on the line
 * (the command's name, brackets, commas) is passed over.
 *
 * After the five numbers a line can add up to three more: the tilt in
 * degrees, the field of view (0 or 90 for the camera's own; smaller zooms
 * in), and the second the camera gets there. A point then has eight numbers:
 * x, y, z, pitch, yaw, tilt, field of view, seconds (-1 for "not said").
 *
 * A camera path file saved from HLAE (mirv_campath save) can be pasted too:
 * each of its points is a line like <p t=".." x=".." y=".." z=".." fov=".."
 * rx=".." ry=".." rz=".."/>, where rx is the tilt, ry the pitch, rz the yaw
 * and t the time. All of it is used.
 */
export function cameraPoints(text: string): number[][] {
  const points: number[][] = [];
  const attribute = (line: string, name: string): number => {
    const found = new RegExp(`\\b${name}\\s*=\\s*"(-?\\d+(?:\\.\\d+)?(?:e[-+]?\\d+)?)"`, 'i').exec(line);
    return found ? Number(found[1]) : Number.NaN;
  };
  for (const line of text.split(/\r?\n|(?=<p\s)/)) {
    if (points.length >= 64) break;
    const or = (value: number, fallback: number) => (Number.isFinite(value) ? value : fallback);
    if (/<p\s/i.test(line)) {
      const point = [attribute(line, 'x'), attribute(line, 'y'), attribute(line, 'z'), attribute(line, 'ry'), attribute(line, 'rz')];
      if (point.every(Number.isFinite)) {
        points.push([...point, or(attribute(line, 'rx'), 0), or(attribute(line, 'fov'), 0), or(attribute(line, 't'), -1)]);
      }
      continue;
    }
    const numbers = (line.match(/-?\d+(?:\.\d+)?/g) ?? []).map(Number).filter(Number.isFinite);
    if (numbers.length >= 5) {
      points.push([...numbers.slice(0, 5), numbers[5] ?? 0, numbers[6] ?? 0, numbers[7] ?? -1]);
    }
  }
  return points;
}

/** A camera path the player gave a name to, to use again or pass to someone else. */
interface SavedPath {
  name: string;
  text: string;
}

const PATHS_KEY = 'cs.montage.savedPaths';

function savedPaths(): SavedPath[] {
  try {
    const raw = JSON.parse(window.localStorage.getItem(PATHS_KEY) ?? '[]') as unknown;
    if (!Array.isArray(raw)) return [];
    return raw
      .filter((row): row is SavedPath =>
        typeof row === 'object' && row !== null && typeof (row as SavedPath).name === 'string' &&
        typeof (row as SavedPath).text === 'string')
      .slice(0, 40);
  } catch {
    return [];
  }
}

const PATH_KEY = 'cs.montage.cameraPath';

function savedPath(): string {
  try {
    return window.localStorage.getItem(PATH_KEY) ?? '';
  } catch {
    return '';
  }
}

const LIST_KEY = 'cs.montage.filmList';

/** The film list as it was left. Anything that does not look like a list entry is dropped. */
function savedList(): MontageListItem[] {
  try {
    const raw = JSON.parse(window.localStorage.getItem(LIST_KEY) ?? '[]') as unknown;
    if (!Array.isArray(raw)) return [];
    return raw
      .filter((row): row is MontageListItem => {
        if (typeof row !== 'object' || row === null) return false;
        const item = row as MontageListItem;
        return typeof item.demo === 'string' && typeof item.label === 'string' && Array.isArray(item.ticks) &&
          item.ticks.length > 0 && item.ticks.every((tick) => typeof tick === 'string') &&
          VIEWS.includes(item.view);
      })
      .slice(0, 50);
  } catch {
    return [];
  }
}

function rememberList(list: MontageListItem[]) {
  try {
    window.localStorage.setItem(LIST_KEY, JSON.stringify(list));
  } catch {
    // Nothing to do: the list is simply not remembered.
  }
}

const BUSY: ReadonlyArray<MontageStatus['state']> = ['working', 'filming', 'encoding'];

// The Montage Maker page.
export function Montage({ status }: { status: BridgeStatus }) {
  const t = useT();
  const [allowed, setAllowed] = useState<boolean | null>(null);
  const [demos, setDemos] = useState<DemoFile[] | null>(null);
  const [picked, setPicked] = useState<string | null>(null);
  const [kills, setKills] = useState<MontageKill[] | null>(null);
  const [tickRate, setTickRate] = useState(64);
  // The picked recording is a game server's own: the only kind that can be
  // filmed from anywhere but the player's own eyes.
  const [server, setServer] = useState(false);
  const [pathText, setPathText] = useState(savedPath);
  const [paths, setPaths] = useState<SavedPath[]>(savedPaths);
  const [pathName, setPathName] = useState('');
  // The player's matches the game servers have a recording of: not asked for
  // until the player presses the button, so opening the page costs the host
  // nothing.
  const [serverList, setServerList] = useState<MontageServerRecording[] | null>(null);
  const [serverBusy, setServerBusy] = useState(false);
  const [serverError, setServerError] = useState<string | null>(null);
  const [download, setDownload] = useState<MontageDownload | null>(null);
  const [reading, setReading] = useState(false);
  const [readError, setReadError] = useState<string | null>(null);
  const [ticked, setTicked] = useState<Set<string>>(new Set());
  const [filter, setFilter] = useState<Filter>('all');
  const [options, setOptions] = useState<MontageOptions>(savedOptions);
  const [run, setRun] = useState<MontageStatus | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [footage, setFootage] = useState<MontageFile[] | null>(null);
  // The last frag movie's filmed clips, while they are still on this PC (12 Dec 2026).
  const [movieParts, setMovieParts] = useState<MontageMovieParts | null>(null);
  // The player's own music for the frag movie (the evening of 12 Dec 2026):
  // what the launcher said about the song just picked, and while it is read.
  const [songNote, setSongNote] = useState<string | null>(null);
  const [songBusy, setSongBusy] = useState(false);
  const [list, setList] = useState<MontageListItem[]>(savedList);
  const [previews, setPreviews] = useState<MontageFile[]>([]);
  const [camera, setCamera] = useState<MontageCameraSession | null>(null);
  // The recording being read: an answer for one the player has since moved
  // off is dropped.
  const readingFor = useRef<string | null>(null);

  const busy = run !== null && BUSY.includes(run.state);

  const change = (part: Partial<MontageOptions>) => {
    setOptions((current) => {
      const next = { ...current, ...part };
      rememberOptions(next);
      return next;
    });
  };

  const loadDemos = useCallback(() => {
    bridge
      .invoke('demos/list')
      .then((answer) => setDemos(answer.demos.filter((demo) => (demo.own || demo.gotv) && !demo.writing)))
      .catch(() => setDemos((current) => current ?? []));
  }, []);

  const findServerRecordings = () => {
    setServerBusy(true);
    setServerError(null);
    bridge
      .invoke('montage/server-recordings')
      .then((answer) => setServerList(answer.recordings))
      .catch((reason: unknown) => setServerError(errorText(reason)))
      .finally(() => setServerBusy(false));
  };

  const getRecording = (file: string) => {
    setServerError(null);
    setDownload({ key: `montage|${file}`, state: 'working', percent: -1, file: '', error: '' });
    bridge
      .invoke('montage/get-recording', { file })
      .then(setDownload)
      .catch((reason: unknown) => {
        setDownload(null);
        setServerError(errorText(reason));
      });
  };

  // While a server recording downloads: how far it has got, once a second.
  // When it is here it joins the recordings in step 1.
  const downloading = download?.state === 'working';
  const downloadState = download?.state ?? 'none';
  const downloadKey = download?.key ?? '';
  useEffect(() => {
    if (!downloading) return undefined;
    const timer = window.setInterval(() => {
      bridge
        .invoke('montage/get-recording-status')
        .then((answer) => {
          if (answer.key === downloadKey) setDownload(answer);
        })
        .catch(() => undefined);
    }, 1000);
    return () => window.clearInterval(timer);
  }, [downloading, downloadKey]);
  useEffect(() => {
    if (downloadState !== 'ready') return;
    loadDemos();
    setServerList((current) =>
      current ? current.map((row) => (`montage|${row.file}` === downloadKey ? { ...row, here: true } : row)) : current,
    );
  }, [downloadState, downloadKey, loadDemos]);

  const loadFootage = useCallback(() => {
    bridge
      .invoke('montage/list')
      .then((answer) => {
        setFootage(answer.files);
        setMovieParts(answer.movie?.there ? answer.movie : null);
      })
      .catch(() => setFootage([]));
  }, []);

  // Who may use it, the recordings, the footage, and a run already going
  // (the page can be left and come back to while it films).
  useEffect(() => {
    if (status !== 'ready') return undefined;
    let live = true;
    let again: number | undefined;
    const ask = () => {
      bridge
        .invoke('montage/access')
        .then((answer) => {
          if (!live) return;
          if (!answer.signedIn) {
            again = window.setTimeout(ask, 2000);
            return;
          }
          setAllowed(answer.allowed);
        })
        .catch(() => {
          if (live) setAllowed(false);
        });
    };
    ask();
    bridge
      .invoke('demos/list')
      .then((answer) => {
        if (live) setDemos(answer.demos.filter((demo) => (demo.own || demo.gotv) && !demo.writing));
      })
      .catch(() => {
        if (live) setDemos([]);
      });
    bridge
      .invoke('montage/status')
      .then((answer) => {
        if (live && answer.state !== 'idle') setRun(answer);
      })
      .catch(() => undefined);
    loadFootage();
    return () => {
      live = false;
      if (again !== undefined) window.clearTimeout(again);
    };
  }, [status, loadFootage]);

  // While it films: how it is going, once a second. The footage list is
  // read again whenever another video has been made.
  const madeSoFar = run?.made ?? 0;
  useEffect(() => {
    if (!busy) return undefined;
    const timer = window.setInterval(() => {
      bridge
        .invoke('montage/status')
        .then(setRun)
        .catch(() => undefined);
    }, 1000);
    return () => window.clearInterval(timer);
  }, [busy]);
  const runState = run?.state ?? 'idle';
  useEffect(() => {
    if (runState !== 'idle') loadFootage();
  }, [madeSoFar, runState, loadFootage]);
  // A preview's videos, once it has finished.
  const previewDone = run?.preview === true && runState === 'done';
  useEffect(() => {
    if (!previewDone) return;
    bridge
      .invoke('montage/previews')
      .then((answer) => setPreviews(answer.files))
      .catch(() => setPreviews([]));
  }, [previewDone]);

  // Picks a recording and reads its kills.
  const pick = (demo: DemoFile) => {
    if (busy) return;
    setPicked(demo.file);
    setKills(null);
    setTicked(new Set());
    setFilter('all');
    setReadError(null);
    setError(null);
    setReading(true);
    setServer(demo.gotv);
    readingFor.current = demo.file;
    bridge
      .invoke('montage/read', { demo: demo.file })
      .then((answer) => {
        if (readingFor.current !== demo.file) return;
        setKills(answer.kills);
        // A recording already on the film list comes back with its kills ticked.
        const listed = list.find((item) => item.demo === demo.file);
        if (listed) {
          const there = new Set(answer.kills.map((kill) => kill.tick));
          setTicked(new Set(listed.ticks.filter((tick) => there.has(tick))));
        }
        setTickRate(answer.tickRate);
        setServer(answer.server);
      })
      .catch((reason: unknown) => {
        if (readingFor.current === demo.file) setReadError(explainRecordingError(errorText(reason), t));
      })
      .finally(() => {
        if (readingFor.current === demo.file) setReading(false);
      });
  };

  const fits = useCallback(
    (kill: MontageKill): boolean => {
      if (filter === 'hs') return kill.headshot;
      if (filter === 'multi') return kill.of >= 3;
      if (filter === 'clutch') return kill.versus > 0;
      if (filter === 'special') return kill.wallbang || kill.smoke || kill.noscope;
      return true;
    },
    [filter],
  );

  const shown = useMemo(() => (kills ?? []).filter(fits), [kills, fits]);

  // The shown kills, a round at a time.
  const rounds = useMemo(() => {
    const groups: { round: number; versus: number; kills: MontageKill[] }[] = [];
    for (const kill of shown) {
      const last = groups[groups.length - 1];
      if (last && last.round === kill.round) last.kills.push(kill);
      else groups.push({ round: kill.round, versus: kill.versus, kills: [kill] });
    }
    return groups;
  }, [shown]);

  const toggle = (tick: string) => {
    setTicked((current) => {
      const next = new Set(current);
      if (next.has(tick)) next.delete(tick);
      else next.add(tick);
      return next;
    });
  };

  const tickShown = () => {
    setTicked((current) => {
      const next = new Set(current);
      for (const kill of shown) next.add(kill.tick);
      return next;
    });
  };

  const summary = useMemo(() => {
    const rounds = new Map<number, number>((kills ?? []).map((kill) => [Number(kill.tick), Number(kill.round)]));
    const found = footageOf(
      [...ticked].map(Number), tickRate, options.secondsBefore, options.secondsAfter,
      options.output === 1 ? (tick) => rounds.get(tick) ?? -1 : undefined,
    );
    // A full montage (2 Dec 2026) is one more video: every kill back to back.
    return options.output === 2 && options.format !== 2 && found.files >= 2 ? { ...found, extra: 1 } : { ...found, extra: 0 };
  }, [kills, ticked, tickRate, options.secondsBefore, options.secondsAfter, options.output, options.format]);

  // The view that will be filmed: a recording from the player's own game can
  // only give their own eyes, whatever was chosen for a server recording.
  const view: MontageView = server ? options.view : 'eyes';
  const points = useMemo(() => cameraPoints(pathText), [pathText]);
  // A gun is only in the picture through somebody's eyes.
  const gunLayer = options.layerGun && (view === 'eyes' || view === 'victim');
  // How many finished videos each piece of footage comes to.
  const passes =
    1 + (options.layerDepth ? 1 : 0) + (options.layerNoPlayers ? 1 : 0) + (options.layerGreen ? 1 : 0) + (gunLayer ? 1 : 0);
  const cameraShot = view !== 'eyes' && view !== 'victim' && view !== 'third';
  // A FRAG MOVIE (12 Dec 2026): a rough guess at how long these kills take
  // from start to finish, in minutes. The footage is filmed at 240 pictures a
  // second, once for itself and once more for each layer the edit uses (one
  // for depth, two for the players); a PC films about 16 pictures a second.
  // Then the green screen is cut out and the movie is edited.
  const moviePasses =
    1 + (options.movieDepth && options.hud !== 2 ? 1 : 0) + (options.moviePlayers ? 2 : 0) + (options.movieXray ? 1 : 0);
  const movieMinutes =
    options.output === 3 && ticked.size > 0
      ? (summary.seconds * 240 * moviePasses) / 16 / 60 +
        moviePasses * 1.5 * Math.max(1, Math.ceil(summary.seconds / 50)) +
        (summary.seconds * 240 * (options.moviePlayers ? 2 : 1)) / 25 / 60
      : 0;

  const changePath = (text: string) => {
    setPathText(text);
    setError(null);
    try {
      window.localStorage.setItem(PATH_KEY, text);
    } catch {
      // Nothing to do: the points are simply not remembered.
    }
  };

  // Camera points set inside the game. While the game is open for it, the
  // page asks every two seconds whether it has closed; the points it brings
  // go into the box, after any already there.
  const cameraOpen = camera?.state === 'open';
  useEffect(() => {
    if (!cameraOpen) return undefined;
    const timer = window.setInterval(() => {
      bridge
        .invoke('montage/camera-status')
        .then((answer) => {
          if (answer.state === 'open') return;
          setCamera(answer);
          if (answer.state === 'done' && answer.points.length > 0) {
            const lines = answer.points.map((point) => point.map((value) => value.toFixed(1)).join(' ')).join('\n');
            setPathText((current) => {
              const next = current.trim() ? `${current.replace(/\s+$/, '')}\n${lines}` : lines;
              try {
                window.localStorage.setItem(PATH_KEY, next);
              } catch {
                // Nothing to do: the points are simply not remembered.
              }
              return next;
            });
          }
        })
        .catch(() => undefined);
    }, 2000);
    return () => window.clearInterval(timer);
  }, [cameraOpen]);

  const setPointsInGame = () => {
    if (!picked) return;
    setError(null);
    setCamera({ state: 'open', message: t('mt.cam.game.opening'), points: [] });
    bridge
      .invoke('montage/camera-start', { demo: picked })
      .then(setCamera)
      .catch((reason: unknown) => setCamera({ state: 'failed', message: errorText(reason), points: [] }));
  };

  const keepPaths = (next: SavedPath[]) => {
    setPaths(next);
    try {
      window.localStorage.setItem(PATHS_KEY, JSON.stringify(next));
    } catch {
      // Nothing to do: the paths are simply not remembered.
    }
  };
  // Saving under a name already used replaces that path.
  const savePath = () => {
    const name = pathName.trim().slice(0, 40);
    if (!name || points.length < 2) return;
    keepPaths([{ name, text: pathText }, ...paths.filter((row) => row.name !== name)].slice(0, 40));
  };

  // Starts filming.
  const film = (preview: boolean) => {
    if (!picked || ticked.size === 0) {
      setError(t('mt.pickFirst'));
      return;
    }
    if (view === 'custom' && points.length < 2) {
      setError(t('mt.cam.points.need'));
      return;
    }
    setError(null);
    setPreviews([]);
    // Shown as working straight away: reading the recording again (when the
    // page did not just read it) takes a few seconds before the answer comes.
    // A preview films the ticked layers too (29 Nov 2026, afternoon).
    setRun({
      state: 'working', message: '', percent: 0, made: 0, pieces: summary.files * passes, folder: '',
      preview, queueAt: 0, queueOf: 0,
    });
    const chosen: MontageOptions = { ...options, view, layerGun: gunLayer, cameraFiles: options.cameraFiles && cameraShot };
    if (view === 'custom') chosen.cameraPath = points;
    // What a frag movie's log and summary call this recording ("Mirage, 28 Nov").
    const demo = demos?.find((row) => row.file === picked);
    const label = [demo ? mapTitle(demo.map) || demo.title : picked, demo ? shortWhen(demo.playedAt) : '']
      .filter(Boolean)
      .join(', ')
      .slice(0, 80);
    bridge
      .invoke('montage/film', { demo: picked, ticks: [...ticked], options: chosen, preview, label })
      .then(setRun)
      .catch((reason: unknown) => {
        setRun(null);
        setError(errorText(reason));
      });
  };

  const watchPreview = (file: string) => {
    bridge.invoke('montage/watch-preview', { file }).catch((reason: unknown) => setError(errorText(reason)));
  };

  const changeList = (next: MontageListItem[]) => {
    setList(next);
    rememberList(next);
  };

  // The picked kills of this recording go on the film list, with its view and
  // camera points. Adding a recording already there replaces its entry.
  const addToList = () => {
    if (!picked || ticked.size === 0) {
      setError(t('mt.pickFirst'));
      return;
    }
    if (view === 'custom' && points.length < 2) {
      setError(t('mt.cam.points.need'));
      return;
    }
    const demo = demos?.find((row) => row.file === picked);
    const label = [demo ? mapTitle(demo.map) || demo.title : picked, demo ? shortWhen(demo.playedAt) : '']
      .filter(Boolean)
      .join(', ')
      .slice(0, 80);
    const item: MontageListItem = { demo: picked, label, ticks: [...ticked], view };
    if (view === 'custom') item.cameraPath = points;
    const at = list.findIndex((row) => row.demo === picked);
    if (at < 0 && list.length >= 50) {
      setError(t('mt.list.full'));
      return;
    }
    setError(null);
    changeList(at >= 0 ? list.map((row, index) => (index === at ? item : row)) : [...list, item]);
  };

  // Starts filming everything on the list.
  const filmList = () => {
    if (list.length === 0) return;
    setError(null);
    setPreviews([]);
    setRun({
      state: 'working', message: '', percent: 0, made: 0, pieces: 0, folder: '', preview: false,
      queueAt: 1, queueOf: list.length,
    });
    // Each recording's view comes from its own entry; the gun layer is only
    // filmed for the ones seen through somebody's eyes.
    const chosen: MontageOptions = { ...options };
    delete chosen.cameraPath;
    bridge
      .invoke('montage/film-list', { items: list, options: chosen })
      .then(setRun)
      .catch((reason: unknown) => {
        setRun(null);
        setError(errorText(reason));
      });
  };

  // When the film list has been filmed it is emptied: the videos are in the
  // footage list below. Only a list this page saw being filmed: one that
  // finished before the page was opened says nothing about the list on it now.
  // (12 Dec 2026: a frag movie of the one open recording is filmed as a list
  // of its own, `solo`; the page's film list is left alone after it.)
  const listRunning = busy && (run?.queueOf ?? 0) > 0 && !run?.solo;
  const sawList = useRef(false);
  useEffect(() => {
    if (listRunning) sawList.current = true;
  }, [listRunning]);
  const listFinished = runState === 'done' && (run?.queueOf ?? 0) > 0 && !run?.solo;
  useEffect(() => {
    if (!listFinished || !sawList.current) return;
    sawList.current = false;
    setList([]);
    rememberList([]);
  }, [listFinished]);

  const listKills = list.reduce((total, item) => total + item.ticks.length, 0);
  const onList = picked !== null && list.some((item) => item.demo === picked);

  const show = (file?: string) => {
    bridge.invoke('montage/show', file ? { file } : {}).catch((reason: unknown) => setError(errorText(reason)));
  };

  const openWith = (file: string) => {
    bridge.invoke('montage/open-with', { file }).catch((reason: unknown) => setError(errorText(reason)));
  };

  // THE FRAG MOVIE (12 Dec 2026): the last movie's filmed clips edited again
  // with the settings on the page now, and those clips deleted.
  const editAgain = () => {
    setError(null);
    setPreviews([]);
    setRun({
      state: 'encoding', message: '', percent: 0, made: 0, pieces: 0, folder: '', preview: false,
      queueAt: 0, queueOf: 0,
    });
    const chosen: MontageOptions = { ...options, output: 3 };
    delete chosen.cameraPath;
    bridge
      .invoke('montage/movie-again', { options: chosen })
      .then(setRun)
      .catch((reason: unknown) => {
        setRun(null);
        setError(errorText(reason));
      });
  };

  // A song for the frag movie: the launcher copies it into cs_montage\_music
  // and finds its beat, then the movie is cut to it.
  const pickMusic = () => {
    setSongBusy(true);
    setError(null);
    bridge
      .invoke('montage/pick-music')
      .then((answer) => {
        if (!answer.cancelled && answer.file) {
          change({ movieMusic: answer.file });
          setSongNote(answer.message ?? null);
        }
      })
      .catch((reason: unknown) => setError(errorText(reason)))
      .finally(() => setSongBusy(false));
  };

  const clearMovieParts = () => {
    bridge
      .invoke('montage/movie-clear')
      .catch((reason: unknown) => setError(errorText(reason)))
      .finally(loadFootage);
  };

  const remove = (file: string) => {
    bridge
      .invoke('montage/delete', { file })
      .catch((reason: unknown) => setError(errorText(reason)))
      .finally(loadFootage);
  };

  const tags = (kill: MontageKill): string[] => [
    kill.headshot ? t('mt.tag.hs') : '',
    kill.wallbang ? t('mt.tag.wallbang') : '',
    kill.smoke ? t('mt.tag.smoke') : '',
    kill.noscope ? t('mt.tag.noscope') : '',
    kill.blind ? t('mt.tag.blind') : '',
    kill.air ? t('mt.tag.air') : '',
  ].filter(Boolean);

  if (allowed === null) {
    return (
      <Panel title={t('mt.title')} subtitle={t('mt.sub')}>
        <p className="row__meta">{t('mt.checking')}</p>
      </Panel>
    );
  }
  if (!allowed) {
    return (
      <Panel title={t('mt.title')} subtitle={t('mt.sub')}>
        <div className="empty-state">
          <p className="empty-state__detail">{t('mt.locked')}</p>
        </div>
      </Panel>
    );
  }

  const filming = run?.state === 'filming' && run.percent > 0;

  return (
    <div className="montage">
      <Panel title={t('mt.title')} subtitle={t('mt.sub')}>
        {/* 1. The recording. */}
        <section className="montage__step">
          <h3 className="montage__step-title">{t('mt.step1')}</h3>
          <p className="row__meta row__meta--wrap">{t('mt.step1.hint')}</p>
          {demos === null ? (
            <p className="row__meta">{t('mt.reading')}</p>
          ) : demos.length === 0 ? (
            <div className="empty-state">
              <p className="empty-state__detail">{t('mt.noRecordings')}</p>
            </div>
          ) : (
            <div className="montage__recordings" role="list">
              {demos.map((demo) => {
                const art = picture(demo.map);
                const on = demo.file === picked;
                return (
                  <button
                    key={demo.file}
                    type="button"
                    role="listitem"
                    className={`montage__recording${on ? ' montage__recording--on' : ''}`}
                    aria-current={on ? 'true' : undefined}
                    disabled={busy}
                    onClick={() => pick(demo)}
                  >
                    <span className="montage__thumb" aria-hidden="true">
                      {art && <img src={art} alt="" loading="lazy" />}
                    </span>
                    <span className="montage__recording-text">
                      <span className="montage__recording-title">{demo.title || demo.map || demo.file}</span>
                      <span className="row__meta">{shortWhen(demo.playedAt)}</span>
                      {demo.gotv && <span className="montage__tag montage__tag--own-line">{t('mt.tag.server')}</span>}
                    </span>
                  </button>
                );
              })}
            </div>
          )}

          {/* The game servers' recordings of the player's own matches. */}
          <div className="montage__server">
            <div className="montage__server-head">
              <div className="montage__server-text">
                <span className="montage__field-label">{t('mt.srv.title')}</span>
                <span className="row__meta row__meta--wrap">{t('mt.srv.hint')}</span>
              </div>
              <button type="button" className="btn btn--secondary" disabled={serverBusy} onClick={findServerRecordings}>
                {t('mt.srv.find')}
              </button>
            </div>
            {serverError && <p className="notice notice--warning">{serverError}</p>}
            {download?.state === 'failed' && download.error && (
              <p className="notice notice--warning">{download.error}</p>
            )}
            {serverBusy && serverList === null ? (
              <p className="row__meta">{t('mt.reading')}</p>
            ) : serverList && serverList.length === 0 ? (
              <p className="row__meta">{t('mt.srv.none')}</p>
            ) : serverList ? (
              <div className="montage__server-rows" role="list">
                {serverList.map((row) => {
                  const mine = download !== null && download.key === `montage|${row.file}`;
                  const going = mine && download.state === 'working';
                  const here = row.here || (mine && download.state === 'ready');
                  return (
                    <div key={row.file} className="montage__server-row" role="listitem">
                      <span className="montage__server-name">
                        <span className="montage__recording-title">{mapTitle(row.map) || row.file}</span>
                        <span className="row__meta">{shortWhen(row.playedAt)}</span>
                      </span>
                      {here ? (
                        <span className="montage__tag">{t('mt.srv.here')}</span>
                      ) : (
                        <button
                          type="button"
                          className="btn btn--secondary"
                          disabled={downloading}
                          onClick={() => getRecording(row.file)}
                        >
                          {going
                            ? t('mt.srv.downloading').replace('{n}', String(Math.max(0, download.percent)))
                            : t('mt.srv.download')}
                        </button>
                      )}
                    </div>
                  );
                })}
              </div>
            ) : null}
          </div>
        </section>

        {/* 2. The kills. */}
        {picked && (
          <section className="montage__step" aria-live="polite">
            <h3 className="montage__step-title">{t('mt.step2')}</h3>
            {reading ? (
              <p className="row__meta">{t('mt.reading')}</p>
            ) : readError ? (
              <p className="notice notice--warning">{readError}</p>
            ) : kills && kills.length === 0 ? (
              <p className="row__meta">{t('mt.noKills')}</p>
            ) : kills ? (
              <>
                <div className="montage__bar">
                  <nav className="tabs" aria-label={t('mt.step2')}>
                    {(['all', 'hs', 'multi', 'clutch', 'special'] as const).map((id) => (
                      <button
                        key={id}
                        type="button"
                        className={`tab${filter === id ? ' tab--current' : ''}`}
                        aria-current={filter === id ? 'page' : undefined}
                        onClick={() => setFilter(id)}
                      >
                        {t(
                          id === 'all' ? 'mt.filter.all'
                            : id === 'hs' ? 'mt.filter.hs'
                              : id === 'multi' ? 'mt.filter.multi'
                                : id === 'clutch' ? 'mt.filter.clutch'
                                  : 'mt.filter.special',
                        )}
                      </button>
                    ))}
                  </nav>
                  <div className="montage__bar-actions">
                    <button type="button" className="btn btn--secondary" disabled={busy || shown.length === 0} onClick={tickShown}>
                      {t('mt.selectShown')}
                    </button>
                    <button
                      type="button"
                      className="btn btn--secondary"
                      disabled={busy || ticked.size === 0}
                      onClick={() => setTicked(new Set())}
                    >
                      {t('mt.clear')}
                    </button>
                  </div>
                </div>
                <div className="montage__rounds">
                  {rounds.map((group) => (
                    <div key={group.round} className="montage__round">
                      <p className="overline montage__round-title">
                        {t('mt.round').replace('{n}', String(group.round))}
                        {group.versus > 0 && (
                          <span className="montage__tag montage__tag--strong">
                            {t('mt.tag.clutch').replace('{n}', String(group.versus))}
                          </span>
                        )}
                      </p>
                      {group.kills.map((kill) => {
                        const on = ticked.has(kill.tick);
                        return (
                          <label key={kill.tick} className={`montage__kill${on ? ' montage__kill--on' : ''}`}>
                            <input
                              type="checkbox"
                              className="montage__check"
                              checked={on}
                              disabled={busy}
                              onChange={() => toggle(kill.tick)}
                            />
                            <span className="montage__kill-main">
                              <span className="montage__kill-weapon">{kill.weapon}</span>
                              <span className="montage__kill-victim">{kill.victim}</span>
                            </span>
                            <span className="montage__kill-tags">
                              {tags(kill).map((tag) => (
                                <span key={tag} className="montage__tag">
                                  {tag}
                                </span>
                              ))}
                            </span>
                            <span className="row__meta montage__kill-when">
                              {kill.of > 1
                                ? `${t('mt.killOf').replace('{n}', String(kill.number)).replace('{of}', String(kill.of))} · `
                                : ''}
                              {roundClock(kill.time)}
                            </span>
                          </label>
                        );
                      })}
                    </div>
                  ))}
                </div>
              </>
            ) : null}
          </section>
        )}

        {/* 3. The look, and Film. */}
        {picked && kills && kills.length > 0 && (
          <section className="montage__step">
            <h3 className="montage__step-title">{t('mt.step3')}</h3>

            {/* Whose eyes, or which camera. */}
            <div className="montage__view">
              <label className="montage__field">
                <span className="montage__field-label">{t('mt.view')}</span>
                <select
                  className="field"
                  value={view}
                  disabled={busy || !server}
                  onChange={(event) => change({ view: event.target.value as MontageView })}
                >
                  {VIEWS.map((id) => (
                    <option key={id} value={id}>
                      {t(VIEW_WORDS[id])}
                    </option>
                  ))}
                </select>
                {!server && <span className="row__meta row__meta--wrap">{t('mt.view.needsServer')}</span>}
              </label>

              {PLANNED.includes(view) && (
                <div className="montage__look">
                  <label className="montage__field">
                    <span className="montage__field-label">
                      {t('mt.cam.distance')}:{' '}
                      <strong>{t('mt.percent').replace('{n}', String(Math.round(options.cameraDistance * 100)))}</strong>
                    </span>
                    <input
                      className="slider"
                      type="range"
                      min={40}
                      max={300}
                      step={10}
                      value={Math.round(options.cameraDistance * 100)}
                      disabled={busy}
                      aria-label={t('mt.cam.distance')}
                      onChange={(event) => change({ cameraDistance: Number(event.target.value) / 100 })}
                    />
                  </label>
                  <label className="montage__field">
                    <span className="montage__field-label">
                      {t('mt.cam.height')}: <strong>{options.cameraHeight > 0 ? `+${options.cameraHeight}` : options.cameraHeight}</strong>
                    </span>
                    <input
                      className="slider"
                      type="range"
                      min={-60}
                      max={600}
                      step={10}
                      value={options.cameraHeight}
                      disabled={busy}
                      aria-label={t('mt.cam.height')}
                      onChange={(event) => change({ cameraHeight: Number(event.target.value) })}
                    />
                  </label>
                  {view === 'orbit' && (
                    <label className="montage__field">
                      <span className="montage__field-label">
                        {t('mt.cam.sweep')}:{' '}
                        <strong>{t('mt.degrees').replace('{n}', String(Math.abs(options.cameraSweep)))}</strong>
                      </span>
                      <input
                        className="slider"
                        type="range"
                        min={20}
                        max={360}
                        step={10}
                        value={Math.abs(options.cameraSweep)}
                        disabled={busy}
                        aria-label={t('mt.cam.sweep')}
                        onChange={(event) => change({ cameraSweep: Number(event.target.value) })}
                      />
                    </label>
                  )}
                  {(view === 'orbit' || view === 'side') && (
                    <label className="montage__field">
                      <span className="montage__field-label">{t('mt.cam.side')}</span>
                      <select
                        className="field"
                        value={options.cameraSide}
                        disabled={busy}
                        onChange={(event) => change({ cameraSide: Number(event.target.value) })}
                      >
                        <option value={1}>{t('mt.cam.right')}</option>
                        <option value={-1}>{t('mt.cam.left')}</option>
                      </select>
                    </label>
                  )}
                  <p className="row__meta row__meta--wrap montage__wide">{t('mt.cam.walls')}</p>
                </div>
              )}

              {view === 'custom' && (
                <div className="montage__field">
                  <span className="montage__field-label">
                    {t('mt.cam.points')}
                    <span className="row__meta">
                      {' · '}
                      {t('mt.cam.points.count').replace('{n}', String(points.length))}
                    </span>
                  </span>
                  <textarea
                    className="field montage__points"
                    aria-label={t('mt.cam.points')}
                    rows={5}
                    spellCheck={false}
                    value={pathText}
                    disabled={busy}
                    placeholder={'-1432.5 -812.0 -103.9 12.4 87.0\n-1210.0 -640.2 -60.0 8.0 112.5'}
                    onChange={(event) => changePath(event.target.value)}
                  />
                  <span className="montage__camera-game">
                    <button
                      type="button"
                      className="btn btn--secondary"
                      disabled={busy || cameraOpen || !server}
                      onClick={setPointsInGame}
                    >
                      {t('mt.cam.game')}
                    </button>
                    <span className="row__meta row__meta--wrap">{t('mt.cam.game.hint')}</span>
                  </span>
                  {camera && camera.state !== 'idle' && camera.message && (
                    <p
                      className={`notice ${
                        camera.state === 'failed' ? 'notice--warning' : camera.state === 'done' ? 'notice--positive' : ''
                      }`}
                    >
                      {camera.message}
                    </p>
                  )}
                  <span className="row__meta row__meta--wrap">{t('mt.cam.points.hint')}</span>
                  <span className="row__meta row__meta--wrap">{t('mt.cam.points.more')}</span>
                  <span className="row__meta row__meta--wrap">{t('mt.cam.points.hlae')}</span>
                  <span className="montage__paths">
                    <select
                      className="field"
                      value=""
                      disabled={busy || paths.length === 0}
                      aria-label={t('mt.cam.saved')}
                      onChange={(event) => {
                        const chosen = paths.find((row) => row.name === event.target.value);
                        if (chosen) {
                          changePath(chosen.text);
                          setPathName(chosen.name);
                        }
                      }}
                    >
                      <option value="">{t('mt.cam.saved')}</option>
                      {paths.map((row) => (
                        <option key={row.name} value={row.name}>
                          {row.name}
                        </option>
                      ))}
                    </select>
                    <input
                      className="field"
                      type="text"
                      maxLength={40}
                      value={pathName}
                      disabled={busy}
                      placeholder={t('mt.cam.name')}
                      aria-label={t('mt.cam.name')}
                      onChange={(event) => setPathName(event.target.value)}
                    />
                    <button
                      type="button"
                      className="btn btn--secondary"
                      disabled={busy || points.length < 2 || pathName.trim() === ''}
                      onClick={savePath}
                    >
                      {t('mt.cam.save')}
                    </button>
                    <button
                      type="button"
                      className="btn btn--secondary"
                      disabled={busy || !paths.some((row) => row.name === pathName.trim())}
                      onClick={() => keepPaths(paths.filter((row) => row.name !== pathName.trim()))}
                    >
                      {t('mt.delete')}
                    </button>
                  </span>
                </div>
              )}

              {cameraShot && (
                <SettingSwitch
                  label={t('mt.cam.files')}
                  hint={t('mt.cam.files.hint')}
                  checked={options.cameraFiles}
                  disabled={busy}
                  onChange={(next) => change({ cameraFiles: next })}
                />
              )}
            </div>

            <div className="montage__look">
              <label className="montage__field">
                <span className="montage__field-label">{t('mt.fps')}</span>
                <select
                  className="field"
                  value={options.framesPerSecond}
                  disabled={busy}
                  onChange={(event) => change({ framesPerSecond: Number(event.target.value) })}
                >
                  {FRAME_RATES.map((rate) => (
                    <option key={rate} value={rate}>
                      {rate}
                    </option>
                  ))}
                </select>
                <span className="row__meta row__meta--wrap">
                  {options.blur > 0 && options.format !== 2
                    ? t('mt.fps.blurred')
                        .split('{filmed}')
                        .join(String(blurFilmedRate(options.framesPerSecond, options.blur)))
                        .split('{fps}')
                        .join(String(options.framesPerSecond))
                        .split('{n}')
                        .join(String(options.blur))
                    : t('mt.fps.out').split('{fps}').join(String(options.framesPerSecond))}{' '}
                  {t('mt.fps.hint')}
                </span>
              </label>

              <label className="montage__field">
                <span className="montage__field-label">{t('mt.output')}</span>
                <select
                  className="field"
                  value={options.output}
                  disabled={busy}
                  onChange={(event) => change({ output: Number(event.target.value) })}
                >
                  <option value={0}>{t('mt.output.clip')}</option>
                  <option value={1}>{t('mt.output.round')}</option>
                  <option value={2}>{t('mt.output.full')}</option>
                  <option value={3}>{t('mt.output.movie')}</option>
                </select>
                <span className="row__meta row__meta--wrap">
                  {t(
                    options.output === 1
                      ? 'mt.output.round.hint'
                      : options.output === 2
                        ? 'mt.output.full.hint'
                        : options.output === 3
                          ? 'mt.output.movie.hint'
                          : 'mt.output.clip.hint',
                  )}
                </span>
              </label>

              {/* MAKE AND EDIT VIDEO (12 Dec 2026): how the frag movie is edited. */}
              {options.output === 3 && (
                <div className="montage__movie">
                  <span className="montage__field-label">{t('mt.output.movie')}</span>
                  <p className="row__meta row__meta--wrap">{t('mt.movie.about')}</p>
                  <p className="notice notice--warning">{t('mt.movie.long')}</p>
                  {movieMinutes > 0 && (
                    <p className="row__meta row__meta--wrap">
                      {movieMinutes < 90
                        ? t('mt.movie.estimate.minutes').replace('{n}', String(Math.max(10, Math.round(movieMinutes / 10) * 10)))
                        : t('mt.movie.estimate.hours').replace('{n}', String(Math.round(movieMinutes / 30) / 2))}
                    </p>
                  )}
                  <div className="montage__field">
                    <span className="montage__field-label">{t('mt.movie.song')}</span>
                    <span className="row__meta row__meta--wrap">
                      <strong>{options.movieMusic ? options.movieMusic : t('mt.movie.song.none')}</strong>
                    </span>
                    <div className="montage__song">
                      <button type="button" className="btn btn--secondary" disabled={busy || songBusy} onClick={pickMusic}>
                        {songBusy ? t('mt.movie.song.reading') : t('mt.movie.song.pick')}
                      </button>
                      {options.movieMusic && (
                        <button
                          type="button"
                          className="btn btn--secondary"
                          disabled={busy || songBusy}
                          onClick={() => {
                            change({ movieMusic: '' });
                            setSongNote(null);
                          }}
                        >
                          {t('mt.movie.song.remove')}
                        </button>
                      )}
                    </div>
                    <span className="row__meta row__meta--wrap">{songNote ?? t('mt.movie.song.hint')}</span>
                  </div>
                  <div className="montage__look">
                    <label className="montage__field">
                      <span className="montage__field-label">{t('mt.movie.look')}</span>
                      <select
                        className="field"
                        value={options.movieLook}
                        disabled={busy}
                        onChange={(event) => change({ movieLook: Number(event.target.value) })}
                      >
                        <option value={0}>{t('mt.movie.look.clean')}</option>
                        <option value={1}>{t('mt.movie.look.cinematic')}</option>
                        <option value={2}>{t('mt.movie.look.hard')}</option>
                        <option value={3}>{t('mt.movie.look.hype')}</option>
                      </select>
                      <span className="row__meta row__meta--wrap">
                        {t(
                          options.movieLook === 1
                            ? 'mt.movie.look.cinematic.hint'
                            : options.movieLook === 2
                              ? 'mt.movie.look.hard.hint'
                              : options.movieLook === 3
                                ? 'mt.movie.look.hype.hint'
                                : 'mt.movie.look.clean.hint',
                        )}
                      </span>
                    </label>
                    <label className="montage__field">
                      <span className="montage__field-label">{t('mt.movie.name')}</span>
                      <input
                        className="field"
                        type="text"
                        maxLength={60}
                        value={options.movieTitle}
                        disabled={busy}
                        onChange={(event) => change({ movieTitle: event.target.value.slice(0, 60) })}
                      />
                      <span className="row__meta row__meta--wrap">{t('mt.movie.name.hint')}</span>
                    </label>
                    <label className="montage__field">
                      <span className="montage__field-label">{t('mt.movie.tempo')}</span>
                      <select
                        className="field"
                        value={options.movieTempo}
                        disabled={busy || options.movieMusic !== ''}
                        onChange={(event) => change({ movieTempo: Number(event.target.value) })}
                      >
                        {MOVIE_TEMPOS.map((tempo) => (
                          <option key={tempo} value={tempo}>
                            {tempo === 0 ? t('mt.movie.tempo.off') : t('mt.movie.tempo.bpm').replace('{n}', String(tempo))}
                          </option>
                        ))}
                      </select>
                      <span className="row__meta row__meta--wrap">
                        {t(options.movieMusic !== '' ? 'mt.movie.tempo.song' : 'mt.movie.tempo.hint')}
                      </span>
                    </label>
                    <label className="montage__field">
                      <span className="montage__field-label">{t('mt.movie.order')}</span>
                      <select
                        className="field"
                        value={options.movieOrder}
                        disabled={busy}
                        onChange={(event) => change({ movieOrder: Number(event.target.value) })}
                      >
                        <option value={0}>{t('mt.movie.order.best')}</option>
                        <option value={1}>{t('mt.movie.order.filmed')}</option>
                      </select>
                    </label>
                  </div>
                  <div className="montage__switches">
                    <SettingSwitch
                      label={t('mt.movie.depth')}
                      hint={t('mt.movie.depth.hint')}
                      checked={options.movieDepth}
                      disabled={busy}
                      onChange={(next) => change({ movieDepth: next })}
                    />
                    <SettingSwitch
                      label={t('mt.movie.players')}
                      hint={t('mt.movie.players.hint')}
                      checked={options.moviePlayers}
                      disabled={busy}
                      onChange={(next) => change({ moviePlayers: next })}
                    />
                    <SettingSwitch
                      label={t('mt.movie.speed')}
                      hint={t('mt.movie.speed.hint')}
                      checked={options.movieSpeed}
                      disabled={busy}
                      onChange={(next) => change({ movieSpeed: next })}
                    />
                    <SettingSwitch
                      label={t('mt.movie.victims')}
                      hint={t('mt.movie.victims.hint')}
                      checked={options.movieVictims}
                      disabled={busy}
                      onChange={(next) => change({ movieVictims: next })}
                    />
                    <SettingSwitch
                      label={t('mt.movie.xray')}
                      hint={t('mt.movie.xray.hint')}
                      checked={options.movieXray}
                      disabled={busy}
                      onChange={(next) => change({ movieXray: next })}
                    />
                    {options.movieXray && (
                      <SettingSwitch
                        label={t('mt.movie.xray.auto')}
                        hint={t('mt.movie.xray.auto.hint')}
                        checked={options.movieXrayAuto}
                        disabled={busy}
                        onChange={(next) => change({ movieXrayAuto: next })}
                      />
                    )}
                    {options.movieXray && !options.movieXrayAuto && (
                      <div style={{ display: 'flex', gap: 24, flexWrap: 'wrap', alignItems: 'center' }}>
                        <label className="montage__field">
                          <span className="montage__field-label">{t('mt.movie.xray.enemy')}</span>
                          <input
                            type="color"
                            value={options.movieXrayEnemy}
                            disabled={busy}
                            onChange={(event) => change({ movieXrayEnemy: chamsColour(event.target.value) })}
                          />
                        </label>
                        <label className="montage__field">
                          <span className="montage__field-label">{t('mt.movie.xray.team')}</span>
                          <input
                            type="color"
                            value={options.movieXrayTeam}
                            disabled={busy}
                            onChange={(event) => change({ movieXrayTeam: chamsColour(event.target.value) })}
                          />
                        </label>
                      </div>
                    )}
                    <SettingSwitch
                      label={t('mt.movie.ending')}
                      hint={t('mt.movie.ending.hint')}
                      checked={options.movieEnding}
                      disabled={busy}
                      onChange={(next) => change({ movieEnding: next })}
                    />
                  </div>
                  <p className="row__meta row__meta--wrap">{t('mt.movie.sets')}</p>
                </div>
              )}

              <label className="montage__field">
                <span className="montage__field-label">
                  {t('mt.fov')}: <strong>{options.fieldOfView}</strong>
                </span>
                <input
                  className="slider"
                  type="range"
                  min={90}
                  max={130}
                  step={1}
                  value={options.fieldOfView}
                  disabled={busy}
                  aria-label={t('mt.fov')}
                  onChange={(event) => change({ fieldOfView: Number(event.target.value) })}
                />
                <span className="row__meta row__meta--wrap">{t('mt.fov.hint')}</span>
              </label>

              <label className="montage__field">
                <span className="montage__field-label">{t('mt.hud')}</span>
                <select
                  className="field"
                  value={options.hud}
                  disabled={busy}
                  onChange={(event) => change({ hud: Number(event.target.value) })}
                >
                  <option value={1}>{t('mt.hud.feed')}</option>
                  <option value={0}>{t('mt.hud.none')}</option>
                  <option value={2}>{t('mt.hud.all')}</option>
                </select>
              </label>

              <label className="montage__field">
                <span className="montage__field-label">{t('mt.size')}</span>
                <select
                  className="field"
                  value={options.height}
                  disabled={busy}
                  onChange={(event) => change({ height: Number(event.target.value) })}
                >
                  {HEIGHTS.map((height) => (
                    <option key={height} value={height}>
                      {`${Math.round((height * 16) / 9)} × ${height}`}
                    </option>
                  ))}
                </select>
              </label>

              <label className="montage__field">
                <span className="montage__field-label">{t('mt.format')}</span>
                <select
                  className="field"
                  value={options.format}
                  disabled={busy}
                  onChange={(event) => change({ format: Number(event.target.value) })}
                >
                  <option value={0}>{t('mt.format.mp4')}</option>
                  <option value={1}>{t('mt.format.prores')}</option>
                  <option value={2}>{t('mt.format.pictures')}</option>
                </select>
              </label>

              <label className="montage__field">
                <span className="montage__field-label">{t('mt.quality')}</span>
                <select
                  className="field"
                  value={options.quality}
                  disabled={busy || options.format !== 0}
                  onChange={(event) => change({ quality: Number(event.target.value) })}
                >
                  <option value={0}>{t('mt.quality.high')}</option>
                  <option value={1}>{t('mt.quality.max')}</option>
                </select>
              </label>

              <label className="montage__field">
                <span className="montage__field-label">{t('mt.blur')}</span>
                <select
                  className="field"
                  value={options.format === 2 ? 0 : options.blur}
                  disabled={busy || options.format === 2}
                  onChange={(event) => change({ blur: Number(event.target.value) })}
                >
                  <option value={0}>{t('mt.blur.off')}</option>
                  <option value={60}>{t('mt.blur.to').replace('{n}', '60')}</option>
                  <option value={30}>{t('mt.blur.to').replace('{n}', '30')}</option>
                </select>
              </label>

              <label className="montage__field">
                <span className="montage__field-label">
                  {t('mt.before')}: <strong>{t('mt.seconds').replace('{n}', String(options.secondsBefore))}</strong>
                </span>
                <input
                  className="slider"
                  type="range"
                  min={1}
                  max={10}
                  step={0.5}
                  value={options.secondsBefore}
                  disabled={busy}
                  aria-label={t('mt.before')}
                  onChange={(event) => change({ secondsBefore: Number(event.target.value) })}
                />
              </label>

              <label className="montage__field">
                <span className="montage__field-label">
                  {t('mt.after')}: <strong>{t('mt.seconds').replace('{n}', String(options.secondsAfter))}</strong>
                </span>
                <input
                  className="slider"
                  type="range"
                  min={0.5}
                  max={6}
                  step={0.5}
                  value={options.secondsAfter}
                  disabled={busy}
                  aria-label={t('mt.after')}
                  onChange={(event) => change({ secondsAfter: Number(event.target.value) })}
                />
              </label>
            </div>

            <div className="montage__switches">
              <SettingSwitch
                label={t('mt.ownKills')}
                hint={t('mt.ownKills.hint')}
                checked={!options.everyKill}
                disabled={busy || options.hud === 0}
                onChange={(next) => change({ everyKill: !next })}
              />
              <SettingSwitch
                label={t('mt.crosshair')}
                checked={options.crosshair}
                disabled={busy}
                onChange={(next) => change({ crosshair: next })}
              />
              <SettingSwitch
                label={t('mt.gun')}
                checked={options.showGun}
                disabled={busy}
                onChange={(next) => change({ showGun: next })}
              />
              <SettingSwitch
                label={t('mt.voiceChat')}
                hint={t('mt.voiceChat.hint')}
                checked={options.voiceChat}
                disabled={busy}
                onChange={(next) => change({ voiceChat: next })}
              />
              <SettingSwitch
                label={t('mt.watermark')}
                hint={t('mt.watermark.hint')}
                checked={options.watermark}
                disabled={busy}
                onChange={(next) => change({ watermark: next })}
              />
            </div>

            <fieldset className="montage__layers" disabled={busy}>
              <legend className="montage__field-label">{t('mt.layers')}</legend>
              <label className="montage__layer">
                <input
                  type="checkbox"
                  className="montage__check"
                  checked={options.layerDepth}
                  onChange={(event) => change({ layerDepth: event.target.checked })}
                />
                <span>{t('mt.layer.depth')}</span>
              </label>
              <label className="montage__layer">
                <input
                  type="checkbox"
                  className="montage__check"
                  checked={options.layerNoPlayers}
                  onChange={(event) => change({ layerNoPlayers: event.target.checked })}
                />
                <span>{t('mt.layer.noPlayers')}</span>
              </label>
              <label className="montage__layer">
                <input
                  type="checkbox"
                  className="montage__check"
                  checked={options.layerGreen}
                  onChange={(event) => change({ layerGreen: event.target.checked })}
                />
                <span>{t('mt.layer.green')}</span>
              </label>
              <label className={`montage__layer${cameraShot || view === 'third' ? ' montage__layer--off' : ''}`}>
                <input
                  type="checkbox"
                  className="montage__check"
                  checked={gunLayer}
                  disabled={cameraShot || view === 'third'}
                  onChange={(event) => change({ layerGun: event.target.checked })}
                />
                <span>{t('mt.layer.gun')}</span>
              </label>
              <label className="montage__layer">
                <input
                  type="checkbox"
                  className="montage__check"
                  checked={options.layerXray}
                  onChange={(event) => change({ layerXray: event.target.checked })}
                />
                <span>{t('mt.layer.xray')}</span>
              </label>
              {(cameraShot || view === 'third') && (
                <p className="row__meta row__meta--wrap">{t('mt.layer.gun.eyes')}</p>
              )}
              <p className="row__meta row__meta--wrap">{t('mt.layers.hint')}</p>
              {(options.layerGreen || gunLayer) && (
                <p className="row__meta row__meta--wrap">{t('mt.layers.matte.hint')}</p>
              )}
              {passes > 1 && (
                <SettingSwitch
                  label={t('mt.sameGame')}
                  hint={t('mt.sameGame.hint')}
                  checked={options.sameGame}
                  disabled={busy}
                  onChange={(next) => change({ sameGame: next })}
                />
              )}
            </fieldset>

            <div className="montage__go">
              <p className="montage__summary">
                {ticked.size === 0
                  ? t('mt.pickFirst')
                  : t('mt.summary')
                    .replace('{kills}', String(ticked.size))
                    .replace('{seconds}', String(Math.max(1, Math.round(summary.seconds))))
                    .replace('{files}', String(options.output === 3 ? 1 : summary.files * passes + summary.extra))}
              </p>
              <div className="montage__go-buttons">
                <button
                  type="button"
                  className="btn btn--secondary"
                  disabled={busy || ticked.size === 0}
                  onClick={() => film(true)}
                >
                  {t('mt.preview')}
                </button>
                <button type="button" className="btn btn--secondary" disabled={busy || ticked.size === 0} onClick={addToList}>
                  {onList ? t('mt.list.update') : t('mt.list.add')}
                </button>
                <button type="button" className="btn btn--primary" disabled={busy || ticked.size === 0} onClick={() => film(false)}>
                  {options.output === 3 ? t('mt.movie.make') : t('mt.film')}
                </button>
              </div>
            </div>
            <p className="row__meta row__meta--wrap">{t('mt.preview.hint')}</p>
          </section>
        )}

        {/* The film list: several recordings filmed in one go. */}
        {list.length > 0 && (
          <section className="montage__step montage__list">
            <h3 className="montage__step-title">{t('mt.list')}</h3>
            <p className="row__meta row__meta--wrap">{t('mt.list.hint')}</p>
            {options.output === 3 && <p className="row__meta row__meta--wrap">{t('mt.movie.list')}</p>}
            <div className="montage__list-rows" role="list">
              {list.map((item) => (
                <div key={item.demo} className="montage__list-row" role="listitem">
                  <span className="montage__list-text">
                    <span className="montage__recording-title">{item.label}</span>
                    <span className="row__meta">
                      {[
                        t(item.ticks.length === 1 ? 'mt.list.kill' : 'mt.list.kills').replace('{n}', String(item.ticks.length)),
                        t(VIEW_WORDS[item.view]),
                      ].join(' · ')}
                    </span>
                  </span>
                  <button
                    type="button"
                    className="btn btn--secondary"
                    disabled={busy}
                    onClick={() => changeList(list.filter((row) => row.demo !== item.demo))}
                  >
                    {t('mt.list.remove')}
                  </button>
                </div>
              ))}
            </div>
            <div className="montage__go">
              <p className="montage__summary">
                {t('mt.list.summary')
                  .replace('{recordings}', String(list.length))
                  .replace('{kills}', String(listKills))}
              </p>
              <div className="montage__go-buttons">
                <ConfirmButton armedLabel={t('mt.list.clearSure')} disabled={busy} onConfirm={() => changeList([])}>
                  {t('mt.list.clear')}
                </ConfirmButton>
                <button type="button" className="btn btn--primary" disabled={busy} onClick={filmList}>
                  {t('mt.list.film')}
                </button>
              </div>
            </div>
          </section>
        )}

        {/* How the run is going, or how it ended. */}
        {run && run.state !== 'idle' && (
          <section className="montage__run" aria-live="polite">
            {busy ? (
              <>
                {run.queueOf > 0 && (
                  <p className="overline">
                    {t('mt.list.at').replace('{at}', String(run.queueAt)).replace('{of}', String(run.queueOf))}
                  </p>
                )}
                {run.preview && <p className="overline">{t('mt.preview.making')}</p>}
                <p className="montage__run-line">
                  {filming ? t('mt.filming').replace('{n}', String(run.percent)) : run.message || t('mt.getting')}
                  {run.pieces > 0 && (
                    <span className="row__meta">
                      {' · '}
                      {t('mt.made').replace('{made}', String(run.made)).replace('{total}', String(run.pieces))}
                    </span>
                  )}
                </p>
                <div className="montage__progress" aria-hidden="true">
                  <span
                    className={`montage__progress-fill${filming ? '' : ' montage__progress-fill--waiting'}`}
                    style={filming ? { width: `${run.percent}%` } : undefined}
                  />
                </div>
                <p className="row__meta row__meta--wrap">{t('mt.busyNote')}</p>
              </>
            ) : (
              <>
                <p className={`notice ${run.state === 'done' ? 'notice--positive' : 'notice--warning'}`}>{explainRecordingError(run.message, t)}</p>
                {run.preview && previews.length > 0 && (
                  <div className="montage__files" role="list">
                    {previews.map((file) => (
                      <div key={file.file} className="montage__file" role="listitem">
                        <div className="montage__file-text">
                          <span className="montage__file-title">{file.title}</span>
                          <span className="row__meta">{size(file.bytes)}</span>
                        </div>
                        <div className="montage__file-actions">
                          <button type="button" className="btn btn--secondary" onClick={() => watchPreview(file.file)}>
                            {t('mt.preview.watch')}
                          </button>
                        </div>
                      </div>
                    ))}
                  </div>
                )}
              </>
            )}
          </section>
        )}
        {error && <p className="notice notice--warning">{error}</p>}
      </Panel>

      <Panel
        title={t('mt.footage')}
        actions={
          <button type="button" className="btn btn--secondary" onClick={() => show()}>
            {t('mt.openFolder')}
          </button>
        }
      >
        {movieParts && (
          <div className="montage__movie-parts">
            <p className="row__meta row__meta--wrap">
              {t('mt.movie.parts').replace('{n}', String(movieParts.clips)).replace('{size}', size(movieParts.bytes))}
            </p>
            <div className="montage__file-actions">
              <button type="button" className="btn btn--secondary" disabled={busy} onClick={editAgain}>
                {t('mt.movie.again')}
              </button>
              <ConfirmButton armedLabel={t('mt.deleteSure')} disabled={busy} onConfirm={clearMovieParts}>
                {t('mt.movie.parts.delete')}
              </ConfirmButton>
            </div>
          </div>
        )}
        {footage === null ? (
          <p className="row__meta">{t('mt.reading')}</p>
        ) : footage.length === 0 ? (
          <p className="row__meta">{t('mt.footage.empty')}</p>
        ) : (
          <div className="montage__files" role="list">
            {footage.map((file) => (
              <div key={file.file} className="montage__file" role="listitem">
                <div className="montage__file-text">
                  <span className="montage__file-title">
                    {file.title}
                    {file.pictures && <span className="montage__tag montage__tag--inline">{t('mt.tag.pictures')}</span>}
                  </span>
                  <span className="row__meta">
                    {[shortWhen(file.madeAt), size(file.bytes)].filter(Boolean).join(' · ')}
                  </span>
                </div>
                <div className="montage__file-actions">
                  {!file.pictures && (
                    <button type="button" className="btn btn--secondary" onClick={() => openWith(file.file)}>
                      {t('mt.openWith')}
                    </button>
                  )}
                  <button type="button" className="btn btn--secondary" onClick={() => show(file.file)}>
                    {t('mt.show')}
                  </button>
                  <ConfirmButton armedLabel={t('mt.deleteSure')} onConfirm={() => remove(file.file)}>
                    {t('mt.delete')}
                  </ConfirmButton>
                </div>
              </div>
            ))}
          </div>
        )}
      </Panel>
    </div>
  );
}
