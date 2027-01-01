import { useEffect, useMemo, useRef, useState } from 'react';

import { rarityClass, splitItemName } from './ItemCard';
import type { ResultItem } from './ResultRow';
import { playGameSound } from '../gameSounds';
import { useT } from '../i18n/i18n';
import './UnlockReel.css';

/**
 * The game's unlock reel (R2, 20 Oct 2026), as the opening of a quick open's
 * results: a strip of the run's own pulls slides under the olive needle and
 * stops on the best one. The geometry and timing are Panorama's -- 38 tiles,
 * the winner at tile 35, six seconds on cubic-bezier(.075, .82, .165, 1), a
 * tick for every tile that crosses the needle -- and the tiles are things the
 * run really produced, so nothing on the strip is made up.
 *
 * 22 Oct 2026: the filler tiles come in the case's own proportions -- mostly
 * blue, some purple, the odd pink, a red or a knife about as rarely as a case
 * shows one -- drawn from everything the run produced, where they used to be
 * the run's dearest pulls (a wall of reds and pinks round the winner). And
 * the strip waits for its pictures before it moves, so it no longer starts
 * rolling while the art is still arriving and decoding.
 *
 * It only runs when there is something to roll through (enough different
 * pulls to fill a strip) and never with reduced motion; Skip lands it at
 * once. `onLanded` fires when it stops, which is when the reveal sounds.
 */

const TILES = 38;
const WINNER = 35;
const TILE_WIDTH = 152;
const TILE_GAP = 8;
const PITCH = TILE_WIDTH + TILE_GAP;
const DURATION_MS = 6000;
/** Fewer different pulls than this and a reel would be one item repeated. */
export const REEL_MIN_DISTINCT = 6;

/** CSS cubic-bezier(x1, y1, x2, y2) as a function of progress 0..1. */
function cubicBezier(x1: number, y1: number, x2: number, y2: number): (t: number) => number {
  const cx = 3 * x1;
  const bx = 3 * (x2 - x1) - cx;
  const ax = 1 - cx - bx;
  const cy = 3 * y1;
  const by = 3 * (y2 - y1) - cy;
  const ay = 1 - cy - by;
  const x = (s: number) => ((ax * s + bx) * s + cx) * s;
  const y = (s: number) => ((ay * s + by) * s + cy) * s;
  const dx = (s: number) => (3 * ax * s + 2 * bx) * s + cx;
  return (t: number) => {
    if (t <= 0) return 0;
    if (t >= 1) return 1;
    let s = t;
    for (let i = 0; i < 8; i++) {
      const err = x(s) - t;
      const d = dx(s);
      if (Math.abs(err) < 1e-6 || Math.abs(d) < 1e-6) break;
      s -= err / d;
    }
    return y(Math.min(1, Math.max(0, s)));
  };
}

const REEL_EASE = cubicBezier(0.075, 0.82, 0.165, 1);

/** A small deterministic shuffle, so a re-render never reshuffles the strip. */
function seeded(seed: number): () => number {
  let state = seed >>> 0 || 1;
  return () => {
    state = (state * 1664525 + 1013904223) >>> 0;
    return state / 4294967296;
  };
}

export function reelWorthRunning(items: ResultItem[]): boolean {
  if (typeof window !== 'undefined' && window.matchMedia?.('(prefers-reduced-motion: reduce)').matches) return false;
  return new Set(items.map((item) => item.name)).size >= REEL_MIN_DISTINCT;
}

/**
 * How often a case's reel shows each grade: the published case odds
 * (79.92 / 15.98 / 3.2 / 0.64 / 0.26 %), plus the lower grades a collection
 * package rolls. Only the grades the run actually produced are used, scaled
 * to fill the whole strip.
 */
const GRADE_WEIGHT: Record<string, number> = {
  consumer: 0.8,
  industrial: 0.16,
  milspec: 0.7992,
  restricted: 0.1598,
  classified: 0.032,
  covert: 0.0064,
  contraband: 0.0026,
  gold: 0.0026,
};

export interface ReelStrip {
  tiles: ResultItem[];
  /** Where on the winning tile the needle stops, in px from its middle. */
  landing: number;
}

/** The 38 tiles, the winner at 35, the rest drawn at case odds from the run. */
export function buildReelStrip(pool: ResultItem[], winner: ResultItem): ReelStrip {
  const random = seeded(winner.id);
  const byGrade = new Map<string, ResultItem[]>();
  for (const item of pool) {
    if (item.id === winner.id) continue;
    const grade = rarityClass(item.rarity);
    const list = byGrade.get(grade);
    if (list) list.push(item);
    else byGrade.set(grade, [item]);
  }
  const grades = [...byGrade.keys()];
  const weights = grades.map((grade) => GRADE_WEIGHT[grade] ?? 0.8);
  const total = weights.reduce((sum, weight) => sum + weight, 0);
  // Not the same pull twice in a row when the grade has another to offer.
  const pick = (previous: ResultItem | undefined): ResultItem => {
    if (grades.length === 0) return winner;
    let roll = random() * total;
    let index = 0;
    while (index < grades.length - 1 && roll >= weights[index]!) {
      roll -= weights[index]!;
      index += 1;
    }
    const list = byGrade.get(grades[index]!)!;
    let item = list[Math.floor(random() * list.length)] ?? winner;
    for (let tries = 0; tries < 3 && list.length > 1 && previous && item.name === previous.name; tries++) {
      item = list[Math.floor(random() * list.length)] ?? winner;
    }
    return item;
  };
  const tiles: ResultItem[] = [];
  for (let i = 0; i < TILES; i++) tiles.push(i === WINNER ? winner : pick(tiles[i - 1]));
  const landing = (random() - 0.5) * (TILE_WIDTH - 24);
  return { tiles, landing };
}

/** The pictures a strip shows, to ask for before anything else. */
export function reelArtKeys(strip: ReelStrip): string[] {
  return [...new Set(strip.tiles.map((item) => item.artKey).filter((key) => key !== ''))];
}

/** Longest the strip waits for its pictures before it rolls anyway. */
const ART_WAIT_MS = 1500;

export function UnlockReel({
  strip,
  images,
  onLanded,
  delayMs = 0,
  silent = false,
}: {
  strip: ReelStrip;
  images: Map<string, string>;
  onLanded: () => void;
  /** Hold the strip still at least this long first, e.g. while the card fades in. */
  delayMs?: number;
  /** No ticks. */
  silent?: boolean;
}) {
  const t = useT();
  const mountedAt = useRef(performance.now());

  // Ready to roll: every picture on the strip has arrived and been decoded
  // (or ART_WAIT_MS has gone by). Rolling while thirty-odd images landed and
  // decoded under it was the stutter at the start of the spin.
  const keys = useMemo(() => reelArtKeys(strip), [strip]);
  const [ready, setReady] = useState(false);
  const [gaveUp, setGaveUp] = useState(false);
  useEffect(() => {
    const timer = window.setTimeout(() => setGaveUp(true), ART_WAIT_MS);
    return () => window.clearTimeout(timer);
  }, []);
  const allHere = keys.every((key) => images.has(key));
  useEffect(() => {
    if (ready || (!allHere && !gaveUp)) return undefined;
    let cancelled = false;
    const urls = keys.map((key) => images.get(key)).filter((url): url is string => !!url);
    const decoding = Promise.all(
      urls.map((url) => {
        const img = new Image();
        img.src = url;
        return img.decode().catch(() => undefined);
      }),
    );
    const cap = new Promise((resolve) => window.setTimeout(resolve, gaveUp ? 0 : 1000));
    void Promise.race([decoding, cap]).then(() => {
      if (!cancelled) setReady(true);
    });
    return () => {
      cancelled = true;
    };
    // Once: the first time the pictures are all here, or the wait runs out.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [allHere, gaveUp, ready]);

  // The pictures as they were when the strip started: art that turns up
  // mid-spin waits for the landing instead of re-rendering the strip.
  const [frozen, setFrozen] = useState<Map<string, string> | null>(null);
  useEffect(() => {
    if (ready && !frozen) setFrozen(images);
  }, [ready, frozen, images]);
  const [landedArt, setLandedArt] = useState(false);
  const shown = landedArt || !frozen ? images : frozen;

  const windowRef = useRef<HTMLDivElement | null>(null);
  // Moved by the frame loop directly: re-rendering 38 tiles sixty times a
  // second to move one transform would be the slow way round.
  const stripRef = useRef<HTMLOListElement | null>(null);
  const [landed, setLanded] = useState(false);
  const landedRef = useRef(onLanded);
  landedRef.current = onLanded;
  const skipRef = useRef(false);

  useEffect(() => {
    if (!ready) return undefined;
    const width = windowRef.current?.clientWidth ?? 800;
    const target = WINNER * PITCH + TILE_WIDTH / 2 + strip.landing - width / 2;
    // Whatever is left of the hold once the pictures are in.
    const started = Math.max(performance.now(), mountedAt.current + delayMs);
    let frame = 0;
    let lastTile = -1;
    const step = (now: number) => {
      const progress = skipRef.current ? 1 : Math.min(1, Math.max(0, now - started) / DURATION_MS);
      const x = target * REEL_EASE(progress);
      if (stripRef.current) stripRef.current.style.transform = `translateX(${-x}px)`;
      // A tick for each tile that crosses the needle, as the game plays them.
      const under = Math.floor((x + width / 2) / PITCH);
      if (under !== lastTile && !skipRef.current) {
        if (lastTile >= 0 && !silent) playGameSound('reel-tick');
        lastTile = under;
      }
      if (progress < 1) {
        frame = window.requestAnimationFrame(step);
      } else {
        setLanded(true);
        setLandedArt(true);
        landedRef.current();
      }
    };
    frame = window.requestAnimationFrame(step);
    return () => window.cancelAnimationFrame(frame);
    // delayMs is read once, when the reel starts.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [strip, ready]);

  return (
    <div className={`reel${landed ? ' reel--landed' : ''}`}>
      <div className="reel__window" ref={windowRef} aria-hidden="true">
        <ol className="reel__strip" ref={stripRef}>
          {strip.tiles.map((item, index) => {
            const { weapon, finish } = splitItemName(item.name, item.statTrak, item.souvenir);
            const art = item.artKey ? shown.get(item.artKey) : undefined;
            return (
              <li
                // Positions, not items: the same pull can sit on the strip twice.
                key={index}
                className={`reel__tile reel__tile--${rarityClass(item.rarity)}${
                  landed && index === WINNER ? ' reel__tile--won' : ''
                }`}
              >
                <span className="reel__art">{art ? <img src={art} alt="" draggable={false} /> : null}</span>
                <span className="reel__name">
                  <span className="reel__weapon">{weapon}</span>
                  {finish && <span className="reel__finish">{finish}</span>}
                </span>
              </li>
            );
          })}
        </ol>
        <span className="reel__needle" />
      </div>
      {/* Hidden rather than removed once it lands, so nothing under the
          reel jumps up by a line at the moment of the reveal. */}
      <button
        type="button"
        className={`reel__skip${landed ? ' reel__skip--gone' : ''}`}
        disabled={landed}
        onClick={() => {
          skipRef.current = true;
        }}
      >
        {t('itm.qo.reel.skip')}
      </button>
    </div>
  );
}
