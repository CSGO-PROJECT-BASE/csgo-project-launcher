// Recent play against the community.

import { useEffect, useState } from 'react';

import { MetricRows } from './MatchAnalysis';
import { Panel } from './Panel';
import { bridge } from '../bridge/bridge';
import {
  AIM_METRICS,
  ALL_METRICS,
  DUEL_METRICS,
  OVERALL_METRICS,
  UTILITY_METRICS,
  communityAverages,
  standing,
} from '../analysis';
import type { MetricDef, PlayerAnalysisResult } from '../analysis';
import type { StatsMode } from '../bridge/types';
import { STATS_MODES, storedStatsMode } from '../statsMode';
import { StatsModeSwitch } from './StatsModeSwitch';
import { mapTitle } from '../radar';
import { useT } from '../i18n/i18n';
import './MatchAnalysis.css';
import './PlayAnalysis.css';

/**
 * A player's recent play, from the analysis of their last maps (up to 20),
 * next to the community's average over the last 30 days: what they do better
 * than most, what to work on, and every figure in full. Shown on the profile
 * once at least one analysed map exists; nothing at all before that.
 *
 * 14 Nov 2026: 5v5 and Wingman are kept apart, as on the Stats page. The
 * profile page passes the mode its own switch is on; this panel then shows
 * that mode only (and nothing when that mode has no analysed maps). Without
 * one it has its own switch, starting with the mode last picked when it has
 * maps, otherwise whichever does.
 */

function hasMaps(result: PlayerAnalysisResult | null | undefined): result is PlayerAnalysisResult {
  return Boolean(result?.ok && result.maps && result.you);
}

type Group = 'overall' | 'aim' | 'utility' | 'duels';
const GROUPS: Array<{ id: Group; metrics: MetricDef[] }> = [
  { id: 'overall', metrics: OVERALL_METRICS },
  { id: 'aim', metrics: AIM_METRICS },
  { id: 'utility', metrics: UTILITY_METRICS },
  { id: 'duels', metrics: DUEL_METRICS },
];

// How you played lately against everybody else.
export function PlayAnalysis({ steamId, mode: givenMode }: { steamId: string; mode?: StatsMode }) {
  const t = useT();
  const [results, setResults] = useState<Partial<Record<StatsMode, PlayerAnalysisResult>>>({});
  const [picked, setPicked] = useState<StatsMode>(storedStatsMode);
  const [group, setGroup] = useState<Group>('overall');

  useEffect(() => {
    let cancelled = false;
    setResults({});
    if (!steamId) return;
    for (const mode of STATS_MODES) {
      bridge
        .invoke('profile/analysis', { steamId, mode })
        .then((answer) => {
          // A host older than the switch sends every map together, which
          // belongs under neither name: left out.
          if (cancelled || answer.mode !== mode) return;
          setResults((now) => ({ ...now, [mode]: answer }));
        })
        .catch(() => {
          /* Nothing for this mode. */
        });
    }
    return () => {
      cancelled = true;
    };
  }, [steamId]);

  const mode: StatsMode =
    givenMode ?? (hasMaps(results[picked]) ? picked : (STATS_MODES.find((id) => hasMaps(results[id])) ?? picked));
  const result = results[mode];
  if (!hasMaps(result) || !result.you) {
    return null;
  }
  const you = result.you;
  const community = communityAverages(result.community);
  const deciles = result.community?.deciles;
  const byMap = result.byMap ?? [];
  // Rating and round swing are the sum of everything else, so they are left
  // out of "what to work on": telling somebody to have a higher rating is
  // not advice.
  const ranked = ALL_METRICS.filter((metric) => metric.key !== 'rating' && metric.key !== 'swing' && metric.key !== 'kast')
    .map((metric) => ({ metric, lead: standing(metric, you[metric.key], community[metric.key]) }))
    .filter((entry): entry is { metric: MetricDef; lead: number } => entry.lead !== null)
    .sort((a, b) => b.lead - a.lead);
  const strengths = ranked.filter((entry) => entry.lead > 0.05).slice(0, 3);
  const focus = ranked
    .filter((entry) => entry.lead < -0.05)
    .slice(-3)
    .reverse();
  const recent = [...(result.recent ?? [])].reverse();
  const active = GROUPS.find((entry) => entry.id === group) ?? GROUPS[0]!;
  const share = (lead: number) => `${Math.round(Math.min(Math.abs(lead), 9.99) * 100)}%`;

  return (
    <Panel
      title={t('an.play.title')}
      subtitle={`${t(mode === 'wingman' ? 'st.mode.wingman' : 'st.mode.5v5')} · ${t('an.play.subtitle').replace('{n}', String(result.maps))}`}
      actions={
        givenMode ? undefined : (
          <StatsModeSwitch value={mode} onChange={setPicked} available={(id) => hasMaps(results[id])} />
        )
      }
    >
      <div className="panalysis">
        {(community.maps ?? 0) >= 50 && (strengths.length > 0 || focus.length > 0) && (
          <div className="panalysis__calls">
            {strengths.length > 0 && (
              <div className="panalysis__call">
                <p className="overline">{t('an.play.strengths')}</p>
                {strengths.map(({ metric, lead }) => (
                  <p key={metric.key} className="panalysis__line">
                    <span>{t(metric.label)}</span>
                    <span className="mdetail__up">{t('an.play.better').replace('{n}', share(lead))}</span>
                  </p>
                ))}
              </div>
            )}
            {focus.length > 0 && (
              <div className="panalysis__call">
                <p className="overline">{t('an.play.focus')}</p>
                {focus.map(({ metric, lead }) => (
                  <p key={metric.key} className="panalysis__line">
                    <span>{t(metric.label)}</span>
                    <span className="mdetail__down">{t('an.play.worse').replace('{n}', share(lead))}</span>
                  </p>
                ))}
              </div>
            )}
          </div>
        )}

        {recent.length > 1 && (
          <div className="panalysis__trend" role="img" aria-label={t('an.play.trend')}>
            {recent.map((map) => {
              const rating = map.rating ?? 0;
              return (
                <span
                  key={map.matchId}
                  className={`panalysis__bar ${map.won ? 'panalysis__bar--won' : 'panalysis__bar--lost'}`}
                  style={{ height: `${Math.max(4, Math.min(rating / 2, 1) * 48)}px` }}
                  title={`${map.map} · ${rating.toFixed(2)} · ${map.kills}–${map.deaths}`}
                />
              );
            })}
          </div>
        )}

        <div className="manalysis__tabs" role="tablist">
          {GROUPS.map((entry) => (
            <button
              key={entry.id}
              type="button"
              role="tab"
              aria-selected={group === entry.id}
              className={`manalysis__tab${group === entry.id ? ' manalysis__tab--on' : ''}`}
              onClick={() => setGroup(entry.id)}
            >
              {t(entry.id === 'overall' ? 'an.tab.overview' : entry.id === 'aim' ? 'an.tab.aim' : entry.id === 'utility' ? 'an.tab.utility' : 'an.tab.duels')}
            </button>
          ))}
        </div>
        <MetricRows metrics={active.metrics} values={you} compare={community} deciles={deciles} />

        {byMap.length > 0 && (
          <div className="manalysis__block">
            <p className="overline">{t('an.play.maps')}</p>
            <div className="mdetail__scroll">
              <table className="stat-table manalysis__table">
                <thead>
                  <tr>
                    <th className="overline">{t('an.play.map')}</th>
                    <th className="overline stat-table__num">{t('an.play.played')}</th>
                    <th className="overline stat-table__num">{t('an.play.won')}</th>
                    <th className="overline stat-table__num">{t('an.m.rating')}</th>
                    <th className="overline stat-table__num">ADR</th>
                    <th className="overline stat-table__num">T</th>
                    <th className="overline stat-table__num">CT</th>
                  </tr>
                </thead>
                <tbody>
                  {byMap.map((line) => (
                    <tr key={line.map}>
                      <td className="panalysis__map">{mapTitle(line.map)}</td>
                      <td className="stat-table__num">{line.played}</td>
                      <td className="stat-table__num">{line.played > 0 ? `${Math.round((line.won * 100) / line.played)}%` : '—'}</td>
                      <td className="stat-table__num">{line.rating !== undefined ? line.rating.toFixed(2) : '—'}</td>
                      <td className="stat-table__num">{line.adr !== undefined ? Math.round(line.adr) : '—'}</td>
                      <td className="stat-table__num">{line.tRating !== undefined ? line.tRating.toFixed(2) : '—'}</td>
                      <td className="stat-table__num">{line.ctRating !== undefined ? line.ctRating.toFixed(2) : '—'}</td>
                    </tr>
                  ))}
                </tbody>
              </table>
            </div>
          </div>
        )}
      </div>
    </Panel>
  );
}
