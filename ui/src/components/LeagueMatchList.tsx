// A team's League matches, with points or the reason for none.

import { useEffect, useState } from 'react';

import { Panel } from './Panel';
import { bridge } from '../bridge/bridge';
import { useTeamNav } from '../pages/teamNav';
import type { LeagueMatch, LeagueMatchReason, LeagueMatchesPage } from '../bridge/types';
import { useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import { DEFAULT_RULES, fillNode, ltr, type LeagueRules } from './leagueText';
import './TeamMatchList.css';
import './LeagueMatchList.css';

const LETTER_KEYS: Record<LeagueMatch['result'], MessageKey> = {
  win: 'tm.form.letterW',
  loss: 'tm.form.letterL',
  gave_up: 'tm.form.letterL',
  draw: 'tm.form.letterT',
};
const LETTER_CLASS: Record<LeagueMatch['result'], string> = { win: 'w', loss: 'l', gave_up: 'l', draw: 't' };
const RESULT_KEYS: Record<LeagueMatch['result'], MessageKey> = {
  win: 'lg.result.win',
  loss: 'lg.result.loss',
  gave_up: 'lg.result.gaveUp',
  draw: 'lg.result.draw',
};
const REASON_KEYS: Record<Exclude<LeagueMatchReason, ''>, MessageKey> = {
  unfinished: 'lg.reason.unfinished',
  same_team: 'lg.reason.sameTeam',
  same_five: 'lg.reason.sameFive',
  removed: 'lg.reason.removed',
  no_season: 'lg.reason.noSeason',
  late: 'lg.reason.late',
};

type Rules = LeagueRules;

function reasonText(t: (key: MessageKey) => string, reason: Exclude<LeagueMatchReason, ''>, rules: Rules): string {
  return t(REASON_KEYS[reason])
    .replace('{rounds}', String(rules.minRounds))
    .replace('{n}', String(rules.sameFivePerSeason));
}

/**
 * The new League's matches of one team this season (24 Dec 2026):
 * every saved match of the team's five, newest first, with the points it
 * gave or, in words, why it did not count. Above them the team's score and
 * the sum behind it, so a player can check it. Shows nothing in a season of
 * the old league, whose matches are in the list below it.
 */
export function LeagueMatchList({ teamId }: { teamId: string }) {
  const t = useT();
  const [data, setData] = useState<LeagueMatchesPage | null>(null);
  const [error, setError] = useState<string | null>(null);
  const { openTeam } = useTeamNav();

  useEffect(() => {
    let cancelled = false;
    const read = () => {
      bridge
        .invoke('team/league-matches', { teamId })
        .then((result) => {
          if (!cancelled) {
            setData(result);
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
  }, [teamId]);

  if (data && !data.league) return null;

  const counted = data?.counted ?? 0;
  const rules = data?.rules ?? DEFAULT_RULES;
  return (
    <Panel
      title={t('lg.title')}
      subtitle={
        data
          ? t('lg.subtitle').replace('{counted}', String(counted)).replace('{total}', String(data.total))
          : undefined
      }
    >
      {!data ? (
        <p className="row__meta">{error ?? t('lg.loading')}</p>
      ) : (
        <>
          {data.counting && (
            <p className="notice notice--neutral">{t('lg.counting').replace('{season}', data.seasonName)}</p>
          )}
          <div className="league-list__score">
            {/* No match counted yet: a dash, not the starting 2.00 that would sit above played teams. */}
            <span className="league-list__score-value">
              {fillNode(t('lg.score'), '{score}', ltr(counted > 0 && data.score ? data.score : '–'))}
            </span>
            {counted > 0 && data.scoreSum && (
              <span className="row__meta">{fillNode(t('lg.sum'), '{sum}', ltr(data.scoreSum))}</span>
            )}
            <span className="row__meta">
              {t(counted >= data.minMatches ? 'lg.enough' : 'lg.need')
                .replace('{min}', String(data.minMatches))
                .replace('{n}', String(counted))}
            </span>
          </div>
          {!data.pointsOn && <p className="notice notice--neutral">{t('lg.off')}</p>}
          {data.matches.length === 0 ? (
            <p className="row__meta">{t('lg.empty')}</p>
          ) : (
            <ul className="rows">
              {data.matches.map((match) => (
                <LeagueMatchRow
                  key={`${match.lobbyId}#${match.mapNumber}`}
                  match={match}
                  rules={rules}
                  onOpen={openTeam}
                />
              ))}
            </ul>
          )}
        </>
      )}
    </Panel>
  );
}

function LeagueMatchRow({
  match,
  rules,
  onOpen,
}: {
  match: LeagueMatch;
  rules: Rules;
  onOpen: (teamId: string) => void;
}) {
  const t = useT();
  const when = new Date((match.playedAt || match.formedAt) * 1000).toLocaleString(undefined, {
    day: 'numeric', month: 'short', hour: '2-digit', minute: '2-digit',
  });
  const opponent = match.opponentId ? (
    <button type="button" className="player-link" onClick={() => onOpen(match.opponentId)}>
      [{match.opponentTag}] {match.opponentName}
    </button>
  ) : (
    t(match.opponentFive ? 'lg.vsFive' : 'lg.vsMixed')
  );
  return (
    <li className={`row match-row${match.counted ? '' : ' league-row--not-counted'}`}>
      <span className={`match-row__result match-row__result--${LETTER_CLASS[match.result]}`} aria-hidden="true">
        {t(LETTER_KEYS[match.result])}
      </span>
      <div className="row__text">
        <span className="row__name">
          <span className="match-row__score">{ltr(`${match.roundsFor}–${match.roundsAgainst}`)}</span>
          {` ${t('tm.vs')} `}
          {opponent}
        </span>
        <span className="row__meta">
          {t(RESULT_KEYS[match.result])} · {match.map} · {when}
          {match.opponentId && ` · ${t(match.opponentFive ? 'lg.vsFive' : 'lg.vsMixed')}`}
        </span>
        {!match.counted && match.reason !== '' && REASON_KEYS[match.reason] && (
          <span className="row__meta league-row__reason">{reasonText(t, match.reason, rules)}</span>
        )}
      </div>
      <span className={`match-row__points${match.counted && match.points > 0 ? ' match-row__points--up' : ''}`}>
        {match.counted ? t('tm.pts').replace('{n}', `+${match.points}`) : t('lg.notCounted')}
      </span>
    </li>
  );
}
