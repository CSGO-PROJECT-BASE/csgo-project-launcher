import { useEffect, useMemo, useState } from 'react';

import { Panel } from './Panel';
import { Select } from './Select';
import { PlayerLink } from './PlayerLink';
import { TeamFormPips } from './TeamFormPips';
import { TeamHeatmap } from './TeamHeatmap';
import { TeamRadar } from './TeamRadar';
import { bridge } from '../bridge/bridge';
import type { TeamStats } from '../bridge/types';
import { useT } from '../i18n/i18n';
import './TeamStatsTab.css';

/**
 * The Stats tab of a team page: standing, form, the map radar, the
 * players' numbers and the activity heatmap, all for one season at a time.
 * Everything comes from one `team/stats` call so the numbers on the page
 * agree with each other; the season picker re-asks.
 */
export function TeamStatsTab({ teamId }: { teamId: string }) {
  const t = useT();
  const [seasonId, setSeasonId] = useState('');
  const [stats, setStats] = useState<TeamStats | null>(null);
  const [error, setError] = useState<string | null>(null);

  useEffect(() => {
    let cancelled = false;
    const read = () => {
      bridge
        .invoke('team/stats', seasonId ? { teamId, seasonId } : { teamId })
        .then((result) => {
          if (!cancelled) {
            setStats(result);
            setError(null);
          }
        })
        .catch((reason: unknown) => {
          if (!cancelled) setError(reason instanceof Error ? reason.message : String(reason));
        });
    };
    read();
    const stop = bridge.on('team.update', read);
    return () => {
      cancelled = true;
      stop();
    };
  }, [teamId, seasonId]);

  const seasonOptions = useMemo(
    () => (stats?.seasons ?? []).map((season) => ({
      value: season.seasonId,
      label: season.name,
      hint: season.status,
    })),
    [stats],
  );

  if (!stats) {
    return (
      <Panel title={t('tm.stats.title')}>
        <p className="row__meta">{error ?? t('tm.stats.loading')}</p>
      </Panel>
    );
  }

  const head = stats.header;
  const ranked = head.rank > 0;
  const winRate = head.matchesPlayed > 0 ? Math.round((head.wins / head.matchesPlayed) * 100) : 0;

  return (
    <>
      <Panel
        title={stats.season ? stats.season.name : t('tm.stats.noSeason')}
        subtitle={
          stats.season
            ? ranked
              ? t('tm.stats.ranked').replace('{rank}', String(head.rank)).replace('{total}', String(head.teamsRanked))
              : t('tm.stats.unranked').replace('{played}', String(head.matchesPlayed)).replace('{min}', String(head.minMatches))
            : t('tm.stats.noSeasonDetail')
        }
        actions={
          seasonOptions.length > 1 ? (
            <Select
              aria-label={t('tm.season')}
              value={seasonId || stats.season?.seasonId || ''}
              options={seasonOptions}
              onChange={setSeasonId}
              align="end"
            />
          ) : undefined
        }
      >
        <dl className="stat-grid">
          <div className="stat-grid__cell">
            <dt className="overline">{t('tm.col.points')}</dt>
            <dd>
              {head.points}
              {head.rawPoints !== head.points && <span className="row__meta"> ({t('tm.stats.raw').replace('{n}', String(head.rawPoints))})</span>}
            </dd>
          </div>
          <div className="stat-grid__cell">
            <dt className="overline">{t('tm.col.record')}</dt>
            <dd>{t('tm.record').replace('{w}', String(head.wins)).replace('{l}', String(head.losses))}</dd>
          </div>
          <div className="stat-grid__cell">
            <dt className="overline">{t('tm.stats.winRate')}</dt>
            <dd>{head.matchesPlayed > 0 ? `${winRate}%` : '—'}</dd>
          </div>
          <div className="stat-grid__cell">
            <dt className="overline">{t('tm.stats.roundDiff')}</dt>
            <dd>{head.roundDiff > 0 ? `+${head.roundDiff}` : head.roundDiff}</dd>
          </div>
          <div className="stat-grid__cell">
            <dt className="overline">{t('tm.col.matches')}</dt>
            <dd>{head.matchesPlayed}</dd>
          </div>
          <div className="stat-grid__cell stat-grid__cell--wide">
            <dt className="overline">{t('tm.col.form')}</dt>
            <dd><TeamFormPips matches={stats.form} summary /></dd>
          </div>
        </dl>
      </Panel>

      <div className="stat-columns">
        <Panel title={t('tm.stats.maps')} subtitle={t('tm.stats.mapsSub')}>
          <TeamRadar maps={stats.maps} />
        </Panel>
        <Panel title={t('tm.stats.when')} subtitle={t('tm.stats.whenSub')}>
          <TeamHeatmap stamps={stats.activity} days={stats.activityDays} />
        </Panel>
      </div>

      <Panel title={t('tm.stats.players')} subtitle={t('tm.stats.playersSub')}>
        {stats.players.length === 0 ? (
          <p className="row__meta">{t('tm.stats.noMatches')}</p>
        ) : (
          /* Wider columns and wrapping headings for this table only (8 Oct 2026):
             "207 / 160" and "Matches" were cut to "207 ..." and "MAT...", and two
             columns were both headed "K/D". The short headings keep a tooltip
             with the full words. */
          <table className="stat-table stat-table--wrap-heads">
            <thead>
              <tr>
                <th className="overline">{t('match.col.player')}</th>
                <th className="overline stat-table__num" title={t('tm.stats.col.eloTip')}>{t('tm.stats.col.elo')}</th>
                <th className="overline stat-table__num stat-table__num--wide">{t('tm.col.matches')}</th>
                <th className="overline stat-table__num stat-table__num--wide">{t('tm.stats.col.kd')}</th>
                <th className="overline stat-table__num" title={t('tm.stats.col.kdRatioTip')}>{t('tm.stats.col.kdRatio')}</th>
                <th className="overline stat-table__num" title={t('tm.stats.col.adrTip')}>{t('tm.stats.col.adr')}</th>
                <th className="overline stat-table__num" title={t('tm.stats.col.hsTip')}>{t('tm.stats.col.hs')}</th>
              </tr>
            </thead>
            <tbody>
              {stats.players.map((row) => (
                <tr key={row.steamId} className={row.current ? undefined : 'stat-table__row--former'}>
                  <td>
                    <PlayerLink steamId={row.steamId} persona={row.name} />
                    <span className="row__meta stat-table__role">
                      {row.role === 'former'
                        ? ` ${t('tm.stats.role.former')}`
                        : row.role === 'owner'
                          ? ` ${t('tm.stats.role.owner')}`
                          : row.role === 'manager'
                            ? ` ${t('tm.stats.role.manager')}`
                            : ''}
                    </span>
                  </td>
                  <td className="stat-table__num">{row.placing ? `${row.skillRating}*` : row.skillRating}</td>
                  <td className="stat-table__num stat-table__num--wide">{row.matches}</td>
                  <td className="stat-table__num stat-table__num--wide">{row.kills} / {row.deaths}</td>
                  <td className="stat-table__num">{row.deaths > 0 ? (row.kills / row.deaths).toFixed(2) : row.kills > 0 ? '∞' : '—'}</td>
                  <td className="stat-table__num">{row.rounds > 0 ? Math.round(row.damage / row.rounds) : '—'}</td>
                  <td className="stat-table__num">{row.kills > 0 ? `${Math.round((row.headshots / row.kills) * 100)}%` : '—'}</td>
                </tr>
              ))}
            </tbody>
          </table>
        )}
        {stats.players.some((row) => row.placing) && (
          <p className="row__meta stat-table__note">* {t('tm.stats.placingNote')}</p>
        )}
      </Panel>
    </>
  );
}
