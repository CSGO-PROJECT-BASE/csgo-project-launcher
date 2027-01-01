import { Panel } from './Panel';
import { gradeClass } from '../analysis';
import type { Grade, Metrics } from '../analysis';
import { useT } from '../i18n/i18n';

/**
 * Entries and trades (2 Nov 2026), the way Leetify and Refrag break them
 * down: opening duels (the first kill of a round; on T side these are your
 * entries) and trades, for each side and both together.
 *
 * EntriesTradesMatch is one map (the match analysis's Duels tab), from the
 * player's whole-map and per-side figures. EntriesTradesCareer is the Stats
 * page's Duels and trading section, from the added-up counts (style).
 */

interface Row {
  label: string;
  rounds: number;
  openingKills: number;
  openingDeaths: number;
  /** undefined: not counted for this row (the career counts have no per-side trade kills). */
  tradeKills?: number;
  tradeChances?: number;
  tradedDeaths: number;
  tradeableDeaths: number;
}

const num = (metrics: Metrics | undefined, key: string): number => {
  const value = metrics?.[key];
  return typeof value === 'number' && Number.isFinite(value) ? value : 0;
};

const pct = (a: number, b: number): number | undefined => (b > 0 ? a / b : undefined);
const percent = (value: number | undefined) => (value === undefined ? '—' : `${Math.round(value * 100)}%`);

// Good, alright or needs work against the comparison, like the rest of the page.
function tone(mine: number | undefined, theirs: number | undefined): Grade | null {
  if (mine === undefined || theirs === undefined) return null;
  const lead = mine - theirs;
  return lead > 0.05 ? 'good' : lead < -0.05 ? 'bad' : 'ok';
}

interface Compare {
  openingWin?: number;
  openingTaken?: number;
  tradeTaken?: number;
  traded?: number;
  label: string;
}

// The table of first duels and trades.
function Table({ rows, compare }: { rows: Row[]; compare?: Compare }) {
  const t = useT();
  return (
    <div className="mdetail__scroll">
      <table className="stat-table etrades">
        <thead>
          <tr>
            <th className="overline">{t('et.side')}</th>
            <th className="overline stat-table__num" title={t('et.openingHint')}>
              {t('et.opening')}
            </th>
            <th className="overline stat-table__num">{t('et.won')}</th>
            <th className="overline stat-table__num" title={t('et.takenHint')}>
              {t('et.taken')}
            </th>
            <th className="overline stat-table__num" title={t('et.tradeKillsHint')}>
              {t('et.tradeKills')}
            </th>
            <th className="overline stat-table__num" title={t('et.tradedHint')}>
              {t('et.traded')}
            </th>
          </tr>
        </thead>
        <tbody>
          {rows.map((row) => {
            const attempts = row.openingKills + row.openingDeaths;
            const won = pct(row.openingKills, attempts);
            const taken = pct(attempts, row.rounds);
            const trades = row.tradeKills === undefined ? undefined : pct(row.tradeKills, row.tradeChances ?? 0);
            const traded = pct(row.tradedDeaths, row.tradeableDeaths);
            return (
              <tr key={row.label}>
                <td>{row.label}</td>
                <td className="stat-table__num">{attempts > 0 ? `${row.openingKills}–${row.openingDeaths}` : '—'}</td>
                <td className={`stat-table__num${gradeClass(tone(won, compare?.openingWin))}`}>{percent(won)}</td>
                <td className="stat-table__num">{percent(taken)}</td>
                <td className={`stat-table__num${gradeClass(tone(trades, compare?.tradeTaken))}`}>
                  {row.tradeKills === undefined
                    ? '—'
                    : (row.tradeChances ?? 0) > 0
                      ? `${row.tradeKills} / ${row.tradeChances} · ${percent(trades)}`
                      : '—'}
                </td>
                <td className={`stat-table__num${gradeClass(tone(traded, compare?.traded))}`}>
                  {row.tradeableDeaths > 0 ? `${row.tradedDeaths} / ${row.tradeableDeaths} · ${percent(traded)}` : '—'}
                </td>
              </tr>
            );
          })}
        </tbody>
      </table>
      {compare && (
        <p className="row__meta row__meta--wrap etrades__compare">
          {compare.label}: {t('et.won')} {percent(compare.openingWin)} · {t('et.taken')} {percent(compare.openingTaken)} ·{' '}
          {t('et.tradeKills')} {percent(compare.tradeTaken)} · {t('et.traded')} {percent(compare.traded)}
        </p>
      )}
    </div>
  );
}

function Extras({ items }: { items: Array<[string, string]> }) {
  return (
    <dl className="stat-grid manalysis__facts">
      {items.map(([label, value]) => (
        <div className="stat-grid__cell" key={label}>
          <dt className="overline">{label}</dt>
          <dd>{value}</dd>
        </div>
      ))}
    </dl>
  );
}

function rowFrom(label: string, m: Metrics | undefined, withTrades: boolean): Row {
  return {
    label,
    rounds: num(m, 'rounds'),
    openingKills: num(m, 'openingKills'),
    openingDeaths: num(m, 'openingDeaths'),
    tradeKills: withTrades ? num(m, 'tradeKills') : undefined,
    tradeChances: withTrades ? num(m, 'tradeChances') : undefined,
    tradedDeaths: num(m, 'tradedDeaths'),
    tradeableDeaths: num(m, 'tradeableDeaths'),
  };
}

/** One map: the picked player's entries and trades, each side and both. */
export function EntriesTradesMatch({
  whole,
  t: tSide,
  ct,
  compare,
  compareLabel,
}: {
  whole: Metrics;
  t: Metrics;
  ct: Metrics;
  /** The figures it is measured against (the community or another player). */
  compare: Metrics;
  compareLabel: string;
}) {
  const t = useT();
  const roundsWonAfter = num(whole, 'openingKillRoundsWon');
  const openingKills = num(whole, 'openingKills');
  const fraction = (key: string) => {
    const value = compare[key];
    return typeof value === 'number' && Number.isFinite(value) ? value / 100 : undefined;
  };
  return (
    <div className="manalysis__block">
      <p className="overline">{t('et.title')}</p>
      <Table
        rows={[rowFrom('T', tSide, true), rowFrom('CT', ct, true), rowFrom(t('et.all'), whole, true)]}
        compare={{
          openingWin: fraction('openingWinPct'),
          openingTaken: fraction('openingAttemptPct'),
          tradeTaken: fraction('tradeKillPct'),
          traded: fraction('tradedDeathPct'),
          label: compareLabel,
        }}
      />
      <Extras
        items={[
          [t('et.afterOpening'), openingKills > 0 ? `${roundsWonAfter} / ${openingKills}` : '—'],
          [t('et.untraded'), String(Math.round(num(whole, 'isolatedDeaths')))],
          [t('et.missed'), whole.missedTrades === undefined ? '—' : String(Math.round(num(whole, 'missedTrades')))],
        ]}
      />
      <p className="row__meta row__meta--wrap">{t('et.sub')}</p>
    </div>
  );
}

/** Every analysed map added up, with each side, against the player's rank or everyone. */
export function EntriesTradesCareer({
  style,
  pool,
  poolLabel,
}: {
  style: Metrics | undefined;
  pool: Metrics | undefined;
  poolLabel: string;
}) {
  const t = useT();
  const side = (prefix: 't' | 'ct', label: string): Row => ({
    label,
    rounds: num(style, `${prefix}Rounds`),
    openingKills: num(style, `${prefix}OpeningKills`),
    openingDeaths: num(style, `${prefix}OpeningDeaths`),
    tradedDeaths: num(style, `${prefix}TradedDeaths`),
    tradeableDeaths: num(style, `${prefix}TradeableDeaths`),
  });
  const poolAttempts = num(pool, 'openingKills') + num(pool, 'openingDeaths');
  const countedRounds = num(style, 'rounds');
  const perHundred = (key: string, rounds: number) =>
    rounds > 0 ? (Math.round((num(style, key) / rounds) * 1000) / 10).toFixed(1) : '—';
  return (
    <Panel title={t('et.title')} subtitle={t('et.sub')} className="smore__wide">
      <Table
        rows={[side('t', 'T'), side('ct', 'CT'), rowFrom(t('et.all'), style, true)]}
        compare={
          pool
            ? {
                openingWin: pct(num(pool, 'openingKills'), poolAttempts),
                openingTaken: pct(poolAttempts, num(pool, 'rounds')),
                tradeTaken: pct(num(pool, 'tradeKills'), num(pool, 'tradeChances')),
                traded: pct(num(pool, 'tradedDeaths'), num(pool, 'tradeableDeaths')),
                label: poolLabel,
              }
            : undefined
        }
      />
      <Extras
        items={[
          [t('et.untradedPer'), perHundred('isolatedDeaths', num(style, 'rounds'))],
          [t('et.missedPer'), perHundred('missedTrades', countedRounds)],
        ]}
      />
    </Panel>
  );
}
