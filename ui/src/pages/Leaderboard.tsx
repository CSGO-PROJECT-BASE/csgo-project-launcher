// The team leaderboard.

import { useEffect, useMemo, useState } from 'react';

import { Panel } from '../components/Panel';
import { Select } from '../components/Select';
import { TeamFormPips } from '../components/TeamFormPips';
import { TeamLogo } from '../components/TeamLogo';
import { TeamRewardsTable } from '../components/TeamRewardsTable';
import { TeamSeasonBanner } from '../components/TeamSeasonBanner';
import { ltr, scoreRuleText } from '../components/leagueText';
import { bridge } from '../bridge/bridge';
import { useTeamHome } from '../bridge/useBridge';
import { useTeamNav } from './teamNav';
import type { BridgeStatus, TeamLeaderboard, TeamLeaderboardRow, TeamRewards } from '../bridge/types';
import type { MoneyFormat } from '../money';
import { useT } from '../i18n/i18n';
import './Rankings.css';
import './Leaderboard.css';

interface LeaderboardProps {
  status: BridgeStatus;
}

type BoardTab = 'standings' | 'rewards';

const USD: MoneyFormat = { code: 'USD', symbol: '$', rateFromUsd: 1, decimals: 2 };

/**
 * The team leaderboard: every team's season points, ranked from the day
 * the team is made (8 Oct 2026: the placement split is gone -- a team
 * below the match minimum is still ranked, it is just not PAID at season
 * end, which the row says). The order is the host's (points, wins, round
 * difference, fewer matches, older team) so this page, the Team page's
 * standing and the Major seeding all agree on who is eighth. The Rewards
 * tab is what each placement pays, as set under Admin -> Major.
 */
export function Leaderboard({ status }: LeaderboardProps) {
  const t = useT();
  const [tab, setTab] = useState<BoardTab>('standings');
  const [seasonId, setSeasonId] = useState('');
  const [board, setBoard] = useState<TeamLeaderboard | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [rewards, setRewards] = useState<TeamRewards | null>(null);
  const [rewardsError, setRewardsError] = useState<string | null>(null);
  const { home } = useTeamHome(status);
  const { openTeam } = useTeamNav();
  const myTeamId = home?.team?.teamId ?? '';

  useEffect(() => {
    if (status !== 'ready') return;
    let cancelled = false;
    const read = () => {
      bridge
        .invoke('team/leaderboard', seasonId ? { seasonId } : {})
        .then((result) => {
          if (!cancelled) {
            setBoard(result);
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
  }, [status, seasonId]);

  useEffect(() => {
    if (status !== 'ready' || tab !== 'rewards') return;
    let cancelled = false;
    const read = () => {
      bridge
        .invoke('team/rewards')
        .then((result) => {
          if (!cancelled) {
            setRewards(result);
            setRewardsError(null);
          }
        })
        .catch((reason: unknown) => {
          if (!cancelled) setRewardsError(reason instanceof Error ? reason.message : String(reason));
        });
    };
    read();
    const stop = bridge.on('team.update', read);
    return () => {
      cancelled = true;
      stop();
    };
  }, [status, tab]);

  const seasonOptions = useMemo(
    () => (board?.seasons ?? []).map((season) => ({ value: season.seasonId, label: season.name, hint: season.status })),
    [board],
  );

  const myRow = useMemo(
    () => (myTeamId && board ? board.ranked.find((row) => row.teamId === myTeamId) ?? null : null),
    [board, myTeamId],
  );

  // 29 Nov 2026: a team only wears gold, silver or bronze once it has played
  // a match. Teams with no matches still sat 2nd and 3rd with medals, which
  // read as if they had earned them.
  const medalClass = (index: number, played: number) =>
    played <= 0
      ? 'ladder__pos--field'
      : index === 0
        ? 'ladder__pos--gold'
        : index === 1
          ? 'ladder__pos--silver'
          : index === 2
            ? 'ladder__pos--bronze'
            : 'ladder__pos--field';

  // One team in the list.
  const renderRow = (row: TeamLeaderboardRow, index: number) => (
    <tr key={row.teamId} className={row.teamId === myTeamId ? 'ladder__row--you' : undefined}>
      <td className="ladder__pos">
        <span className={`ladder__badge ${medalClass(index, row.matchesPlayed)}`}>{row.rank}</span>
      </td>
      <td className="ladder__name">
        <button type="button" className="board__team" onClick={() => openTeam(row.teamId)}>
          <TeamLogo logo={row.logo64} name={row.name} tag={row.tag} size="sm" />
          <span className="board__team-text">
            {/* The name ends in "..." when long, and "(You)" and the disbanded
                tag sit beside it so they are never the part that gets cut: it
                read "Northern Reapers (You" (8 Oct 2026). */}
            <span className="board__team-name">
              <span className="board__team-label" title={row.name}>{row.name}</span>
              {row.teamId === myTeamId && <span className="ladder__you board__you">{t('match.you')}</span>}
              {row.disbanded && <span className="tag tag--banned board__disbanded">{t('tm.disbanded')}</span>}
            </span>
            <span className="row__meta board__team-meta">
              [{row.tag}] · {t('tm.board.playersCount').replace('{n}', String(row.memberCount))}
            </span>
          </span>
        </button>
      </td>
      {/* A new league season ranks by score, with the sum under it so a
          player can check it (24 Dec 2026). */}
      {board?.league && row.score ? (
        // A team with no counted match shows a dash: its starting 2.00 would
        // otherwise sit above a played team's 1.57 while ranked below it.
        <td className="ladder__num ladder__rating" title={t('lg.pointsTitle').replace('{n}', String(row.points))}>
          {row.matchesPlayed > 0 ? ltr(row.score) : '–'}
          {row.matchesPlayed > 0 && row.scoreSum && (
            <span className="row__meta board__sum">{ltr(row.scoreSum)}</span>
          )}
        </td>
      ) : (
        <td className="ladder__num ladder__rating" title={row.rawPoints !== row.points ? t('tm.board.beforeFloor').replace('{n}', String(row.rawPoints)) : undefined}>
          {row.points}
        </td>
      )}
      <td className="ladder__num ladder__record">
        {t('tm.record').replace('{w}', String(row.wins)).replace('{l}', String(row.losses))}
      </td>
      <td className="ladder__num board__diff">{row.roundDiff > 0 ? `+${row.roundDiff}` : row.roundDiff}</td>
      <td className="board__form"><TeamFormPips form={row.form} /></td>
    </tr>
  );

  const header = (
    <thead>
      <tr>
        <th className="overline ladder__pos">#</th>
        <th className="overline">{t('tm.col.team')}</th>
        <th className="overline ladder__num" title={board?.league ? scoreRuleText(t, board.rules) : undefined}>
          {t(board?.league ? 'lg.col.score' : 'tm.col.points')}
        </th>
        <th className="overline ladder__num">{t('tm.col.record')}</th>
        <th className="overline ladder__num board__diff" title={t('tm.col.roundDiffLong')}>{t('tm.stats.roundDiff')}</th>
        <th className="overline">{t('tm.col.form')}</th>
      </tr>
    </thead>
  );

  return (
    <>
      <TeamSeasonBanner status={status} />
      {/* Upcoming set-time league matches were here until 24 Dec 2026 (old League). */}
      <Panel
        title={board?.season ? t('tm.board.titleSeason').replace('{season}', board.season.name) : t('tm.board.title')}
        subtitle={
          board
            ? t('tm.board.subtitleAll')
                .replace('{teams}', String(board.ranked.length))
                .replace('{searching}', String(board.teamsSearching))
            : undefined
        }
        actions={
          seasonOptions.length > 1 ? (
            <Select
              aria-label={t('tm.season')}
              value={seasonId || board?.season?.seasonId || ''}
              options={seasonOptions}
              onChange={setSeasonId}
              align="end"
            />
          ) : undefined
        }
      >
        <nav className="tabs board__tabs" aria-label={t('tm.board.title')}>
          {(['standings', 'rewards'] as const).map((id) => (
            <button
              key={id}
              type="button"
              className={`tab${tab === id ? ' tab--current' : ''}`}
              aria-current={tab === id ? 'page' : undefined}
              onClick={() => setTab(id)}
            >
              {t(id === 'standings' ? 'tm.tab.standings' : 'tm.tab.rewards')}
            </button>
          ))}
        </nav>
        {tab === 'rewards' ? (
          <>
            {/* Your own team's progress to the minimum lives here, not on
                every row of the standings (8 Oct 2026). */}
            {myRow && board && (
              <p className={`row__meta board__mine${myRow.rewardEligible ? '' : ' board__need'}`}>
                {myRow.rewardEligible
                  ? t('tm.rw.mineEligible').replace('{team}', myRow.name)
                  : t('tm.rw.mineNeed')
                      .replace('{team}', myRow.name)
                      .replace('{played}', String(myRow.matchesPlayed))
                      .replace('{min}', String(board.minMatches))}
              </p>
            )}
            <TeamRewardsTable
              kind="league"
              tiers={rewards ? rewards.league : null}
              money={rewards?.money ?? board?.money ?? USD}
              minMatches={rewards?.minMatches ?? board?.minMatches ?? 0}
              error={rewardsError}
            />
          </>
        ) : !board ? (
          <p className="row__meta">{error ?? t('tm.board.loading')}</p>
        ) : !board.season ? (
          <div className="empty-state">
            <p className="overline empty-state__title">{t('tm.board.noSeasonTitle')}</p>
            <p className="empty-state__detail">{t('tm.board.noSeasonDetail')}</p>
          </div>
        ) : board.ranked.length === 0 ? (
          <div className="empty-state">
            <p className="overline empty-state__title">{t('tm.board.emptyTitle')}</p>
            <p className="empty-state__detail">
              {t('tm.board.emptyDetail')}
            </p>
          </div>
        ) : (
          <>
            <table className="ladder board__table">
              {header}
              <tbody>{board.ranked.map((row, index) => renderRow(row, index))}</tbody>
            </table>
            {board.league ? (
              <p className="row__meta board__note">{scoreRuleText(t, board.rules)}</p>
            ) : board.pointsFloor && (
              <p className="row__meta board__note">{t('tm.board.floorNote')}</p>
            )}
          </>
        )}
      </Panel>
    </>
  );
}
