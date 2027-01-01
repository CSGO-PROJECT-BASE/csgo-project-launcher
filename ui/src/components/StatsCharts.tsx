// The charts on Stats.

import { useState } from 'react';

import { Panel } from './Panel';
import {
  OVERALL_METRICS,
  STYLE_MIN_ROUNDS,
  TIME_SLICES,
  clock,
  formatMetric,
  grade,
  roleFits,
  styleFigures,
  trend,
} from '../analysis';
import type { Deciles, MetricDef, Metrics, PlayerAnalysisMap, StyleFigures } from '../analysis';
import type { RecentMatch } from '../bridge/types';
import type { MessageKey } from '../i18n/catalog';
import { useT } from '../i18n/i18n';
import { mapTitle } from '../radar';
import './StatsCharts.css';

/**
 * The charts on the Stats page (4 Oct 2026, late): what kind of player you
 * are, when in the round you fight, how your maps have gone lately, the skill
 * rating you gained and lost, and the T side beside the CT side.
 *
 * One colour rule throughout: green is good, blue is alright, red is poor.
 * Kills are green and deaths red; the T side is gold and the CT side blue,
 * as everywhere else in the launcher.
 */

const percent = (share: number | undefined) => (share === undefined ? '—' : `${Math.round(share * 100)}%`);
const time = (seconds: number | undefined) => (seconds === undefined ? '—' : clock(seconds));

/** What the three colours mean, in one line. */
export function GradeKey() {
  const t = useT();
  return (
    <p className="gradekey">
      <span className="gradekey__item grade--good">{t('st.key.good')}</span>
      <span className="gradekey__item grade--ok">{t('st.key.ok')}</span>
      <span className="gradekey__item grade--bad">{t('st.key.bad')}</span>
    </p>
  );
}

/* --- Playstyle ----------------------------------------------------------- */

// The playstyle drawing with its names.
export function PlaystylePanel({ style, community }: { style: Metrics | undefined; community?: Metrics }) {
  const t = useT();
  const figures = styleFigures(style);
  const fits = roleFits(figures, (community?.maps ?? 0) >= 10 ? styleFigures(community) : undefined);
  const enough = figures.rounds >= STYLE_MIN_ROUNDS;
  // A role is only named when the maps really fit it; otherwise the player
  // does a bit of everything.
  const main = enough && fits[0] && fits[0].score >= 50 ? fits[0] : null;
  const second = main && fits[1] && fits[1].score >= 45 && main.score - fits[1].score <= 20 ? fits[1] : null;
  const role = main ? main.id : 'allround';
  const facts: Array<[MessageKey, string]> = [
    ['st.style.f.awp', percent(figures.awpShare)],
    ['st.style.f.opening', percent(figures.tOpening)],
    ['st.style.f.late', percent(figures.lateKillShare)],
    ['st.style.f.isolated', percent(figures.isolatedShare)],
    ['st.style.f.lastAlive', percent(figures.lastAliveShare)],
    ['st.style.f.spot', percent(figures.spotShare)],
    ['st.style.f.ctSurvived', percent(figures.ctSurvived)],
    ['st.style.f.utility', figures.utilityPerRound === undefined ? '—' : figures.utilityPerRound.toFixed(1)],
    ['st.style.f.flashAssists', figures.flashAssistsPerMap === undefined ? '—' : figures.flashAssistsPerMap.toFixed(1)],
    ['st.style.f.trades', percent(figures.tradeShare)],
  ];
  // Only once a map read by the newer reader is in: before that there is no figure.
  if (figures.tMateDist !== undefined) {
    facts.push(['st.habit.distT', `${(figures.tMateDist * 0.01905).toFixed(1)} m`]);
  }
  return (
    <Panel title={t('st.style.title')} subtitle={t('st.style.subtitle')}>
      {!enough ? (
        <p className="empty-state__detail">{t('st.style.needMore')}</p>
      ) : (
        <div className="pstyle">
          <div className="pstyle__role">
            <p className="overline">{t('st.style.main')}</p>
            <p className="pstyle__name">{t(`st.role.${role}` as MessageKey)}</p>
            <p className="pstyle__text">{t(`st.role.${role}.text` as MessageKey)}</p>
            {second && (
              <p className="pstyle__also">
                {t('st.style.also')} <strong>{t(`st.role.${second.id}` as MessageKey)}</strong>
              </p>
            )}
          </div>
          <div className="pstyle__fits">
            {fits.map((fit) => (
              <div className={`pstyle__fit${main?.id === fit.id ? ' pstyle__fit--main' : ''}`} key={fit.id}>
                <span className="pstyle__fit-name">{t(`st.role.${fit.id}` as MessageKey)}</span>
                <span className="pstyle__fit-bar" aria-hidden="true">
                  <span style={{ width: `${Math.max(2, fit.score)}%` }} />
                </span>
                <span className="pstyle__fit-score">{fit.score}</span>
              </div>
            ))}
          </div>
          <dl className="pstyle__facts">
            {facts.map(([label, value]) => (
              <div className="pstyle__fact" key={label}>
                <dt>{t(label)}</dt>
                <dd>{value}</dd>
              </div>
            ))}
          </dl>
        </div>
      )}
    </Panel>
  );
}

/* --- Timings ------------------------------------------------------------- */

function TimeTile({
  label,
  seconds,
  others,
}: {
  label: string;
  seconds: number | undefined;
  others: number | undefined;
}) {
  const t = useT();
  const gap = seconds !== undefined && others !== undefined ? Math.round(seconds - others) : null;
  return (
    <div className="ptime__tile">
      <p className="overline">{label}</p>
      <p className="ptime__value">{time(seconds)}</p>
      {others !== undefined && (
        <p className="ptime__note">
          {t('st.time.others')} {time(others)}
          {gap !== null && gap !== 0 && (
            <span className="ptime__gap">
              {' · '}
              {t(gap < 0 ? 'st.time.sooner' : 'st.time.later').replace('{n}', String(Math.abs(gap)))}
            </span>
          )}
        </p>
      )}
    </div>
  );
}

// When in a round you do things.
export function TimingsPanel({ style, community }: { style: Metrics | undefined; community: Metrics | undefined }) {
  const t = useT();
  const mine = styleFigures(style);
  const theirs: Partial<StyleFigures> = (community?.maps ?? 0) >= 10 ? styleFigures(community) : {};
  const peak = Math.max(1, ...mine.killSlices, ...mine.deathSlices);
  const any = mine.firstFight !== undefined;
  return (
    <Panel title={t('st.time.title')} subtitle={t('st.time.subtitle')}>
      {!any ? (
        <p className="empty-state__detail">{t('st.style.needMore')}</p>
      ) : (
        <div className="ptime">
          <div className="ptime__tiles">
            <TimeTile label={t('st.time.first')} seconds={mine.firstFight} others={theirs.firstFight} />
            <TimeTile label={t('st.time.firstT')} seconds={mine.tFirstFight} others={theirs.tFirstFight} />
            <TimeTile label={t('st.time.firstCT')} seconds={mine.ctFirstFight} others={theirs.ctFirstFight} />
            <TimeTile label={t('st.time.kill')} seconds={mine.killTime} others={theirs.killTime} />
            <TimeTile label={t('st.time.death')} seconds={mine.deathTime} others={theirs.deathTime} />
          </div>
          <div className="ptime__chart-block">
            <p className="overline">{t('st.time.chart')}</p>
            <div className="ptime__chart" role="img" aria-label={t('st.time.chart')}>
              {Array.from({ length: TIME_SLICES }, (_, i) => {
                const from = clock(i * 15);
                const label = i === TIME_SLICES - 1 ? `${from}+` : from;
                const kills = mine.killSlices[i] ?? 0;
                const deaths = mine.deathSlices[i] ?? 0;
                return (
                  <div className="ptime__slice" key={i} title={`${label} · ${t('st.time.kills')} ${kills} · ${t('st.time.deaths')} ${deaths}`}>
                    {/* The two counts one above the other over their pair of
                        bars, in the bars' colours (8 Oct 2026). Side by side
                        they ran into the next pair's: "37 25 111 88 133". */}
                    <span className="ptime__counts">
                      <span className="ptime__count ptime__count--kills">{kills}</span>
                      <span className="ptime__count ptime__count--deaths">{deaths}</span>
                    </span>
                    <div className="ptime__bars">
                      <span className="ptime__bar ptime__bar--kills" style={{ height: `${(kills / peak) * 100}%` }} />
                      <span className="ptime__bar ptime__bar--deaths" style={{ height: `${(deaths / peak) * 100}%` }} />
                    </div>
                    <span className="ptime__label">{label}</span>
                  </div>
                );
              })}
            </div>
            <p className="pkey">
              <span className="pkey__item pkey__item--kills">{t('st.time.kills')}</span>
              <span className="pkey__item pkey__item--deaths">{t('st.time.deaths')}</span>
            </p>
          </div>
          <p className="ptime__note">
            {t(mine.exactMaps > 0 && mine.exactMaps >= mine.maps ? 'st.time.noteExact' : 'st.time.note')}
          </p>
        </div>
      )}
    </Panel>
  );
}

/* --- Form: map by map ---------------------------------------------------- */

const FORM_KEYS = ['rating', 'adr', 'kast', 'headshotPct', 'swing'];
const FORM_METRICS: MetricDef[] = FORM_KEYS.map((key) => OVERALL_METRICS.find((metric) => metric.key === key)).filter(
  (metric): metric is MetricDef => metric !== undefined,
);
/** The most maps drawn; the newest ones are kept. */
const FORM_MAPS = 30;

/** A change with its sign, in the figure's own digits. */
function signed(metric: MetricDef, change: number): string {
  const text = Math.abs(change).toFixed(metric.digits);
  return `${change >= 0 ? '+' : '−'}${text}${metric.unit === '%' ? '%' : ''}`;
}

export function FormPanel({
  recent,
  deciles,
  community,
}: {
  recent: PlayerAnalysisMap[];
  deciles: Deciles | undefined;
  community: Metrics;
}) {
  const t = useT();
  const [key, setKey] = useState('rating');
  const metric = FORM_METRICS.find((entry) => entry.key === key) ?? FORM_METRICS[0]!;
  // Oldest on the left.
  const maps = recent
    .filter((entry) => typeof entry[metric.key] === 'number')
    .slice(0, FORM_MAPS)
    .reverse();
  const values = maps.map((entry) => entry[metric.key] as number);
  const average = values.length > 0 ? values.reduce((sum, value) => sum + value, 0) / values.length : 0;
  const moved = trend(recent, metric.key);
  // Round swing runs either side of zero; everything else is drawn from a
  // floor a little under the lowest map, so the differences can be seen.
  const centred = metric.key === 'swing';
  const high = Math.max(...values, centred ? 1 : average);
  const low = Math.min(...values, centred ? -1 : average);
  const reach = Math.max(Math.abs(high), Math.abs(low), 1e-9);
  const floor = low - (high - low) * 0.25;
  const height = (value: number) =>
    centred ? (Math.abs(value) / reach) * 50 : ((value - floor) / Math.max(high - floor, 1e-9)) * 100;
  const averageAt = centred ? 50 : height(average);
  return (
    <Panel
      title={t('st.form.title')}
      subtitle={t('st.form.subtitle')}
      actions={
        <div className="manalysis__tabs" role="tablist">
          {FORM_METRICS.map((entry) => (
            <button
              key={entry.key}
              type="button"
              role="tab"
              aria-selected={entry.key === metric.key}
              className={`manalysis__tab${entry.key === metric.key ? ' manalysis__tab--on' : ''}`}
              onClick={() => setKey(entry.key)}
            >
              {t(entry.label)}
            </button>
          ))}
        </div>
      }
    >
      {maps.length < 2 ? (
        <p className="empty-state__detail">{t('st.style.needMore')}</p>
      ) : (
        <div className="pform">
          {moved && (
            <div className="pform__moved">
              <div className="pform__moved-cell">
                <p className="overline">{t('st.form.last').replace('{n}', String(moved.n))}</p>
                <p className="pform__moved-value">{formatMetric(metric, moved.latest)}</p>
              </div>
              <div className="pform__moved-cell">
                <p className="overline">{t('st.form.before')}</p>
                <p className="pform__moved-value pform__moved-value--quiet">{formatMetric(metric, moved.earlier)}</p>
              </div>
              <div className="pform__moved-cell">
                <p className="overline">{t('st.form.change')}</p>
                <p
                  className={`pform__moved-value ${
                    Math.abs(moved.change) < 0.5 * 10 ** -metric.digits
                      ? 'grade--ok'
                      : moved.change > 0
                        ? 'grade--good'
                        : 'grade--bad'
                  }`}
                >
                  {moved.change > 0 ? '▲ ' : moved.change < 0 ? '▼ ' : ''}
                  {signed(metric, moved.change)}
                </p>
              </div>
            </div>
          )}
          <div className={`pform__chart${centred ? ' pform__chart--centred' : ''}`}>
            <span className="pform__average" style={{ bottom: `${averageAt}%` }}>
              <span className="pform__average-label">
                {centred ? '0' : `${t('st.form.average')} ${formatMetric(metric, average)}`}
              </span>
            </span>
            {maps.map((entry, index) => {
              const value = values[index]!;
              const mark = grade(metric, value, deciles, community[metric.key]) ?? 'ok';
              const day = new Date(entry.at * 1000).toLocaleDateString(undefined, { day: 'numeric', month: 'short' });
              return (
                <span
                  key={`${entry.matchId}-${index}`}
                  className="pform__map"
                  title={`${mapTitle(entry.map)} · ${day} · ${formatMetric(metric, value)}`}
                >
                  <span
                    className={`pform__bar pform__bar--${mark}${centred && value < 0 ? ' pform__bar--below' : ''}`}
                    style={{ height: `${Math.max(2, height(value))}%` }}
                  />
                  <span className={`pform__result${entry.won ? ' pform__result--won' : ''}`} />
                </span>
              );
            })}
          </div>
          <div className="pform__foot">
            <GradeKey />
            <p className="pkey">
              <span className="pkey__item pkey__item--won">{t('st.form.won')}</span>
              <span className="pkey__item pkey__item--lost">{t('st.form.lost')}</span>
            </p>
          </div>
        </div>
      )}
    </Panel>
  );
}

/* --- Skill rating gained and lost ---------------------------------------- */

/** The most rated matches drawn; the newest ones are kept. */
const GAIN_MATCHES = 30;

export function GainsPanel({ rows }: { rows: RecentMatch[] }) {
  const t = useT();
  // `rows` is newest first. Wingman has its own rating and a league map
  // moves none, so neither belongs here; placements have no figure to show.
  const rated = rows
    .filter(
      (row) => row.mode !== 'wingman' && row.mode !== 'league' && row.mode !== 'cup' && !row.placement && typeof row.eloDelta === 'number',
    )
    .slice(0, GAIN_MATCHES)
    .reverse();
  const deltas = rated.map((row) => row.eloDelta as number);
  const gained = deltas.filter((delta) => delta > 0).reduce((sum, delta) => sum + delta, 0);
  const lost = deltas.filter((delta) => delta < 0).reduce((sum, delta) => sum + delta, 0);
  const net = gained + lost;
  const peak = Math.max(1, ...deltas.map((delta) => Math.abs(delta)));
  const plus = (value: number) => `${value > 0 ? '+' : value < 0 ? '−' : ''}${Math.abs(value).toLocaleString()}`;
  return (
    <Panel title={t('st.gains.title')} subtitle={t('st.gains.subtitle')}>
      {rated.length === 0 ? (
        <p className="empty-state__detail">{t('st.gains.none')}</p>
      ) : (
        <div className="pgains">
          <div className="pform__moved">
            <div className="pform__moved-cell">
              <p className="overline">{t('st.gains.net')}</p>
              <p className={`pform__moved-value ${net > 0 ? 'grade--good' : net < 0 ? 'grade--bad' : 'grade--ok'}`}>
                {net > 0 ? '▲ ' : net < 0 ? '▼ ' : ''}
                {plus(net)} SR
              </p>
            </div>
            <div className="pform__moved-cell">
              <p className="overline">{t('st.gains.won')}</p>
              <p className="pform__moved-value grade--good">{plus(gained)}</p>
            </div>
            <div className="pform__moved-cell">
              <p className="overline">{t('st.gains.lost')}</p>
              <p className="pform__moved-value grade--bad">{plus(lost)}</p>
            </div>
          </div>
          <div className="pgains__chart">
            {rated.map((row, index) => {
              const delta = deltas[index]!;
              const day = new Date(row.timestamp * 1000).toLocaleDateString(undefined, { day: 'numeric', month: 'short' });
              return (
                <span
                  key={`${row.matchId}-${index}`}
                  className="pgains__match"
                  title={`${row.mapLabel || row.map} · ${day} · ${row.roundsWon}–${row.roundsLost} · ${plus(delta)} SR`}
                >
                  <span className="pgains__half pgains__half--up">
                    {delta > 0 && <span className="pgains__bar pgains__bar--up" style={{ height: `${Math.max(4, (delta / peak) * 100)}%` }} />}
                  </span>
                  <span className="pgains__half pgains__half--down">
                    {delta < 0 && <span className="pgains__bar pgains__bar--down" style={{ height: `${Math.max(4, (-delta / peak) * 100)}%` }} />}
                  </span>
                </span>
              );
            })}
          </div>
        </div>
      )}
    </Panel>
  );
}

/* --- T side beside CT side, and what the kills are made with -------------- */

// Attack against defence.
export function SidesPanel({ you, style }: { you: Metrics; style: Metrics | undefined }) {
  const t = useT();
  const figures = styleFigures(style);
  const rating = OVERALL_METRICS.find((metric) => metric.key === 'rating')!;
  const adr = OVERALL_METRICS.find((metric) => metric.key === 'adr')!;
  // [label, T value, CT value, T text, CT text, grade for T, grade for CT]
  const rows: Array<{ label: string; tv?: number; cv?: number; tt: string; ct: string; tg: string; cg: string }> = [
    {
      label: t('an.m.rating'),
      tv: you.tRating,
      cv: you.ctRating,
      tt: formatMetric(rating, you.tRating),
      ct: formatMetric(rating, you.ctRating),
      tg: grade(rating, you.tRating) ?? '',
      cg: grade(rating, you.ctRating) ?? '',
    },
    {
      label: 'ADR',
      tv: you.tAdr,
      cv: you.ctAdr,
      tt: formatMetric(adr, you.tAdr),
      ct: formatMetric(adr, you.ctAdr),
      tg: grade(adr, you.tAdr) ?? '',
      cg: grade(adr, you.ctAdr) ?? '',
    },
    { label: t('st.sides.survived'), tv: figures.tSurvived, cv: figures.ctSurvived, tt: percent(figures.tSurvived), ct: percent(figures.ctSurvived), tg: '', cg: '' },
    { label: t('st.sides.opening'), tv: figures.tOpening, cv: figures.ctOpening, tt: percent(figures.tOpening), ct: percent(figures.ctOpening), tg: '', cg: '' },
    { label: t('st.time.first'), tv: figures.tFirstFight, cv: figures.ctFirstFight, tt: time(figures.tFirstFight), ct: time(figures.ctFirstFight), tg: '', cg: '' },
  ];
  const weapons: Array<[MessageKey, string, number]> = [
    ['st.w.rifle', 'rifle', figures.weapons.rifle],
    ['st.w.awp', 'awp', figures.weapons.awp],
    ['st.w.smg', 'smg', figures.weapons.smg],
    ['st.w.pistol', 'pistol', figures.weapons.pistol],
    ['st.w.other', 'other', figures.weapons.other],
  ];
  const kills = weapons.reduce((sum, [, , n]) => sum + n, 0);
  return (
    <Panel title={t('st.sides.title')} subtitle={t('st.sides.subtitle')}>
      <div className="psides">
        {rows.map((row) => {
          const most = Math.max(row.tv ?? 0, row.cv ?? 0, 1e-9);
          return (
            <div className="psides__row" key={row.label}>
              <span className="psides__label">{row.label}</span>
              <span className="psides__pair">
                <span className="psides__line">
                  <span className="psides__side psides__side--t">T</span>
                  <span className="psides__bar" aria-hidden="true">
                    <span className="psides__fill psides__fill--t" style={{ width: `${((row.tv ?? 0) / most) * 100}%` }} />
                  </span>
                  <span className={`psides__value${row.tg ? ` grade--${row.tg}` : ''}`}>{row.tt}</span>
                </span>
                <span className="psides__line">
                  <span className="psides__side psides__side--ct">CT</span>
                  <span className="psides__bar" aria-hidden="true">
                    <span className="psides__fill psides__fill--ct" style={{ width: `${((row.cv ?? 0) / most) * 100}%` }} />
                  </span>
                  <span className={`psides__value${row.cg ? ` grade--${row.cg}` : ''}`}>{row.ct}</span>
                </span>
              </span>
            </div>
          );
        })}
        {kills > 0 && (
          <div className="pweapons">
            <p className="overline">{t('st.w.title')}</p>
            <div className="pweapons__bar" aria-hidden="true">
              {weapons
                .filter(([, , n]) => n > 0)
                .map(([label, kind, n]) => (
                  <span key={kind} className={`pweapons__part pweapons__part--${kind}`} style={{ width: `${(n / kills) * 100}%` }} title={`${t(label)} ${Math.round((n / kills) * 100)}%`} />
                ))}
            </div>
            <p className="pkey">
              {weapons
                .filter(([, , n]) => n > 0)
                .map(([label, kind, n]) => (
                  <span key={kind} className={`pkey__item pkey__item--${kind}`}>
                    {t(label)} {Math.round((n / kills) * 100)}%
                  </span>
                ))}
            </p>
          </div>
        )}
      </div>
    </Panel>
  );
}
