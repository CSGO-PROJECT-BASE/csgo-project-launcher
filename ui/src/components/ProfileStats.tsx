// Rating over time and playstyle on a profile.

import { useId, useMemo, useState } from 'react';

import { Panel } from './Panel';
import { ALL_SEASONS, SeasonSelect } from './SeasonSelect';
import { useSeasonStats } from '../bridge/useBridge';
import type {
  BridgeStatus,
  EloProfile,
  ProfileStats as Stats,
  RecentMatch,
  StatsMode,
} from '../bridge/types';
import { seasonNameT, seasonNumberForTimestamp } from '../season';
import type { MessageKey } from '../i18n/catalog';
import { useT } from '../i18n/i18n';
import './ProfileStats.css';

/**
 * The profile's performance section: skill-rating progression, and a playstyle
 * radar with the figures beneath it.
 *
 * This replaces the six-tile metric strip that used to sit under the identity
 * card. That strip showed Record, K/D, ADR and Win Rate as four disconnected
 * numbers; these two panels show the same data as a shape and a trend, which is
 * what makes "am I improving" and "what kind of player am I" answerable at a
 * glance. It is also the treatment the community website already uses, so a
 * player who has seen their stats on the web recognises them here.
 *
 * EVERY FIGURE COMES FROM `elo_history`. Nothing on this page is computed from
 * a second source or estimated. See the derivation table on ProfileStats in
 * bridge/types.ts -- it is written down once, there, so this file and the
 * website cannot drift about which denominator ADR uses.
 *
 * NO LIBRARY. Both charts are inline SVG. A charting library for two fixed
 * charts would be 40-90KB gzipped in a bundle that is currently 75KB, loaded
 * before first paint, to draw a polyline and a hexagon.
 */

/* --- Axis ceilings --------------------------------------------------------
 *
 * A radar is meaningless without stated maxima -- the shape is only readable
 * if everyone agrees what "full" is. These are the ceilings each axis is
 * normalised against, chosen so a strong-but-human performance sits around
 * three-quarters out rather than pinned to the edge:
 *
 * They are deliberately NOT the observed maximum across players. A scale that
 * moves with the population makes yesterday's shape incomparable with today's,
 * and a player's radar would change while they slept. */
const AXIS_MAX = {
  kills: 30,   // avg kills per match; 30 is a very good map
  adr: 120,    // avg damage per round
  kd: 2,       // ratio; 2.0 is exceptional
  winRate: 100,
  survival: 100,
  headshots: 100,
} as const;

export interface Axis {
  /** A stable React key: the stat's name here, the map's token on the Home page. */
  key: string;
  /** The short label on the radar's spoke, as the website sets it. */
  label: string;
  /** The figure under the chart, already formatted. */
  display: string;
  /** 0..1 -- where the vertex sits along its spoke. */
  fraction: number;
  /** The word under the figure in the strip. */
  caption: string;
}

/** Formats a ratio to `places`, or an em dash when the denominator is zero. */
function ratio(numerator: number, denominator: number, places: number): string | null {
  if (!Number.isFinite(numerator) || !Number.isFinite(denominator) || denominator <= 0) {
    return null;
  }
  return (numerator / denominator).toFixed(places);
}

function clamp01(value: number): number {
  return value < 0 ? 0 : value > 1 ? 1 : value;
}

/**
 * The six axes, derived from lifetime totals.
 *
 * An axis whose denominator is zero is NOT plotted at 0 -- it is returned with
 * a null display and a zero fraction, and the strip shows an em dash. A player
 * with no rounds played has an unknown survival rate, not a survival rate of
 * nothing, and a radar collapsed to a point because somebody has not played
 * yet would read as a damning verdict rather than as an empty page.
 */
/** Exported for the Home page's Playstyle card. */
export function buildAxes(
  stats: Stats,
  t: (key: MessageKey) => string,
): { axes: Axis[]; hasHeadshotData: boolean } {
  const games = stats.wins + stats.losses;
  const kd = ratio(stats.kills, stats.deaths, 2);
  const adr = ratio(stats.damage, stats.rounds, 0);
  const killsPerMatch = ratio(stats.kills, stats.matches, 1);

  const winRate = games > 0 ? (stats.wins * 100) / games : null;
  // You die at most once per round, so `deaths` IS rounds-not-survived. There
  // is no separate column and none is needed.
  const survival = stats.rounds > 0 ? 100 - (stats.deaths * 100) / stats.rounds : null;

  /**
   * HS% is the one figure that can be MISSING rather than merely undefined.
   *
   * `headshots` was added to elo_history after the fact, so a player whose
   * whole history predates it -- or whose server plugin does not send the
   * field yet -- has 0 headshots over hundreds of kills. That is
   * indistinguishable from never hitting a head, and rendering it as "0%"
   * would be the schema libelling the player. `headshotMatches` counts the
   * rows that actually reported one; zero means no data, not no headshots.
   *
   * Read defensively: a launcher built before the field existed sends nothing,
   * so it is undefined at runtime despite the type.
   */
  const headshotMatches = typeof stats.headshotMatches === 'number' ? stats.headshotMatches : 0;
  const hasHeadshotData = headshotMatches > 0;
  const headshotRate =
    hasHeadshotData && stats.kills > 0 ? (stats.headshots * 100) / stats.kills : null;

  // The labels round the hexagon are words (8 Oct 2026): "SURV", "WIN%" and
  // "HS%" were shorthand a player had to guess at. ADR and K/D are the names
  // every player knows those two by.
  const axes: Axis[] = [
    {
      key: 'kills',
      label: t('prf.stats.kills'),
      display: killsPerMatch ?? '—',
      fraction: killsPerMatch ? clamp01(Number(killsPerMatch) / AXIS_MAX.kills) : 0,
      caption: t('prf.stats.kills'),
    },
    {
      key: 'adr',
      label: 'ADR',
      display: adr ?? '—',
      fraction: adr ? clamp01(Number(adr) / AXIS_MAX.adr) : 0,
      caption: 'ADR',
    },
    {
      key: 'kd',
      label: 'K/D',
      display: kd ?? '—',
      fraction: kd ? clamp01(Number(kd) / AXIS_MAX.kd) : 0,
      caption: 'K/D',
    },
    {
      key: 'headshots',
      label: t('prf.stats.headshots'),
      display: headshotRate === null ? '—' : `${Math.round(headshotRate)}%`,
      fraction: headshotRate === null ? 0 : clamp01(headshotRate / AXIS_MAX.headshots),
      caption: t('prf.stats.headshots'),
    },
    {
      key: 'winRate',
      label: t('prf.stats.winRate'),
      display: winRate === null ? '—' : `${Math.round(winRate)}%`,
      fraction: winRate === null ? 0 : clamp01(winRate / AXIS_MAX.winRate),
      caption: t('prf.stats.winRate'),
    },
    {
      key: 'survival',
      label: t('prf.stats.survival'),
      display: survival === null ? '—' : `${Math.round(survival)}%`,
      fraction: survival === null ? 0 : clamp01(survival / AXIS_MAX.survival),
      caption: t('prf.stats.survival'),
    },
  ];

  return { axes, hasHeadshotData };
}

/* -------------------------------------------------------------------------
 * Skill-rating progression
 * ------------------------------------------------------------------------- */

const CHART = { width: 720, height: 220, padTop: 16, padBottom: 28, padX: 10 };

interface Point {
  x: number;
  y: number;
  rating: number;
  at: number;
}

function dayLabel(at: number): string {
  return new Date(at * 1000).toLocaleDateString(undefined, { day: 'numeric', month: 'short' });
}

// The line of your rating over time.
function EloProgression({ rows, wingman = false }: { rows: RecentMatch[]; wingman?: boolean }) {
  const t = useT();
  const gradientId = useId();
  const [hover, setHover] = useState<number | null>(null);

  const points = useMemo<Point[]>(() => {
    // Oldest first: the rows arrive newest-first because that is the order the
    // match list wants, and a chart read right-to-left is a chart read wrong.
    //
    // Placement maps are dropped rather than plotted at zero: the Elo service
    // withholds the rating during placements on purpose, and eloAfter is null.
    //
    // Wingman maps are left out too: Wingman has its own rating, so its
    // numbers are on a different line and would make this one jump about.
    // League maps move no rating at all, so they are left out as well.
    //
    // 14 Nov 2026: `wingman` draws the Wingman rating's own line instead
    // (the Stats page's 5v5 / Wingman switch).
    const series = rows
      .filter((row) =>
        wingman ? row.mode === 'wingman' : row.mode !== 'wingman' && row.mode !== 'league' && row.mode !== 'cup',
      )
      .filter((row): row is RecentMatch & { eloAfter: number } => typeof row.eloAfter === 'number')
      .slice()
      .reverse();
    if (series.length === 0) return [];

    const ratings = series.map((row) => row.eloAfter);
    const low = Math.min(...ratings);
    const high = Math.max(...ratings);
    // A flat run would divide by zero and, worse, would draw a line pinned to
    // the top of the box. A minimum span of 40 rating gives a flat player a
    // flat line through the MIDDLE, which is what flat looks like.
    const span = Math.max(high - low, 40);
    const mid = (high + low) / 2;
    const floor = mid - span / 2;

    const plotHeight = CHART.height - CHART.padTop - CHART.padBottom;
    const plotWidth = CHART.width - CHART.padX * 2;

    return series.map((row, index) => ({
      x:
        CHART.padX +
        (series.length === 1 ? plotWidth / 2 : (index * plotWidth) / (series.length - 1)),
      y: CHART.padTop + plotHeight - ((row.eloAfter - floor) / span) * plotHeight,
      rating: row.eloAfter,
      at: row.timestamp,
    }));
  }, [rows, wingman]);

  // Where the season changed between two plotted maps. Seasons are derived from
  // each map's own timestamp (see season.ts), so this needs no new field on the
  // row -- and because placements are withheld, the first plotted map of a new
  // season is already the first one AFTER that season's placements, which is
  // exactly where the divider belongs. The line sits at the midpoint between
  // the two maps and is labelled with the NEW season's name.
  const dividers = useMemo<{ x: number; label: string }[]>(() => {
    const out: { x: number; label: string }[] = [];
    for (let i = 1; i < points.length; i++) {
      const before = seasonNumberForTimestamp(points[i - 1]!.at);
      const after = seasonNumberForTimestamp(points[i]!.at);
      if (after !== before) {
        out.push({ x: (points[i - 1]!.x + points[i]!.x) / 2, label: seasonNameT(after, t) });
      }
    }
    return out;
  }, [points, t]);

  if (points.length < 2) {
    return (
      <div className="empty-state chart__empty">
        <p className="overline empty-state__title">{t('prf.stats.notEnough')}</p>
        <p className="empty-state__detail">{t('prf.stats.notEnoughDetail')}</p>
      </div>
    );
  }

  const line = points.map((p) => `${p.x.toFixed(1)},${p.y.toFixed(1)}`).join(' ');
  // Closed back along the baseline so the wash under the line has a bottom.
  const area =
    `M ${points[0]!.x.toFixed(1)},${(CHART.height - CHART.padBottom).toFixed(1)} ` +
    points.map((p) => `L ${p.x.toFixed(1)},${p.y.toFixed(1)}`).join(' ') +
    ` L ${points[points.length - 1]!.x.toFixed(1)},${(CHART.height - CHART.padBottom).toFixed(1)} Z`;

  const last = points[points.length - 1]!;
  const active = hover === null ? null : points[hover] ?? null;

  return (
    <div className="chart">
      {/* The SVG, the dots and the tooltip share ONE positioned box whose
          height is exactly the SVG's, because the dots and the tooltip are
          placed at a percentage of their offset parent. Measuring those
          percentages against a box that also contained the date row below put
          every marker ~10% too low -- the dots drifted off the line, worst at
          the bottom of the chart. The date row is a sibling of this box, not a
          child of it. */}
      <div className="chart__plot">
      <svg
        className="chart__svg"
        viewBox={`0 0 ${CHART.width} ${CHART.height}`}
        preserveAspectRatio="none"
        role="img"
        aria-label={t('prf.stats.chartAria')
          .replace('{n}', String(points.length))
          .replace('{rating}', String(last.rating))}
        onPointerLeave={() => setHover(null)}
        onPointerMove={(event) => {
          // Nearest point by x, in the SVG's own coordinate space. The chart
          // scales with the panel, so a pixel offset from the DOM has to be
          // converted rather than compared directly.
          const box = event.currentTarget.getBoundingClientRect();
          if (box.width === 0) return;
          const x = ((event.clientX - box.left) / box.width) * CHART.width;
          let nearest = 0;
          for (let i = 1; i < points.length; i++) {
            if (Math.abs(points[i]!.x - x) < Math.abs(points[nearest]!.x - x)) nearest = i;
          }
          setHover(nearest);
        }}
      >
        <defs>
          {/* The area wash: the accent at 10%, fading out entirely by the
              baseline so the fill never draws a hard edge across the panel. */}
          <linearGradient id={gradientId} x1="0" y1="0" x2="0" y2="1">
            <stop offset="0%" stopColor="var(--accent)" stopOpacity="0.18" />
            <stop offset="100%" stopColor="var(--accent)" stopOpacity="0" />
          </linearGradient>
        </defs>

        {/* Four hairline gridlines. Recessive, solid, and unlabelled: the
            hero number says where the line is now and the tooltip says where
            any point was, so a y-axis of rating numbers would be three more
            columns of text saying what the line already says. */}
        {[0, 1, 2, 3].map((step) => {
          const y =
            CHART.padTop +
            ((CHART.height - CHART.padTop - CHART.padBottom) * (step + 1)) / 5;
          return (
            <line
              key={step}
              className="chart__grid"
              x1={CHART.padX}
              x2={CHART.width - CHART.padX}
              y1={y}
              y2={y}
            />
          );
        })}

        {/* Season boundaries, drawn UNDER the data line so the trend stays
            legible where it crosses one. Dashed and set apart from the accent
            so a divider never reads as another series. */}
        {dividers.map((divider, index) => (
          <line
            key={`season:${index}`}
            className="chart__season-line"
            x1={divider.x}
            x2={divider.x}
            y1={CHART.padTop}
            y2={CHART.height - CHART.padBottom}
          />
        ))}

        <path className="chart__area" d={area} fill={`url(#${gradientId})`} />
        <polyline className="chart__line" points={line} />

        {active && (
          <line
            className="chart__crosshair"
            x1={active.x}
            x2={active.x}
            y1={CHART.padTop}
            y2={CHART.height - CHART.padBottom}
          />
        )}
      </svg>

      {/* The dots are HTML, not <circle>.
          
          The chart stretches to the panel with preserveAspectRatio="none", so
          the SVG's x axis is scaled by ~3x and its y axis by 1 -- which turns
          every circle into a visibly squashed ellipse. `vector-effect` fixes
          the STROKE width under that scaling and does nothing for geometry.
          Positioning the markers as absolutely-placed HTML at a percentage of
          the box sidesteps the scaling entirely: they are round at every
          window width, and they track the line through any resize because the
          percentage is computed from the same coordinates the polyline uses. */}
      <div className="chart__dots" aria-hidden="true">
        {points.map((point, index) => (
          <span
            key={`${point.at}:${index}`}
            className={`chart__dot${index === points.length - 1 ? ' chart__dot--last' : ''}${
              hover === index ? ' chart__dot--hover' : ''
            }`}
            style={{
              left: `${(point.x / CHART.width) * 100}%`,
              top: `${(point.y / CHART.height) * 100}%`,
            }}
          />
        ))}
      </div>

      {/* Season labels, HTML so they wear the app's overline token and a chip
          background the way <text> cannot. Pinned to the top of the plot at the
          same x as their line, and centred on it -- clamped a touch from the
          edges so a boundary near the start or end of the run does not push its
          chip off the panel. */}
      {dividers.length > 0 && (
        <div className="chart__seasons" aria-hidden="true">
          {dividers.map((divider, index) => (
            <span
              key={`season-label:${index}`}
              className="chart__season-label"
              style={{ left: `${clamp01((divider.x / CHART.width)) * 100}%` }}
            >
              {divider.label}
            </span>
          ))}
        </div>
      )}

      {/* The tooltip is HTML, not SVG text: it needs the app's type tokens and
          a background, and <text> has neither. Positioned as a percentage so
          it tracks the chart through any resize. */}
      {active && (
        <div
          className="chart__tip"
          style={{
            left: `${(active.x / CHART.width) * 100}%`,
            top: `${(active.y / CHART.height) * 100}%`,
          }}
        >
          <span className="chart__tip-value">{active.rating.toLocaleString()}</span>
          <span className="chart__tip-date">{dayLabel(active.at)}</span>
        </div>
      )}
      </div>

      <div className="chart__axis">
        <span className="overline">{dayLabel(points[0]!.at)}</span>
        <span className="overline">{dayLabel(last.at)}</span>
      </div>
    </div>
  );
}

/* -------------------------------------------------------------------------
 * Playstyle radar
 * ------------------------------------------------------------------------- */

const RADAR = { size: 260, centre: 130, radius: 92 };

/**
 * Vertex position for axis `index` of `count`, `fraction` of the way out.
 *
 * -90 degrees so the first axis points straight up; clockwise from there,
 * which is the direction the labels read.
 */
function vertex(index: number, count: number, fraction: number): { x: number; y: number } {
  const angle = (index / count) * Math.PI * 2 - Math.PI / 2;
  return {
    x: RADAR.centre + Math.cos(angle) * RADAR.radius * fraction,
    y: RADAR.centre + Math.sin(angle) * RADAR.radius * fraction,
  };
}

function polygon(count: number, fraction: number, values?: readonly number[]): string {
  return Array.from({ length: count }, (_, index) => {
    const point = vertex(index, count, values ? values[index]! : fraction);
    return `${point.x.toFixed(1)},${point.y.toFixed(1)}`;
  }).join(' ');
}

/** Exported for the Home page's map chart, which is drawn in the same style. */
export function PerformanceRadar({ axes }: { axes: Axis[] }) {
  const t = useT();
  const count = axes.length;
  const values = axes.map((axis) => axis.fraction);

  return (
    <div className="radar">
      <svg
        className="radar__svg"
        viewBox={`0 0 ${RADAR.size} ${RADAR.size}`}
        role="img"
        aria-label={t('prf.stats.radarAria').replace('{axes}', axes.map((a) => a.caption).join(', '))}
      >
        {/* Three rings at 33/66/100%, plus a spoke per axis. Hairline and
            recessive: the web the shape sits in should be readable and never
            competitive with the shape itself. */}
        {[0.34, 0.67, 1].map((ring) => (
          <polygon key={ring} className="radar__ring" points={polygon(count, ring)} />
        ))}
        {axes.map((axis, index) => {
          const outer = vertex(index, count, 1);
          return (
            <line
              key={axis.key}
              className="radar__spoke"
              x1={RADAR.centre}
              y1={RADAR.centre}
              x2={outer.x}
              y2={outer.y}
            />
          );
        })}

        <polygon className="radar__shape" points={polygon(count, 0, values)} />

        {axes.map((axis, index) => {
          const point = vertex(index, count, values[index]!);
          return <circle key={axis.key} className="radar__vertex" cx={point.x} cy={point.y} r={4} />;
        })}
      </svg>

      {/* Labels are HTML positioned over the SVG rather than <text> nodes, so
          they wear the app's overline token and stay legible at any size. */}
      <div className="radar__labels" aria-hidden="true">
        {axes.map((axis, index) => {
          // Pushed past the outer ring so the label clears the shape at full
          // extension.
          const at = vertex(index, count, 1.28);
          return (
            <span
              key={axis.key}
              className="radar__label"
              style={{
                left: `${(at.x / RADAR.size) * 100}%`,
                top: `${(at.y / RADAR.size) * 100}%`,
              }}
            >
              {axis.label}
            </span>
          );
        })}
      </div>
    </div>
  );
}

/* -------------------------------------------------------------------------
 * The section
 * ------------------------------------------------------------------------- */

/**
 * What the Playstyle panel says the figures beneath it describe.
 *
 * It says the SEASON and the SAMPLE SIZE together on purpose. A single season
 * can be four maps, and "K/D 0.6" over four maps is a very different claim
 * from the same figure over four hundred -- the reader needs the denominator
 * to know which one they are looking at.
 */
function playstyleSubtitle(
  season: number,
  shown: Stats | null | undefined,
  loading: boolean,
  error: string | null,
  t: (key: MessageKey) => string,
): string {
  const scope = season === ALL_SEASONS ? t('prf.stats.allSeasons') : seasonNameT(season, t);
  if (error) return `${scope} - ${error}`;
  if (loading || !shown) return t('prf.stats.scopeLoading').replace('{scope}', scope);
  return t('prf.stats.scopeMaps').replace('{scope}', scope).replace('{n}', String(shown.matches));
}

export function ProfileStatsSection({
  status,
  steamId,
  stats,
  seasons,
  rows,
  elo,
  loading,
  season: givenSeason,
  ratingOnly,
  mode,
}: {
  status: BridgeStatus;
  /**
   * 5v5 or Wingman only (14 Nov 2026, the 5v5 / Wingman switch on the Stats
   * page and the profile). `stats` and `rows` must then be that mode's too;
   * the season totals are read for that mode, and Wingman draws the Wingman
   * rating. Without it, every map together and the 5v5 rating, as before.
   */
  mode?: StatsMode;
  /**
   * Only the skill rating over time, without the playstyle chart beside it.
   * The Stats page asks for this: its own skill ratings graph does that job.
   */
  ratingOnly?: boolean;
  /**
   * The season to show, when the page around this section has its own season
   * picker (the Stats page). The section's own picker is then left out.
   */
  season?: number;
  /** Whose page this is; '' means the signed-in player. */
  steamId: string;
  /** Totals across every season, as profile/view already fetched them. */
  stats: Stats | undefined;
  /** Internal season numbers this player has scored maps in. */
  seasons: number[];
  rows: RecentMatch[];
  /** The Elo profile, used only to know whether the rating may be shown. */
  elo?: EloProfile;
  loading: boolean;
}) {
  // ALL_SEASONS is served from the copy profile/view already delivered; any
  // other value is one small read against the Elo host. Moving the picker must
  // not refetch the inventory and the friends list, which is what putting the
  // season on profile/view would have cost.
  const t = useT();
  const wingman = mode === 'wingman';
  const [ownSeason, setSeason] = useState<number>(ALL_SEASONS);
  const season = givenSeason ?? ownSeason;
  const {
    stats: scopedStats,
    loading: seasonLoading,
    error: seasonError,
  } = useSeasonStats(status, steamId, season, mode);

  const shown = season === ALL_SEASONS ? stats : scopedStats;
  const built = useMemo(() => (shown ? buildAxes(shown, t) : null), [shown, t]);

  if (!stats || stats.matches === 0) {
    return (
      <Panel title={t('prf.stats.performance')}>
        <div className="empty-state">
          <p className="overline empty-state__title">
            {loading ? t('common.loading') : t('prf.stats.noMaps')}
          </p>
          <p className="empty-state__detail">
            {loading
              ? t('prf.stats.fetching')
              : t('prf.stats.emptyDetail')}
          </p>
        </div>
      </Panel>
    );
  }

  // The current rating, and ONLY when the service is willing to show it. During
  // placements -- including the fresh placements a new season resets everyone
  // to -- the Elo host withholds the number (ratingVisible === false), and the
  // hero must honour that rather than surfacing the last rating it can find in
  // the match rows, which would leak the very number placements exist to hide.
  const current = (() => {
    if (wingman) {
      // Wingman has placements of its own; the same rule holds for them.
      const own = elo && elo.known ? elo.wingman : undefined;
      if (own) {
        return own.ratingVisible === true && typeof own.skillRating === 'number' ? own.skillRating : null;
      }
      const newestWingman = rows.find((row) => row.mode === 'wingman');
      return !elo && newestWingman && typeof newestWingman.eloAfter === 'number' ? newestWingman.eloAfter : null;
    }
    if (elo && elo.known) {
      return elo.ratingVisible === true && typeof elo.skillRating === 'number'
        ? elo.skillRating
        : null;
    }
    // No Elo profile supplied: fall back to the newest scored map only (rows are
    // newest-first), so a player mid-placements still does not surface an older
    // rating from before them.
    const newest = rows.find((row) => row.mode !== 'wingman' && row.mode !== 'league' && row.mode !== 'cup');
    return newest && typeof newest.eloAfter === 'number' ? newest.eloAfter : null;
  })();

  const ratingPanel = (
      <Panel
        title={t('prf.stats.skillRating')}
        subtitle={t('prf.stats.skillSubtitle')}
        actions={
          /* The hero figure. One per view, and this is it: the number a
             player came to the page for. Set in --font-ui rather than the
             display face -- see the numeral note in tokens.css. */
          current !== null ? (
            <span className="stats__hero">
              {current.toLocaleString()}
              <span className="overline stats__hero-unit">SR</span>
            </span>
          ) : undefined
        }
      >
        <EloProgression rows={rows} wingman={wingman} />
      </Panel>
  );
  if (ratingOnly) return ratingPanel;

  return (
    <div className="stats-row">
      {ratingPanel}

      <Panel
        title={t('prf.stats.playstyle')}
        subtitle={
          (mode ? `${t(wingman ? 'st.mode.wingman' : 'st.mode.5v5')} · ` : '') +
          playstyleSubtitle(season, shown, seasonLoading, seasonError, t)
        }
        actions={
          /* Seasons are derived from each map's own timestamp, so the list
             covers everything this player ever played -- including seasons
             from before per-season stats existed. */
          givenSeason === undefined ? (
            <SeasonSelect
              label={t('prf.season')}
              seasons={seasons}
              value={season}
              onChange={setSeason}
              allLabel={t('prf.stats.allSeasons')}
            />
          ) : undefined
        }
      >
        {/* Radar beside its figures, wrapping to radar-over-figures only when
            the panel is genuinely narrow. The radar is a fixed square and the
            panel is as wide as the content column, so stacking them by default
            left most of the panel empty. */}
        <div className="playstyle">
          {built && <PerformanceRadar axes={built.axes} />}

          {/* The figures the shape is made of. This is the chart's table view:
              a radar shows proportion well and exact value badly, so the
              numbers are printed rather than left to be estimated off a
              spoke -- which is also what makes the chart readable without
              colour vision. */}
          <dl className="stats-strip">
            {built?.axes.map((axis) => (
              <div className="stats-strip__cell" key={axis.key}>
                <dd className="stats-strip__value">{axis.display}</dd>
                <dt className="overline stats-strip__label">{axis.caption}</dt>
              </div>
            ))}
          </dl>
        </div>

        {built && !built.hasHeadshotData && (
          <p className="stats__note empty-state__detail">
            {t('prf.stats.noHeadshots')}
          </p>
        )}
      </Panel>
    </div>
  );
}
