import { useEffect, useState } from 'react';

import { PlayerLink } from './PlayerLink';
import { TeamLogo } from './TeamLogo';
import { bridge } from '../bridge/bridge';
import { useTeamNav } from '../pages/teamNav';
import type { TeamMatchDetail as TeamMatchDetailView, TeamMatchPlayerLine, TeamMatchSide } from '../bridge/types';
import { useT } from '../i18n/i18n';
import './TeamMatchDetail.css';

/**
 * One League match, opened from a row of the match history: the
 * scoreline with both teams and what each earned, each team's standing in
 * that season (rank, points, record -- as the table reads now), and the
 * full scoreboard of both fives with K / D / HS% / ADR and the Elo change
 * the map gave every player. The viewer's team is drawn first.
 */
export function TeamMatchDetail({ matchId }: { matchId: string }) {
  const t = useT();
  const [view, setView] = useState<TeamMatchDetailView | null>(null);
  const [error, setError] = useState<string | null>(null);
  const { openTeam } = useTeamNav();

  useEffect(() => {
    let cancelled = false;
    const read = () => {
      bridge
        .invoke('team/match', { matchId })
        .then((result) => {
          if (!cancelled) {
            setView(result);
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
  }, [matchId]);

  if (!view) {
    return <div className="match-detail"><p className="row__meta">{error ?? t('tm.md.loading')}</p></div>;
  }

  const { match } = view;
  const sides = [...view.teams].sort((a, b) => Number(b.mine) - Number(a.mine));
  const when = new Date(match.playedAt * 1000).toLocaleString(undefined, {
    weekday: 'short', day: 'numeric', month: 'short', year: 'numeric', hour: '2-digit', minute: '2-digit',
  });

  return (
    <div className="match-detail">
      <div className="match-detail__scoreline">
        {sides.map((side, index) => (
          <div key={side.teamId} className={`match-detail__side${side.winner ? ' match-detail__side--winner' : ''}${index === 1 ? ' match-detail__side--right' : ''}`}>
            <button type="button" className="match-detail__team" onClick={() => openTeam(side.teamId)}>
              <TeamLogo logo={side.logo64} name={side.name} tag={side.tag} size="md" />
              <span className="match-detail__team-text">
                <span className="match-detail__team-name">[{side.tag}] {side.name}</span>
                <span className="row__meta">
                  {side.standing.rank > 0
                    ? t('tm.md.standingRanked')
                        .replace('{rank}', String(side.standing.rank))
                        .replace('{total}', String(side.standing.teamsRanked))
                        .replace('{points}', String(side.standing.points))
                        .replace('{w}', String(side.standing.wins))
                        .replace('{l}', String(side.standing.losses))
                    : t('tm.md.standingUnranked')
                        .replace('{played}', String(side.standing.matchesPlayed))
                        .replace('{min}', String(side.standing.minMatches))
                        .replace('{w}', String(side.standing.wins))
                        .replace('{l}', String(side.standing.losses))}
                </span>
              </span>
            </button>
            <span className={`match-detail__delta${side.pointsDelta > 0 ? ' match-detail__delta--up' : side.pointsDelta < 0 ? ' match-detail__delta--down' : ''}`}>
              {t('tm.pts').replace('{n}', side.pointsDelta > 0 ? `+${side.pointsDelta}` : String(side.pointsDelta))}
            </span>
          </div>
        ))}
        <div className="match-detail__score">
          <span className={sides[0]?.winner ? 'match-detail__score--win' : ''}>{sides[0]?.rounds ?? 0}</span>
          <span className="match-detail__score-sep">:</span>
          <span className={sides[1]?.winner ? 'match-detail__score--win' : ''}>{sides[1]?.rounds ?? 0}</span>
        </div>
      </div>
      <p className="row__meta match-detail__meta">
        {match.map} · {when}
        {` · ${view.season ? view.season.name : t('tm.md.noSeason')}`}
        {match.source === 'major' ? ` · ${t('nav.major')}` : match.source === 'challenge' ? ` · ${t('tm.challenge')}` : ''}
        {match.voided
          ? ` · ${t('tm.md.voided')}${match.voidReason ? `: ${match.voidReason}` : ''}`
          : match.farmed
            ? ` · ${t('tm.form.flagFarmed')}`
            : ''}
      </p>

      {sides.map((side) => (
        <Scoreboard key={side.teamId} side={side} />
      ))}
    </div>
  );
}

// The scoreboard of one side.
function Scoreboard({ side }: { side: TeamMatchSide }) {
  const t = useT();
  const rows = [...side.players].sort((a, b) => b.kills - a.kills || a.deaths - b.deaths);
  return (
    <div className="match-detail__board">
      <p className="overline match-detail__board-title">
        [{side.tag}] {side.name}
        <span className="match-detail__board-totals">
          {t('tm.md.totals')
            .replace('{k}', String(side.totals.kills))
            .replace('{d}', String(side.totals.deaths))
            .replace('{dmg}', String(side.totals.damage))}
        </span>
      </p>
      {rows.length === 0 ? (
        <p className="row__meta">{t('tm.md.noLines')}</p>
      ) : (
        <table className="stat-table">
          <thead>
            <tr>
              <th className="overline">{t('match.col.player')}</th>
              <th className="overline stat-table__num">K</th>
              <th className="overline stat-table__num">D</th>
              <th className="overline stat-table__num">K/D</th>
              <th className="overline stat-table__num">HS%</th>
              <th className="overline stat-table__num">ADR</th>
              <th className="overline stat-table__num stat-table__num--wide">Elo</th>
            </tr>
          </thead>
          <tbody>
            {rows.map((line) => <ScoreboardRow key={line.steamId} line={line} />)}
          </tbody>
        </table>
      )}
    </div>
  );
}

// One player on the scoreboard.
function ScoreboardRow({ line }: { line: TeamMatchPlayerLine }) {
  const t = useT();
  return (
    <tr className={line.disconnected ? 'stat-table__row--former' : undefined}>
      <td>
        <PlayerLink steamId={line.steamId} persona={line.name || line.steamId} />
        {line.disconnected && <span className="row__meta"> · {t('tm.md.left')}</span>}
      </td>
      <td className="stat-table__num">{line.kills}</td>
      <td className="stat-table__num">{line.deaths}</td>
      <td className="stat-table__num">{line.deaths > 0 ? (line.kills / line.deaths).toFixed(2) : line.kills > 0 ? '∞' : '—'}</td>
      <td className="stat-table__num">{line.kills > 0 ? `${Math.round((line.headshots / line.kills) * 100)}%` : '—'}</td>
      <td className="stat-table__num">{line.rounds > 0 ? Math.round(line.damage / line.rounds) : '—'}</td>
      <td className="stat-table__num stat-table__num--wide">
        {!line.eloKnown ? (
          '—'
        ) : (
          <span title={
            line.placement
              ? t('tm.md.eloPlacement').replace('{before}', String(line.eloBefore)).replace('{after}', String(line.eloAfter))
              : `${line.eloBefore} → ${line.eloAfter}`
          }>
            <span className={line.eloDelta > 0 ? 'match-detail__delta--up' : line.eloDelta < 0 ? 'match-detail__delta--down' : ''}>
              {line.eloDelta > 0 ? `+${line.eloDelta}` : line.eloDelta}
            </span>
            {line.placement && '*'}
          </span>
        )}
      </td>
    </tr>
  );
}
