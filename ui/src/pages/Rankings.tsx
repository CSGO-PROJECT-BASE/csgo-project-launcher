// The rankings.

import { useMemo, useState } from 'react';

import { Panel } from '../components/Panel';
import { PlayerLink } from '../components/PlayerLink';
import { ALL_SEASONS, SeasonSelect } from '../components/SeasonSelect';
import { seasonNameT } from '../season';
import { tierClass } from '../rankTier';
import { useLeaderboard } from '../bridge/useBridge';
import type { BridgeStatus, LadderMode, LadderRow } from '../bridge/types';
import { useT } from '../i18n/i18n';
import '../components/StatsModeSwitch.css';
import './Rankings.css';

interface RankingsProps {
  status: BridgeStatus;
}

/**
 * Ported from GraphicalClient::draw_rankings.
 *
 * The ladder arrives ordered and tiered by the launcher -- `rank` is
 * rank_tier_for_rating's answer, not a threshold table copied into TypeScript.
 * The filter below narrows what is shown; it never decides what a rating means.
 */

/** The chips the GDI page draws, in its order. */
const FILTERS = ['ALL', 'STAR', 'A', 'B', 'C', 'D', 'E'] as const;
type Filter = (typeof FILTERS)[number];

/**
 * Which chip a row belongs under.
 *
 * "Star" is its own tier; everything else is a letter plus a sub-level, so the
 * first character is the tier. This is the GDI filter's rule, and it is a
 * question about a STRING the launcher already produced rather than about a
 * rating -- which is why it can live here.
 */
function matchesFilter(row: LadderRow, filter: Filter): boolean {
  if (filter === 'ALL') return true;
  if (filter === 'STAR') return row.rank === 'Star';
  return row.rank !== 'Star' && row.rank.startsWith(filter);
}

/**
 * The medal a position wears.
 *
 * Three colours for the top three, accent blue for everybody else -- so the
 * podium is legible at a glance without the other ninety-seven rows competing
 * for the same attention.
 *
 * Keyed on POSITION IN THE CURRENT VIEW, not on global rank. Filtering to a
 * single tier renumbers the ladder from 1 (which is what the GDI page does,
 * and what the accent-blue `--top` rule here already did), so filtering to C
 * gives the best C player a gold badge. That is the intended reading: the
 * badge answers "where in this list", and the list is what the chips chose.
 */
const MEDALS = ['gold', 'silver', 'bronze'] as const;

function medalClass(index: number): string {
  return index < MEDALS.length ? `ladder__pos--${MEDALS[index]}` : 'ladder__pos--field';
}

/** Tier colour, keyed by the same letters the rank ladder uses. */
export function Rankings({ status }: RankingsProps) {
  const t = useT();
  const [season, setSeason] = useState<number>(ALL_SEASONS);
  // Which ladder: competitive (5v5) or Wingman, which has its own rating and
  // its own placements. Remembered on this PC like the Play page's mode; a
  // storage failure simply falls back to competitive.
  const [mode, setModeState] = useState<LadderMode>(() => {
    try {
      return window.localStorage.getItem('cs.rankingsMode') === 'wingman' ? 'wingman' : 'competitive';
    } catch {
      return 'competitive';
    }
  });
  const setMode = (next: LadderMode) => {
    setModeState(next);
    // A season Wingman was not played in has no Wingman ladder, so the
    // picker goes back to the live ladder rather than to an empty page.
    setSeason(ALL_SEASONS);
    try {
      window.localStorage.setItem('cs.rankingsMode', next);
    } catch {
      // Remembering the choice is a convenience, not a requirement.
    }
  };
  const { players, seasons, loading, error } = useLeaderboard(status, season, mode);
  const [filter, setFilter] = useState<Filter>('ALL');
  const wingman = mode === 'wingman';

  const rows = useMemo(
    () => (players ?? []).filter((row) => matchesFilter(row, filter)),
    [players, filter],
  );

  return (
    <Panel
      title={wingman ? t('prf.rank.titleWingman') : t('prf.rank.title')}
      subtitle={
        season === ALL_SEASONS
          ? wingman
            ? t('prf.rank.subtitleWingman')
            : t('prf.rank.subtitleLive')
          : t('prf.rank.subtitleSeason').replace('{season}', seasonNameT(season, t))
      }
      actions={
        /* Past seasons are reconstructed from match history rather than
           snapshotted, so this offers every season that was ever played --
           including the ones from before the picker existed. */
        <SeasonSelect
          label={t('prf.season')}
          seasons={seasons}
          value={season}
          onChange={setSeason}
          allLabel={t('prf.rank.liveLadder')}
        />
      }
    >
      {/* The same two tabs the Stats page uses (29 Nov 2026), instead of two
          big filled buttons: one look for this choice outside the Play page's
          queue cards. */}
      <div className="tabs stats-mode rankings__modes" role="tablist" aria-label={t('prf.rank.modeLabel')}>
        <button
          type="button"
          role="tab"
          aria-selected={!wingman}
          className={`tab${!wingman ? ' tab--current' : ''}`}
          onClick={() => setMode('competitive')}
        >
          {t('prf.rank.modeCompetitive')}
        </button>
        <button
          type="button"
          role="tab"
          aria-selected={wingman}
          className={`tab${wingman ? ' tab--current' : ''}`}
          onClick={() => setMode('wingman')}
        >
          {t('prf.rank.modeWingman')}
        </button>
      </div>

      <div className="filters">
        {FILTERS.map((id) => (
          <button
            key={id}
            type="button"
            className={`filter filter--${tierClass(id === 'STAR' ? 'Star' : id)}${
              filter === id ? ' filter--on' : ''
            }`}
            aria-pressed={filter === id}
            onClick={() => setFilter(id)}
          >
            {id === 'ALL' ? t('prf.rank.all') : id}
          </button>
        ))}
      </div>

      {rows.length === 0 ? (
        <div className="empty-state">
          <p className="overline empty-state__title">
            {error ? t('prf.rank.unavailable') : players === null || loading ? t('common.loading') : t('prf.rank.nobody')}
          </p>
          <p className="empty-state__detail">
            {error ??
              (players === null || loading
                ? t('prf.rank.fetching')
                : players.length === 0
                  ? season === ALL_SEASONS
                    ? wingman
                      ? t('prf.rank.noneRankedWingman')
                      : t('prf.rank.noneRanked')
                    : t('prf.rank.noneSeason').replace('{season}', seasonNameT(season, t))
                  : t('prf.rank.noneTier'))}
          </p>
        </div>
      ) : (
        <table className="ladder">
          <thead>
            <tr>
              <th className="overline ladder__pos" title={t('prf.rank.position')}>
                #
              </th>
              <th className="overline">{t('match.col.player')}</th>
              <th className="overline">{t('rewards.rank')}</th>
              <th className="overline ladder__num">{t('prf.rank.rating')}</th>
              <th className="overline ladder__num">{t('prf.record')}</th>
            </tr>
          </thead>
          <tbody>
            {rows.map((row, index) => (
              <tr key={row.steamId} className={row.you ? 'ladder__row--you' : undefined}>
                {/* Position within the FILTERED view, which is what the GDI
                    page numbers too -- filtering to one tier renumbers from 1.
                    The number sits in a badge tinted to match it; see
                    medalClass above and .ladder__badge in Rankings.css. */}
                <td className="ladder__pos">
                  <span className={`ladder__badge ${medalClass(index)}`}>{index + 1}</span>
                </td>
                <td className="ladder__name">
                  <PlayerLink steamId={row.steamId} persona={row.name} />
                  {row.you && <span className="ladder__you"> {t('match.you')}</span>}
                </td>
                <td className={`ladder__rank rank-tier--${tierClass(row.rank)}`}>{row.rank}</td>
                <td className="ladder__num ladder__rating">{row.rating}</td>
                {/* Won and lost in words (8 Oct 2026), not "13W / 10L". */}
                <td className="ladder__num ladder__record">
                  {t('prf.rank.wonLost').replace('{wins}', String(row.wins)).replace('{losses}', String(row.losses))}
                </td>
              </tr>
            ))}
          </tbody>
        </table>
      )}
    </Panel>
  );
}
