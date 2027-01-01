// The Matches tab.

import { useEffect, useState } from 'react';

import { Button } from './Button';
import { Panel } from './Panel';
import { TeamMatchDetail } from './TeamMatchDetail';
import { bridge } from '../bridge/bridge';
import { useTeamNav } from '../pages/teamNav';
import type { TeamMatch, TeamMatchesPage } from '../bridge/types';
import { useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import './TeamMatchList.css';
import './TeamStatsTab.css';

const PAGE_SIZE = 20;

const LETTER_KEYS: Record<'W' | 'L' | 'T', MessageKey> = { W: 'tm.form.letterW', L: 'tm.form.letterL', T: 'tm.form.letterT' };

/**
 * The Matches tab: every scored team match, newest first, twenty a page.
 * A Major match is labelled as one, a challenge as one; a voided match is
 * struck through with the admin's reason, a farm-capped one says it earned
 * nothing. The opponent's name opens their team; the row itself opens the
 * match -- scoreline, both standings, both scoreboards -- underneath it.
 */
export function TeamMatchList({ teamId }: { teamId: string }) {
  const t = useT();
  const [page, setPage] = useState(1);
  const [open, setOpen] = useState<string | null>(null);
  const [data, setData] = useState<TeamMatchesPage | null>(null);
  const [error, setError] = useState<string | null>(null);
  const { openTeam } = useTeamNav();

  useEffect(() => {
    let cancelled = false;
    const read = () => {
      bridge
        .invoke('team/matches', { teamId, page, pageSize: PAGE_SIZE })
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
  }, [teamId, page]);

  const pages = data ? Math.max(1, Math.ceil(data.total / PAGE_SIZE)) : 1;

  return (
    <Panel
      title={t('tm.ml.title')}
      subtitle={data ? t('tm.ml.subtitle').replace('{n}', String(data.total)) : undefined}
      actions={
        pages > 1 ? (
          <div className="match-list__pager">
            <Button disabled={page <= 1} onClick={() => setPage((value) => value - 1)}>{t('tm.ml.newer')}</Button>
            <span className="row__meta">{page} / {pages}</span>
            <Button disabled={page >= pages} onClick={() => setPage((value) => value + 1)}>{t('tm.ml.older')}</Button>
          </div>
        ) : undefined
      }
    >
      {!data ? (
        <p className="row__meta">{error ?? t('tm.ml.loading')}</p>
      ) : data.matches.length === 0 ? (
        <p className="row__meta">{t('tm.ml.empty')}</p>
      ) : (
        <ul className="rows">
          {data.matches.map((match) => (
            <TeamMatchRow
              key={match.matchId}
              match={match}
              onOpen={openTeam}
              expanded={open === match.matchId}
              onToggle={() => setOpen((current) => (current === match.matchId ? null : match.matchId))}
            />
          ))}
        </ul>
      )}
    </Panel>
  );
}

/**
 * One match row. With `onToggle` the row is a button that opens the full
 * match (TeamMatchDetail) beneath it; without it, a plain row. Managed
 * from outside so a list opens one at a time; a standalone row (the
 * Overview's "Latest result") manages its own.
 */
export function TeamMatchRow({
  match,
  onOpen,
  expanded,
  onToggle,
}: {
  match: TeamMatch;
  onOpen?: (teamId: string) => void;
  expanded?: boolean;
  onToggle?: () => void;
}) {
  const t = useT();
  const [selfOpen, setSelfOpen] = useState(false);
  const isOpen = onToggle ? expanded === true : selfOpen;
  const toggle = onToggle ?? (() => setSelfOpen((value) => !value));
  const when = new Date(match.playedAt * 1000).toLocaleString(undefined, {
    day: 'numeric', month: 'short', hour: '2-digit', minute: '2-digit',
  });
  const delta = match.pointsDelta > 0 ? `+${match.pointsDelta}` : `${match.pointsDelta}`;
  return (
    <li className={`row match-row${match.voided ? ' match-row--voided' : ''}${isOpen ? ' match-row--open' : ''}`}>
      <button
        type="button"
        className="match-row__toggle"
        aria-expanded={isOpen}
        title={isOpen ? t('tm.ml.hideTitle') : t('tm.ml.openTitle')}
        onClick={toggle}
      >
        <span className={`match-row__result match-row__result--${match.result.toLowerCase()}`}>{t(LETTER_KEYS[match.result])}</span>
      </button>
      <div className="row__text">
        <span className="row__name">
          <span className="match-row__score">{match.roundsFor}–{match.roundsAgainst}</span>
          {` ${t('tm.vs')} `}
          {onOpen && !match.opponentId.startsWith('-') ? (
            <button type="button" className="player-link" onClick={() => onOpen(match.opponentId)}>
              [{match.opponentTag}] {match.opponentName}
            </button>
          ) : (
            <>[{match.opponentTag}] {match.opponentName}</>
          )}
          {match.source === 'major' && <span className="tag match-row__tag">{t('nav.major')}</span>}
          {match.source === 'challenge' && <span className="tag match-row__tag">{t('tm.challenge')}</span>}
        </span>
        <span className="row__meta">
          {match.map} · {when}
          {match.voided
            ? ` · ${t('tm.form.flagVoided')}${match.voidReason ? `: ${match.voidReason}` : ''}`
            : match.farmed
              ? ` · ${t('tm.form.flagFarmed')}`
              : ''}
        </span>
      </div>
      <span className={`match-row__points${match.pointsDelta > 0 ? ' match-row__points--up' : match.pointsDelta < 0 ? ' match-row__points--down' : ''}`}>
        {t('tm.pts').replace('{n}', match.voided || match.farmed ? '0' : delta)}
      </span>
      <button type="button" className="match-row__open" onClick={toggle} aria-expanded={isOpen}>
        {isOpen ? t('tm.ml.hide') : t('tm.ml.details')}
      </button>
      {isOpen && (
        <div className="match-row__detail">
          <TeamMatchDetail matchId={match.matchId} />
        </div>
      )}
    </li>
  );
}
