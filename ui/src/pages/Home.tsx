// The Home page: drops, maps, playstyle, rating, season, missions, form.

import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import type { ReactNode } from 'react';

import { YourYearPanel } from '../components/YourYear';
import { Panel } from '../components/Panel';
import { Avatar } from '../components/Avatar';
import { Button } from '../components/Button';
import { CountUp } from '../components/CountUp';
import { RankProgressBar } from '../components/RankProgressBar';
import { modeProgress } from '../rankProgress';
import { BACKDROP_URL, mapImageUrl } from '../assets';
import { PlayerLink } from '../components/PlayerLink';
import { TooManyItemsDialog, checkGameItemLimit, type GameItemLimit } from '../components/TooManyItemsDialog';
import { rarityClass } from '../components/ItemCard';
import { PerformanceRadar, buildAxes, type Axis } from '../components/ProfileStats';
import { bridge } from '../bridge/bridge';
import {
  usePlayerSummary,
  useSeasonRewards,
  useTeamFeatures,
} from '../bridge/useBridge';
import { MATCH_RESULT_EVENT } from '../components/AfterMatch';
import type {
  BigDropsFeed,
  BridgeStatus,
  CommandName,
  CommandResult,
  EventName,
  EloProfile,
  MapTotals,
  PoolMap,
  ProfileStats,
  RecentMatch,
  RecentMatches,
  MissionSummary,
  TeamHome,
} from '../bridge/types';
import type { PageId } from '../components/Sidebar';
import type { MessageKey } from '../i18n/catalog';
import { useCount, useT } from '../i18n/i18n';
import type { PluralBase } from '../i18n/i18n';
import { errorText, explainLaunchError, offerLaunchHelp } from '../launchErrors';
import { rarityLabelKey } from './itemFilters';
import { teamMatchTag } from '../teamMatchTag';
import './Home.css';

interface HomeProps {
  status: BridgeStatus;
  onNavigate: (page: PageId) => void;
}

/**
 * The Home page (redesigned 28 Sep 2026). Top to bottom:
 *
 *  1. The hero, unchanged: the player's picture, a welcome, and Start Game,
 *     which starts the game for offline play.
 *  2. The rankings: the 5v5 and Wingman skill ratings, and the player's
 *     League (team mode) standing when team mode is open to them.
 *     The wallet stays in the header, where it is on every page.
 *  3. Big drops: every match drop worth GBP 500 or more from the last seven
 *     days, from every player, scrolling past on its own and refreshed while
 *     the page is open.
 *  4. Three cards in a row: the skill rating with a small line of recent
 *     maps, the playstyle hexagon, and the same hexagon per map (every map in
 *     the 5v5 pool).
 *  5. Three more: the season (time left, games played, the reward the
 *     player's rank is on track for), this week (the shop unlock and the
 *     nearest missions as bars) and the last five results.
 *
 * Every figure comes from the launcher. Where one is not known -- signed out,
 * or a rating still in placements -- the card says so rather than showing a
 * zero, because a zero here reads as a real value.
 */

/**
 * The Skill metric has four distinct states and they are genuinely different
 * things. Collapsing them would be the easy mistake: "1000" and "not
 * measured yet" must never look alike.
 */
function describeSkill(
  elo: EloProfile | null,
  t: (key: MessageKey) => string,
): { value: string; note?: string } {
  if (elo === null) return { value: '--', note: t('common.loading') };
  // elo.reason is the service's own words and is shown as it arrives.
  if (!elo.known) return { value: '--', note: elo.reason ?? t('soc.home.notAvailable') };
  if (!elo.ratingVisible) {
    const played = elo.placementsPlayed ?? 0;
    const required = elo.placementsRequired ?? 0;
    return {
      value: t('soc.home.placements')
        .replace('{played}', String(played))
        .replace('{required}', String(required)),
      note: t('soc.home.ratingUnlocks'),
    };
  }
  if (typeof elo.skillRating !== 'number') {
    return { value: '--', note: t('soc.home.noRating') };
  }
  return elo.rankTier
    ? { value: `${elo.rankTier} - ${elo.skillRating}` }
    : { value: String(elo.skillRating) };
}

/**
 * The League tile: the team's place in the league table this
 * season, or how many placement matches it still needs. Nothing at all when
 * the player is not on a team -- a tile that says "no team" on everybody's
 * Home page would be an advert, not a ranking.
 */
function describeLeague(
  home: TeamHome | null,
  t: (key: MessageKey) => string,
): { value: string; note?: string } | null {
  if (!home || !home.available || !home.team) return null;
  const standing = home.standing;
  const tag = home.team.tag ? `[${home.team.tag}] ` : '';
  if (!standing) return { value: '--', note: `${tag}${home.team.name}` };
  if (standing.rank > 0) {
    return {
      value: `#${standing.rank}`,
      note: `${standing.points.toLocaleString()} ${t('home.league.points')} · ${standing.wins}–${standing.losses} · ${tag}${home.team.name}`,
    };
  }
  return {
    value: t('home.league.unranked'),
    note: t('home.league.placements')
      .replace('{played}', String(standing.matchesPlayed))
      .replace('{min}', String(standing.minMatches)),
  };
}

interface MetricProps {
  label: string;
  value: string;
  note?: string | undefined;
  onClick?: () => void;
  /** Drawn under the figure: the next rank bar (23 Dec 2026). */
  extra?: ReactNode;
}

function Metric({ label, value, note, onClick, extra }: MetricProps) {
  const body = (
    <>
      <span className="overline metric__label">{label}</span>
      <span className="metric__value">
        <CountUp text={value} />
      </span>
      {note && <span className="metric__note">{note}</span>}
      {extra}
    </>
  );
  return onClick ? (
    <button type="button" className="metric metric--link" onClick={onClick}>
      {body}
    </button>
  ) : (
    <div className="metric">{body}</div>
  );
}

/* -------------------------------------------------------------------------
 * Reading for Home
 * ------------------------------------------------------------------------- */

/**
 * One read when Home opens, again when the after-match screen finds a new
 * result (MATCH_RESULT_EVENT), and again on the events listed.
 *
 * NOT on mm.changed. That event fires every time anybody comes online or
 * starts searching, and each one would have sent Home's match history,
 * rating, missions and shop reads to the host again. Everything on Home that
 * a match changes is re-read once, when the match's result is actually in.
 */
function useHomeRead<K extends CommandName>(
  command: K,
  status: BridgeStatus,
  events: readonly EventName[] = [],
): { data: CommandResult<K> | null; failed: boolean } {
  const [data, setData] = useState<CommandResult<K> | null>(null);
  const [failed, setFailed] = useState(false);
  const eventKey = events.join('|');
  useEffect(() => {
    if (status !== 'ready') return;
    let cancelled = false;
    const read = () => {
      bridge
        .invoke(command)
        .then((result) => {
          if (cancelled) return;
          setData(result as CommandResult<K>);
          setFailed(false);
        })
        .catch(() => {
          // The last good answer stays on screen.
          if (!cancelled) setFailed(true);
        });
    };
    read();
    window.addEventListener(MATCH_RESULT_EVENT, read);
    const stops = events.map((event) => bridge.on(event, read));
    return () => {
      cancelled = true;
      window.removeEventListener(MATCH_RESULT_EVENT, read);
      for (const stop of stops) stop();
    };
    // `events` is compared by its contents (eventKey).
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [command, status, eventKey]);
  return { data, failed };
}

const MISSION_EVENTS: readonly EventName[] = ['inventory.changed', 'missions.changed', 'settings.changed'];

const TEAM_EVENTS: readonly EventName[] = ['team.update', 'auth.changed'];

/* -------------------------------------------------------------------------
 * Big drops
 * ------------------------------------------------------------------------- */

/** How often the feed is asked again while Home is open. The host itself
 *  rebuilds it once a minute, so asking more often only re-reads a copy. */
const DROPS_REFRESH_MS = 45_000;
/** How fast the Big drops strip glides, in pixels a second (15 Nov 2026). */
const DROPS_SPEED = 38;

function timeAgo(
  seconds: number,
  now: number,
  t: (key: MessageKey) => string,
  count: (base: PluralBase, n: number) => string,
): string {
  const age = Math.max(0, now - seconds);
  if (age < 90) return t('home.drops.justNow');
  const ago = (base: PluralBase, n: number) => count(base, n).replace('{n}', String(n));
  // Whole units, rounded down (24 Dec 2026): rounding up said "60 minutes ago"
  // just under an hour and "24 hours ago" just under a day.
  if (age < 3600) return ago('home.drops.minutes', Math.floor(age / 60));
  if (age < 86400) return ago('home.drops.hours', Math.floor(age / 3600));
  return ago('home.drops.days', Math.floor(age / 86400));
}

// Reads the big drops, and again now and then.
function useBigDrops(status: BridgeStatus): { feed: BigDropsFeed | null; error: string | null } {
  const [feed, setFeed] = useState<BigDropsFeed | null>(null);
  const [error, setError] = useState<string | null>(null);
  useEffect(() => {
    if (status !== 'ready') return;
    let cancelled = false;
    const read = () => {
      bridge
        .invoke('home/big-drops')
        .then((result) => {
          if (cancelled) return;
          setFeed(result);
          setError(null);
        })
        .catch((reason: unknown) => {
          if (cancelled) return;
          // The last good feed stays up: a missed refresh is not a reason to
          // empty a list that was right a minute ago.
          setError(reason instanceof Error ? reason.message : String(reason));
        });
    };
    read();
    // Not while the page is hidden behind a game (10 Nov 2026 sweep).
    const timer = window.setInterval(() => {
      if (document.visibilityState !== 'hidden') read();
    }, DROPS_REFRESH_MS);
    return () => {
      cancelled = true;
      window.clearInterval(timer);
    };
  }, [status]);
  return { feed, error };
}

// The list of big drops.
function BigDrops({ status }: { status: BridgeStatus }) {
  const t = useT();
  const count = useCount();
  const { feed, error } = useBigDrops(status);
  const [now, setNow] = useState(() => Math.floor(Date.now() / 1000));

  // Drops that arrived since the page opened get a glow for their first lap,
  // so a new one is seen landing rather than just being there.
  const known = useRef<Set<number> | null>(null);
  const [fresh, setFresh] = useState<Set<number>>(new Set());

  useEffect(() => {
    if (!feed) return;
    setNow(Math.floor(Date.now() / 1000));
    const ids = new Set(feed.drops.map((drop) => drop.id));
    if (known.current === null) {
      known.current = ids;
      return;
    }
    const arrived = new Set<number>();
    for (const id of ids) if (!known.current.has(id)) arrived.add(id);
    known.current = ids;
    if (arrived.size > 0) setFresh(arrived);
  }, [feed]);

  const subtitle = feed
    ? t('home.drops.subtitle').replace('{min}', feed.min).replace('{days}', String(feed.windowDays))
    : error ?? t('common.loading');

  const drops = feed?.drops ?? [];

  /*
   * An endless strip (15 Nov 2026, the redesign). The cards glide past on
   * their own, round and round, and stop while the mouse is on the strip
   * (or a card has keyboard focus) and while the launcher is not the window
   * in front -- minimised, behind another window, or the game is up. A small
   * "Paused" tag says so. The arrows still step one card either way.
   *
   * It moves the row with a transform, a fraction of a pixel a frame, so it
   * glides rather than jumping a pixel at a time the way scrolling does. The
   * cards are drawn twice, end to end, so the start of the second copy takes
   * the place of the first without a seam. When every card fits, nothing
   * moves and there are no arrows.
   */
  const viewport = useRef<HTMLDivElement>(null);
  const track = useRef<HTMLUListElement>(null);
  const offset = useRef(0);
  const nudge = useRef<{ from: number; to: number; start: number } | null>(null);
  const [loops, setLoops] = useState(false);
  const loopsRef = useRef(false);
  loopsRef.current = loops;
  const [hover, setHover] = useState(false);
  const [away, setAway] = useState(
    () => typeof document !== 'undefined' && (document.hidden || !document.hasFocus()),
  );
  const paused = hover || away;
  const pausedRef = useRef(paused);
  pausedRef.current = paused;

  // The launcher's window in front or not.
  useEffect(() => {
    const update = () => setAway(document.hidden || !document.hasFocus());
    window.addEventListener('focus', update);
    window.addEventListener('blur', update);
    document.addEventListener('visibilitychange', update);
    return () => {
      window.removeEventListener('focus', update);
      window.removeEventListener('blur', update);
      document.removeEventListener('visibilitychange', update);
    };
  }, []);

  // Whether the cards are wider than the strip: only then does it move.
  const measure = useCallback(() => {
    const view = viewport.current;
    const list = track.current;
    if (!view || !list) return;
    if (!loopsRef.current) {
      if (list.offsetWidth > view.clientWidth + 4) setLoops(true);
      return;
    }
    const half = list.children.length / 2;
    const first = list.children[0] as HTMLElement | undefined;
    const copy = list.children[half] as HTMLElement | undefined;
    if (first && copy && Math.abs(copy.offsetLeft - first.offsetLeft) <= view.clientWidth) setLoops(false);
  }, []);
  useEffect(() => {
    measure();
    const view = viewport.current;
    if (!view || typeof ResizeObserver === 'undefined') return;
    const watch = new ResizeObserver(measure);
    watch.observe(view);
    return () => watch.disconnect();
  }, [measure, drops.length, loops]);

  // The glide itself, one frame at a time.
  useEffect(() => {
    const list = track.current;
    if (!loops) {
      offset.current = 0;
      if (list) list.style.transform = '';
      return;
    }
    const still = window.matchMedia?.('(prefers-reduced-motion: reduce)').matches === true;
    const direction = document.documentElement.dir === 'rtl' ? 1 : -1;
    let frame = 0;
    let last = 0;
    const tick = (now: number) => {
      const row = track.current;
      if (row && row.children.length >= 2) {
        const half = row.children.length / 2;
        const copy = Math.abs(
          (row.children[half] as HTMLElement).offsetLeft - (row.children[0] as HTMLElement).offsetLeft,
        );
        const seconds = last ? Math.min(0.05, (now - last) / 1000) : 0;
        if (nudge.current) {
          const progress = Math.min(1, (now - nudge.current.start) / 350);
          const eased = 1 - Math.pow(1 - progress, 3);
          offset.current = nudge.current.from + (nudge.current.to - nudge.current.from) * eased;
          if (progress >= 1) nudge.current = null;
        } else if (!pausedRef.current && !still) {
          offset.current += DROPS_SPEED * seconds;
        }
        if (copy > 0 && !nudge.current) offset.current = ((offset.current % copy) + copy) % copy;
        row.style.transform = `translate3d(${(direction * offset.current).toFixed(2)}px, 0, 0)`;
      }
      last = now;
      frame = window.requestAnimationFrame(tick);
    };
    frame = window.requestAnimationFrame(tick);
    return () => window.cancelAnimationFrame(frame);
  }, [loops, drops.length]);

  // One card along, either way, eased over a third of a second.
  const page = useCallback((step: 1 | -1) => {
    const row = track.current;
    const card = row?.querySelector<HTMLElement>('.bigdrops__card');
    if (!row || !card) return;
    const gap = parseFloat(getComputedStyle(row).columnGap) || 0;
    nudge.current = { from: offset.current, to: offset.current + step * (card.offsetWidth + gap), start: performance.now() };
  }, []);

  const shown = loops ? [...drops, ...drops] : drops;

  return (
    <Panel
      title={t('home.drops.title')}
      subtitle={subtitle}
      className="bigdrops"
      actions={
        loops ? (
          <span className="bigdrops__controls">
            {paused && <span className="bigdrops__paused">{t('home.drops.paused')}</span>}
            <button
              type="button"
              className="bigdrops__step bigdrops__step--back"
              aria-label={t('home.drops.back')}
              title={t('home.drops.back')}
              onClick={() => page(-1)}
            />
            <button
              type="button"
              className="bigdrops__step bigdrops__step--on"
              aria-label={t('home.drops.more')}
              title={t('home.drops.more')}
              onClick={() => page(1)}
            />
          </span>
        ) : undefined
      }
    >
      {feed && drops.length === 0 ? (
        <p className="empty-state__detail bigdrops__empty">
          {t('home.drops.empty').replace('{min}', feed.min).replace('{days}', String(feed.windowDays))}
        </p>
      ) : !feed && error ? (
        <p className="empty-state__detail bigdrops__empty">{error}</p>
      ) : (
        <div
          className="bigdrops__strip"
          onMouseEnter={() => setHover(true)}
          onMouseLeave={() => setHover(false)}
          onFocus={() => setHover(true)}
          onBlur={() => setHover(false)}
        >
          <div ref={viewport} className={`bigdrops__viewport${loops ? ' bigdrops__viewport--loop' : ''}`}>
            <ul ref={track} className="bigdrops__track">
              {shown.map((drop, index) => {
                const rarityKey = rarityLabelKey(drop.rarity);
                const copy = index >= drops.length;
                return (
                  <li
                    key={`${drop.id}-${copy ? 'b' : 'a'}`}
                    aria-hidden={copy ? true : undefined}
                    className={`bigdrops__card bigdrops__card--${rarityClass(drop.rarity)}${
                      fresh.has(drop.id) ? ' bigdrops__card--new' : ''
                    }`}
                  >
                    {/* No picture: the name, in its rarity's colour, and the
                        price on the first line; what it is on the second; who
                        and when on the third, so none of it is cut off. */}
                    <span className="bigdrops__top">
                      <span className={`bigdrops__name rarity-text--${rarityClass(drop.rarity)}`} title={drop.name}>
                        {drop.statTrak ? 'StatTrak™ ' : ''}
                        {drop.souvenir ? `${t('am.souvenir')} ` : ''}
                        {drop.name}
                      </span>
                      <span className="bigdrops__price">{drop.price ?? ''}</span>
                    </span>
                    <span className="bigdrops__what">
                      {[rarityKey ? t(rarityKey) : drop.rarity, drop.wear].filter(Boolean).join(' · ')}
                    </span>
                    <span className="bigdrops__who">
                      <PlayerLink steamId={drop.ownerSteamId} persona={drop.owner} className="bigdrops__owner" />
                      <span className="bigdrops__when"> · {timeAgo(drop.at, now, t, count)}</span>
                    </span>
                  </li>
                );
              })}
            </ul>
          </div>
        </div>
      )}
    </Panel>
  );
}

/* -------------------------------------------------------------------------
 * The map hexagon
 * ------------------------------------------------------------------------- */

/** Without the pool (an older host), the most maps drawn from what was played. */
const MAP_AXES_MAX = 9;
/** A chart needs three spokes to be a shape at all. */
const MAP_AXES_MIN = 3;

/** The maps matchmaking plays, read once per visit. Null until it answers or if it cannot. */
function useMapPool(status: BridgeStatus): PoolMap[] | null {
  const [pool, setPool] = useState<PoolMap[] | null>(null);
  useEffect(() => {
    if (status !== 'ready') return;
    let cancelled = false;
    bridge
      .invoke('maps/pool')
      .then((result) => {
        if (!cancelled) setPool(result.competitive.length > 0 ? result.competitive : null);
      })
      .catch(() => {
        // An older launcher or host: the chart falls back to played maps.
      });
    return () => {
      cancelled = true;
    };
  }, [status]);
  return pool;
}

function emptyTotals(map: PoolMap): MapTotals {
  return { map: map.label, mapLabel: map.label, art: map.art, games: 0, wins: 0, losses: 0, kills: 0, deaths: 0, damage: 0, rounds: 0 };
}

/**
 * The player's maps (28 Sep 2026), as one of the three stat cards. EVERY map
 * in the 5v5 pool is on the chart, in pool order, played or not: an unplayed
 * map sits at the centre and reads as a dash, which is the honest shape of
 * "no games there yet". Under it, the best map and the most played one.
 */
function MapsCard({ status, maps, loading }: { status: BridgeStatus; maps: MapTotals[]; loading: boolean }) {
  const t = useT();
  const pool = useMapPool(status);

  const chart = useMemo(() => {
    if (!pool) return maps.slice(0, MAP_AXES_MAX);
    const played = new Map(maps.map((map) => [map.mapLabel, map]));
    return pool.map((entry) => played.get(entry.label) ?? emptyTotals(entry));
  }, [pool, maps]);

  const axes: Axis[] = chart.map((map) => {
    const decided = map.wins + map.losses;
    const rate = decided > 0 ? map.wins / decided : 0;
    return {
      key: map.map,
      label: map.mapLabel,
      display: decided > 0 ? `${Math.round(rate * 100)}%` : '—',
      fraction: rate,
      caption: map.mapLabel,
    };
  });

  // Best: the highest win rate among maps with at least two decided games,
  // so one lucky win is not called anybody's best map.
  const decidedMaps = maps.filter((map) => map.wins + map.losses >= 2);
  const best = decidedMaps.reduce<MapTotals | null>((top, map) => {
    const rate = map.wins / (map.wins + map.losses);
    return top === null || rate > top.wins / (top.wins + top.losses) ? map : top;
  }, null);
  const most = maps[0] ?? null;

  return (
    <Panel title={t('home.maps.title')} subtitle={t('home.maps.subtitle')} className="home-card">
      {maps.length === 0 && !pool ? (
        <p className="empty-state__detail">{loading ? t('common.loading') : t('home.maps.emptyDetail')}</p>
      ) : (
        <>
          {axes.length >= MAP_AXES_MIN ? (
            <div className="home-card__radar home-card__radar--maps">
              <PerformanceRadar axes={axes} />
            </div>
          ) : (
            <p className="empty-state__detail">{t('home.maps.tooFew')}</p>
          )}
          <dl className="home-card__facts">
            {best && (
              <div>
                <dt className="overline">{t('home.maps.best')}</dt>
                <dd>
                  {best.mapLabel} · {Math.round((best.wins * 100) / (best.wins + best.losses))}%
                </dd>
              </div>
            )}
            {most && (
              <div>
                <dt className="overline">{t('home.maps.mostPlayed')}</dt>
                <dd>
                  {most.mapLabel} ({most.games})
                </dd>
              </div>
            )}
          </dl>
        </>
      )}
    </Panel>
  );
}

/** The full words behind the two short figure names on the Playstyle card. */
const FIGURE_TITLES: Partial<Record<string, MessageKey>> = {
  adr: 'home.stats.adrFull',
  kd: 'home.stats.kdFull',
};

/**
 * The Playstyle card: the profile's hexagon (kills, damage, kill to death,
 * headshots, wins, survival) over every season, and its six figures.
 */
function PlaystyleCard({ stats, loading }: { stats: ProfileStats | undefined; loading: boolean }) {
  const t = useT();
  const built = useMemo(() => (stats && stats.matches > 0 ? buildAxes(stats, t) : null), [stats, t]);
  return (
    <Panel
      title={t('prf.stats.playstyle')}
      subtitle={
        stats && stats.matches > 0
          ? t('home.stats.maps').replace('{n}', String(stats.matches))
          : undefined
      }
      className="home-card"
    >
      {!built ? (
        <p className="empty-state__detail">{loading ? t('common.loading') : t('prf.stats.emptyDetail')}</p>
      ) : (
        <>
          <div className="home-card__radar">
            <PerformanceRadar axes={built.axes} />
          </div>
          {/* Two columns of three, labels in plain words (8 Oct 2026): three
              columns of spaced capitals left "Win rate" on two lines, running
              into "Headshots". The short ones keep their full name on hover. */}
          <dl className="home-card__figures">
            {built.axes.map((axis) => {
              const full = FIGURE_TITLES[axis.key];
              return (
                <div key={axis.key} title={full ? t(full) : undefined}>
                  <dd>
                    <CountUp text={axis.display} />
                  </dd>
                  <dt>{axis.caption}</dt>
                </div>
              );
            })}
          </dl>
        </>
      )}
    </Panel>
  );
}

/**
 * The Skill rating card: the rating as it stands, a small line of the last
 * twenty rated 5v5 maps, and what the last ten did to it. The full chart is
 * on the Profile page.
 */
const SPARK = { width: 240, height: 64, pad: 4 };

function SkillCard({
  elo,
  rows,
  record,
  loading,
}: {
  elo: EloProfile | null;
  rows: RecentMatch[];
  record: { wins: number; losses: number } | null;
  loading: boolean;
}) {
  const t = useT();
  // Oldest first, rated 5v5 maps only: Wingman has a rating of its own.
  const rated = rows
    .filter((row) => row.mode !== 'wingman' && row.mode !== 'league' && row.eloAfter !== null)
    .slice(0, 20)
    .reverse();
  const visible = elo?.known === true && elo.ratingVisible === true && typeof elo.skillRating === 'number';

  let line = '';
  let area = '';
  if (rated.length >= 2) {
    const values = rated.map((row) => row.eloAfter as number);
    const low = Math.min(...values);
    const high = Math.max(...values);
    const span = Math.max(high - low, 20);
    const points = values.map((value, index) => {
      const x = SPARK.pad + (index / (values.length - 1)) * (SPARK.width - SPARK.pad * 2);
      const y = SPARK.pad + (1 - (value - low) / span) * (SPARK.height - SPARK.pad * 2);
      return `${x.toFixed(1)},${y.toFixed(1)}`;
    });
    line = points.join(' ');
    area = `M ${SPARK.pad},${SPARK.height} L ${points.join(' L ')} L ${SPARK.width - SPARK.pad},${SPARK.height} Z`;
  }
  const lastTen = rated.slice(-10).reduce((sum, row) => sum + (row.eloDelta ?? 0), 0);

  return (
    <Panel title={t('prf.stats.skillRating')} className="home-card home-card--skill">
      {!visible ? (
        <p className="empty-state__detail">
          {elo === null || loading
            ? t('common.loading')
            : elo.known
              ? t('soc.home.placements')
                  .replace('{played}', String(elo.placementsPlayed ?? 0))
                  .replace('{required}', String(elo.placementsRequired ?? 0))
              : (elo.reason ?? t('soc.home.notAvailable'))}
        </p>
      ) : (
        <>
          <p className="home-skill__now">
            <span className="home-skill__number">
              <CountUp text={(elo.skillRating as number).toLocaleString()} />
            </span>
            <span className="overline home-skill__unit">SR</span>
            {elo.rankTier && <span className="home-skill__tier">{elo.rankTier}</span>}
          </p>
          {line && (
            <svg
              className="home-skill__spark"
              viewBox={`0 0 ${SPARK.width} ${SPARK.height}`}
              preserveAspectRatio="none"
              aria-hidden="true"
            >
              <path className="home-skill__area" d={area} />
              <polyline className="home-skill__line" points={line} />
            </svg>
          )}
          <dl className="home-card__facts">
            {rated.length > 0 && (
              <div>
                <dt className="overline">
                  {t('home.skill.lastN').replace('{n}', String(Math.min(10, rated.length)))}
                </dt>
                <dd className={lastTen > 0 ? 'home-skill__up' : lastTen < 0 ? 'home-skill__down' : ''}>
                  {lastTen > 0 ? `+${lastTen}` : String(lastTen)}
                </dd>
              </div>
            )}
            {record && (
              <div>
                <dt className="overline">{t('home.skill.record')}</dt>
                <dd>
                  {record.wins}–{record.losses}
                </dd>
              </div>
            )}
          </dl>
        </>
      )}
    </Panel>
  );
}

/* -------------------------------------------------------------------------
 * The second row of cards: the season, this week, and recent form
 * ------------------------------------------------------------------------- */

/** "12 days 4 hours", or "4 hours 20 minutes" in the last day. */
function timeLeft(seconds: number, t: (key: MessageKey) => string): string {
  const left = Math.max(0, seconds);
  const days = Math.floor(left / 86400);
  const hours = Math.floor((left % 86400) / 3600);
  const minutes = Math.floor((left % 3600) / 60);
  return days > 0
    ? t('home.time.daysHours').replace('{d}', String(days)).replace('{h}', String(hours))
    : t('home.time.hoursMinutes').replace('{h}', String(hours)).replace('{m}', String(minutes));
}

/** A thin progress bar, 0 to `of`. */
function Bar({ value, of, done }: { value: number; of: number; done?: boolean }) {
  const percent = Math.min(100, Math.round((Math.max(0, value) / Math.max(1, of)) * 100));
  return (
    <div
      className={`home-bar${done ? ' home-bar--done' : ''}`}
      role="progressbar"
      aria-label={`${Math.min(value, of)} / ${of}`}
      aria-valuemin={0}
      aria-valuemax={of}
      aria-valuenow={Math.min(value, of)}
    >
      <span style={{ width: `${percent}%` }} />
    </div>
  );
}

/**
 * The season card: how long is left, whether the player has played enough
 * games to be paid at all, and what their rank as it stands would be paid.
 * The rank comes from the Elo host and the reward from the host's table, the
 * same two things the Rewards tab reads.
 */
function SeasonCard({ status, elo }: { status: BridgeStatus; elo: EloProfile | null }) {
  const t = useT();
  const { rewards, error } = useSeasonRewards(status);
  // Minute ticks: the card says days and hours, so a second timer would only
  // re-draw the same words.
  const [clock, setClock] = useState(() => Math.floor(Date.now() / 1000));
  useEffect(() => {
    const timer = window.setInterval(() => setClock(Math.floor(Date.now() / 1000)), 60_000);
    return () => window.clearInterval(timer);
  }, []);

  // The host's clock minus this PC's, taken once when the table arrives; the
  // minute tick above then counts down from it.
  const offset = useMemo(
    () => (rewards && rewards.season.now > 0 ? rewards.season.now - Math.floor(Date.now() / 1000) : 0),
    [rewards],
  );

  if (!rewards) {
    return (
      <Panel title={t('home.season.title')} className="home-card">
        <p className="empty-state__detail">{error ? t('rewards.unavailable') : t('common.loading')}</p>
      </Panel>
    );
  }

  // The host's clock, via the offset the table carries.
  const seasonNow = clock + offset;
  const left = rewards.season.endsAt - seasonNow;
  const needed = rewards.seasonGamesNeeded ?? 25;
  const played = typeof rewards.seasonGames === 'number' && rewards.seasonGames >= 0 ? rewards.seasonGames : null;
  const tier = elo?.ratingVisible ? (elo.rankTier ?? null) : null;
  const row = tier ? rewards.tiers.find((entry) => entry.tier === tier) ?? null : null;
  const payout: string[] = [];
  if (row) {
    const bands = [...rewards.bands].sort((a, b) => a.sortOrder - b.sortOrder).reverse();
    for (const band of bands) {
      const count = band.band === 'expensive' ? row.expensive : band.band === 'medium' ? row.medium : band.band === 'cheap' ? row.cheap : 0;
      if (count > 0) {
        const label = band.band === 'expensive' ? t('rewards.band.expensive') : band.band === 'medium' ? t('rewards.band.medium') : band.band === 'cheap' ? t('rewards.band.cheap') : band.band;
        payout.push(t('home.season.cases').replace('{band}', label).replace('{n}', String(count)));
      }
    }
    if (row.moneyCents > 0) payout.push(`${t('rewards.money')}: ${row.money}`);
  }

  return (
    <Panel title={t('home.season.title')} subtitle={rewards.season.label || rewards.season.name} className="home-card">
      <p className="home-big">
        <span className="overline home-big__label">{t('rewards.endsIn')}</span>
        <span className="home-big__value">{left > 0 ? timeLeft(left, t) : t('home.season.ended')}</span>
      </p>

      <div className="home-card__block">
        <p className="home-card__row">
          <span className="overline">{t('home.season.onTrack')}</span>
          {tier && <span className="home-skill__tier">{tier}</span>}
        </p>
        {tier && payout.length > 0 ? (
          <ul className="home-card__list">
            {payout.map((line) => (
              <li key={line}>{line}</li>
            ))}
          </ul>
        ) : (
          <p className="home-card__small">{tier ? t('home.season.nothing') : t('home.season.placements')}</p>
        )}
      </div>

      {played !== null && (
        <div className="home-card__block home-card__block--end">
          <p className="home-card__row">
            <span className="overline">{t('rewards.games.label')}</span>
            <span className="home-card__count">
              {Math.min(played, needed)} / {needed}
            </span>
          </p>
          <Bar value={played} of={needed} done={played >= needed} />
          <p className="home-card__small">
            {played >= needed
              ? t('rewards.games.done')
              : t('rewards.games.left').replace('{left}', String(needed - played))}
          </p>
        </div>
      )}
    </Panel>
  );
}

/** Missions worth showing on Home: the week's first, then the day's, then the rest; claimed ones last. */
function pickMissions(missions: MissionSummary[]): MissionSummary[] {
  const order = (mission: MissionSummary) =>
    (mission.claimed ? 10 : 0) + (mission.period === 'weekly' ? 0 : mission.period === 'daily' ? 1 : 2);
  return [...missions].sort((a, b) => order(a) - order(b)).slice(0, 3);
}

/**
 * This week: the missions nearest to hand, each as a bar. A mission ready to
 * claim says so and opens Missions. (The shop's weekly unlock used to lead
 * this card; it went with the unlock itself on 6 Nov 2026.)
 */
function WeeklyCard({ status, onNavigate }: { status: BridgeStatus; onNavigate: (page: PageId) => void }) {
  const t = useT();
  const { data: board } = useHomeRead('missions/list', status, MISSION_EVENTS);
  const missions = board ? pickMissions(board.missions) : [];
  const now = Math.floor(Date.now() / 1000);
  // When the week starts again: the weekly missions carry it. A launcher
  // older than that field sends none, and the card then has no subtitle.
  const weekResetsAt = board?.missions.find((m) => m.period === 'weekly' && (m.resetsAt ?? 0) > now)?.resetsAt ?? 0;

  return (
    <Panel
      title={t('home.weekly.title')}
      subtitle={weekResetsAt > now ? t('home.weekly.resets').replace('{time}', timeLeft(weekResetsAt - now, t)) : undefined}
      className="home-card"
    >
      {missions.length === 0 ? (
        <p className="empty-state__detail">{board ? t('home.weekly.none') : t('common.loading')}</p>
      ) : (
        missions.map((mission) => (
          <div key={mission.id} className="home-card__block">
            <p className="home-card__row">
              <span className="home-card__mission" title={mission.description}>
                {mission.title}
              </span>
              <span className="home-card__count">
                {Math.min(mission.progress, mission.target)} / {mission.target}
              </span>
            </p>
            <Bar value={mission.progress} of={mission.target} done={mission.complete} />
            <p className="home-card__small">
              {mission.claimable ? (
                <button type="button" className="home-card__claim" onClick={() => onNavigate('missions')}>
                  {t('home.weekly.claim').replace('{reward}', mission.reward)}
                </button>
              ) : mission.claimed ? (
                t('home.weekly.claimed')
              ) : (
                t('home.weekly.reward').replace('{reward}', mission.reward)
              )}
            </p>
          </div>
        ))
      )}
    </Panel>
  );
}

/**
 * The last five results, oldest on the left, as W, L or D. Under them, how
 * many of the five were won and the current run of wins or losses.
 */
function FormCard({ rows, loading }: { rows: RecentMatch[]; loading: boolean }) {
  const t = useT();
  const last = rows.slice(0, 5).reverse();
  const result = (row: RecentMatch) =>
    row.roundsWon > row.roundsLost ? 'w' : row.roundsWon < row.roundsLost ? 'l' : 'd';
  const wins = last.filter((row) => result(row) === 'w').length;

  // The run, counted back from the newest match.
  let streak = 0;
  const newest = rows[0] ? result(rows[0]) : null;
  if (newest && newest !== 'd') {
    for (const row of rows) {
      if (result(row) !== newest) break;
      streak += 1;
    }
  }

  return (
    <Panel title={t('home.form.title')} subtitle={last.length > 0 ? t('home.form.subtitle') : undefined} className="home-card">
      {last.length === 0 ? (
        <p className="empty-state__detail">{loading ? t('common.loading') : t('home.form.empty')}</p>
      ) : (
        <>
          <ol className="home-form">
            {last.map((row) => {
              const outcome = result(row);
              return (
                <li
                  key={row.matchId}
                  className={`home-form__game home-form__game--${outcome}`}
                  title={`${row.mapLabel} ${row.roundsWon}–${row.roundsLost}`}
                >
                  {outcome === 'w' ? 'W' : outcome === 'l' ? 'L' : 'D'}
                </li>
              );
            })}
          </ol>
          {/* The same five, newest first, with the map, score and rating change. */}
          <ul className="home-form__list">
            {rows.slice(0, 5).map((row) => {
              const outcome = result(row);
              return (
                <li key={row.matchId}>
                  <span className={`home-form__dot home-form__dot--${outcome}`} aria-hidden="true" />
                  <span className="home-form__map">
                    <span className="home-form__map-name" title={row.mapLabel}>
                      {row.mapLabel}
                    </span>
                    {/* Which game mode it was: Wingman has its own rating and a
                        league map moves none, so neither reads as competitive.
                        Under the map name rather than beside it (8 Oct 2026),
                        where it was cutting "Cobblestone" short. */}
                    {row.mode === 'wingman' && <span className="home-form__mode">{t('match.wingmanTag')}</span>}
                    {row.mode === 'league' && <span className="home-form__mode">{t(teamMatchTag(row.timestamp))}</span>}
                  </span>
                  <span className="home-form__score">
                    {row.roundsWon}–{row.roundsLost}
                  </span>
                  <span
                    className={`home-form__delta${
                      (row.eloDelta ?? 0) > 0 ? ' home-skill__up' : (row.eloDelta ?? 0) < 0 ? ' home-skill__down' : ''
                    }`}
                  >
                    {row.eloDelta === null ? '—' : row.eloDelta > 0 ? `+${row.eloDelta}` : String(row.eloDelta)}
                  </span>
                </li>
              );
            })}
          </ul>
          <dl className="home-card__facts">
            <div>
              <dt className="overline">{t('home.form.lastN').replace('{n}', String(last.length))}</dt>
              <dd>{t('home.form.won').replace('{w}', String(wins)).replace('{n}', String(last.length))}</dd>
            </div>
            {streak >= 2 && (
              <div>
                <dt className="overline">{t('home.form.streak')}</dt>
                <dd className={newest === 'w' ? 'home-skill__up' : 'home-skill__down'}>
                  {(newest === 'w' ? t('home.form.streakW') : t('home.form.streakL')).replace('{n}', String(streak))}
                </dd>
              </div>
            )}
          </dl>
        </>
      )}
    </Panel>
  );
}

/** The profile's totals, from the Home page's own cheaper read. */
function statsFrom(history: RecentMatches | null): ProfileStats | undefined {
  const stats = history?.stats;
  if (!stats) return undefined;
  return {
    matches: stats.matches,
    wins: stats.wins,
    losses: stats.losses,
    ties: stats.ties,
    kills: stats.kills ?? 0,
    deaths: stats.deaths ?? 0,
    damage: stats.damage ?? 0,
    rounds: stats.rounds ?? 0,
    headshots: stats.headshots ?? 0,
    headshotMatches: stats.headshotMatches ?? 0,
  };
}

/* -------------------------------------------------------------------------
 * The page
 * ------------------------------------------------------------------------- */

// The Home page.
export function Home({ status, onNavigate }: HomeProps) {
  const t = useT();
  const { player } = usePlayerSummary(status);
  const { data: elo } = useHomeRead('elo/profile', status);
  const { data: history, failed: historyFailed } = useHomeRead('matches/recent', status);
  const { teamMode } = useTeamFeatures(status);
  // The team's standing: when Home opens, on a team change, and when a match
  // result is in. Not on every matchmaking change, as the Team page's own
  // hook does.
  const { data: teamHome } = useHomeRead('team/home', teamMode ? status : 'connecting', TEAM_EVENTS);

  // Launch state is local to the button. It is a one-off action, not shared
  // state, and nothing else on the page cares.
  const [launching, setLaunching] = useState(false);
  // Over the game's item limit: the pop-up saying so, instead of a start.
  const [itemLimit, setItemLimit] = useState<GameItemLimit | null>(null);
  const [launchNote, setLaunchNote] = useState<string | null>(null);
  // The game takes 20 to 30 seconds to show a window after it is started.
  // The button used to come back at once, players pressed it again and were
  // told "Game controller is already running" (19 Nov 2026). It now stays on
  // "Starting..." until the game can be seen.
  const [opening, setOpening] = useState(false);

  useEffect(() => {
    // Coming back to Home while the game is still loading.
    let cancelled = false;
    bridge
      .invoke('game/state')
      .then((state) => {
        if (!cancelled && state.running && state.hasWindow === false && state.filming !== true) {
          setOpening(true);
        }
      })
      .catch(() => undefined);
    return () => {
      cancelled = true;
    };
  }, []);

  useEffect(() => {
    if (!opening) {
      return undefined;
    }
    let cancelled = false;
    const since = Date.now();
    const timer = window.setInterval(() => {
      bridge
        .invoke('game/state')
        .then((state) => {
          if (cancelled) {
            return;
          }
          // An older launcher core does not say whether there is a window:
          // the button comes straight back, as it always did.
          if (!state.running || state.hasWindow !== false || Date.now() - since > 90_000) {
            setOpening(false);
          }
        })
        .catch(() => {
          if (!cancelled) {
            setOpening(false);
          }
        });
    }, 2000);
    return () => {
      cancelled = true;
      window.clearInterval(timer);
    };
  }, [opening]);

  const launch = useCallback(() => {
    setLaunching(true);
    setLaunchNote(null);
    // Too many items for the game to load (6 Dec 2026): say so in a pop-up
    // and start nothing. The launcher refuses the start anyway; this is so
    // the player is told why, and what to do, before anything happens.
    checkGameItemLimit()
      .then(async (over) => {
        if (over) {
          setItemLimit(over);
          return;
        }
        return bridge.invoke('game/launch').then((result) => {
          // The native message names the PID and the executable used, which is
          // exactly what someone needs when a launch behaves oddly.
          setLaunchNote(result.message);
          setOpening(true);
        });
      })
      .catch((error: unknown) => {
        // 16 Dec 2026: Windows errors 225 and 4551 come with the steps
        setLaunchNote(explainLaunchError(errorText(error), t));
        // 22 Dec 2026: a button for the ones the player can fix from here.
        offerLaunchHelp(errorText(error));
      })
      .finally(() => {
        setLaunching(false);
      });
  }, [t]);

  const skill = describeSkill(elo, t);
  // Wingman has its own rating and its own placements, described by the same
  // four states. Only shown when the host sends it (an older host does not).
  const wingmanSkill =
    elo?.known && elo.wingman ? describeSkill({ known: true, ...elo.wingman }, t) : null;
  const league = teamMode ? describeLeague(teamHome, t) : null;
  const signedIn = player?.signedIn === true;

  // The rankings, and only the rankings: the wallet is in the header on
  // every page and the friends count is on the Friends page, so the room
  // goes to the three ratings a player actually came here to check.
  const tiles = 1 + (wingmanSkill ? 1 : 0) + (league ? 1 : 0);
  const stats = useMemo(() => statsFrom(history), [history]);
  const loadingHistory = history === null && !historyFailed;

  // The map of the last match played sits behind the welcome; the launcher's
  // own backdrop until there is one.
  const lastArt = history?.matches?.[0]?.art;
  const heroArt = lastArt ? mapImageUrl(lastArt) : BACKDROP_URL;
  const rated = elo?.known === true && elo.ratingVisible === true && typeof elo.skillRating === 'number';
  // The next rank bar under each rating (23 Dec 2026). Rated modes only:
  // in placements the figure already says how many are played.
  const fiveBar = rated && elo ? modeProgress(elo, elo.ladder, elo.winAtLeast) : null;
  const wingmanBar =
    elo?.known === true && elo.wingman?.ratingVisible === true
      ? modeProgress(elo.wingman, elo.ladder, elo.winAtLeast)
      : null;

  /*
   * Round 2 (15 Nov 2026), "Home, option A: Calm stack". The welcome carries
   * the three ratings in its foot instead of a row of its own; Big drops is a
   * slim strip that glides; then three cards in a row (recent form, this
   * week, the season); then one "How you play" card with the playstyle and
   * map charts side by side. The Skill rating chart joins that card once
   * there is a rating -- in placements it would be an empty box.
   */
  return (
    <>
      {itemLimit && (
        <TooManyItemsDialog
          limit={itemLimit}
          onInventory={() => {
            setItemLimit(null);
            onNavigate('inventory');
          }}
          onClose={() => setItemLimit(null)}
        />
      )}
      <section className="hero hero--art">
        <img className="hero__art cs-kenburns" src={heroArt} alt="" aria-hidden="true" />
        <div className="hero__main">
          {/* The real Steam avatar, from the app-wide cache every other face
              in the launcher comes from. Avatar falls back to a letter for a
              private profile. */}
          <div className="hero__avatar" aria-hidden="true">
            <Avatar
              steamId={player?.steamId && player.steamId !== '0' ? player.steamId : ''}
              persona={player?.personaName ?? '?'}
              size="lg"
            />
          </div>
          <div className="hero__text">
            <h2 className="hero__title">
              {signedIn
                ? t('soc.home.welcomeBack').replace('{name}', player?.personaName ?? '')
                : 'CS:GO Project'}
            </h2>
            <p className="hero__detail">
              {launchNote ?? (signedIn ? t('soc.home.launchHint') : t('soc.home.signingIn'))}
            </p>
          </div>
          <Button variant="primary" className="btn--hero hero__start" onClick={launch} disabled={launching || opening}>
            {launching || opening ? t('soc.home.starting') : t('home.start')}
          </Button>
        </div>
        <div className={`hero__ratings hero__ratings--${tiles}`}>
          <Metric
            label={t('soc.home.skill')}
            value={skill.value}
            note={skill.note}
            extra={fiveBar ? <RankProgressBar progress={fiveBar} compact /> : undefined}
          />
          {wingmanSkill && (
            <Metric
              label={t('soc.home.skillWingman')}
              value={wingmanSkill.value}
              note={wingmanSkill.note}
              extra={wingmanBar ? <RankProgressBar progress={wingmanBar} compact /> : undefined}
            />
          )}
          {league && (
            <Metric
              label={t('home.league.title')}
              value={league.value}
              note={league.note}
              onClick={() => onNavigate('team')}
            />
          )}
        </div>
      </section>

      {/* Your 2026 (23 Dec 2026): straight under the welcome until 31 January. */}
      {signedIn && <YourYearPanel name={player?.personaName ?? ''} onNavigate={onNavigate} />}

      <BigDrops status={status} />

      <div className="home-trio cs-stagger">
        <FormCard rows={history?.matches ?? []} loading={loadingHistory} />
        <WeeklyCard status={status} onNavigate={onNavigate} />
        <SeasonCard status={status} elo={elo} />
      </div>

      <Panel title={t('home.play.title')} className="home-play">
        <div className={`home-play__grid${rated ? ' home-play__grid--3' : ''}`}>
          {rated && (
            <SkillCard
              elo={elo}
              rows={history?.matches ?? []}
              record={stats ? { wins: stats.wins, losses: stats.losses } : null}
              loading={loadingHistory}
            />
          )}
          <PlaystyleCard stats={stats} loading={loadingHistory} />
          <MapsCard status={status} maps={history?.maps ?? []} loading={loadingHistory} />
        </div>
      </Panel>
    </>
  );
}
