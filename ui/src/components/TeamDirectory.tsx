// Finding a team and asking to join.

import { useEffect, useState } from 'react';

import { Button } from './Button';
import { TeamLogo } from './TeamLogo';
import { bridge } from '../bridge/bridge';
import { useTeamNav } from '../pages/teamNav';
import type { TeamJoinRequest, TeamSummary } from '../bridge/types';
import { useT } from '../i18n/i18n';
import './TeamDirectory.css';

interface TeamDirectoryProps {
  /** The viewer's own pending requests, so a row can say "requested" and withdraw. */
  myRequests: TeamJoinRequest[];
  /** False when the viewer cannot ask anyone right now (cooldown, on a team); the reason goes in `blockedReason`. */
  canRequest: boolean;
  blockedReason?: string;
  onNotice: (text: string, tone: 'positive' | 'warning' | 'neutral') => void;
}

/**
 * Teams to ask: search by name or tag, open a team's page, or request to
 * join straight from the row. The host applies the real rules (one pending
 * request per team, five in total, full rosters, cooldowns); this only
 * reflects the ones it already knows about.
 */
export function TeamDirectory({ myRequests, canRequest, blockedReason, onNotice }: TeamDirectoryProps) {
  const t = useT();
  const { openTeam } = useTeamNav();
  const [query, setQuery] = useState('');
  const [teams, setTeams] = useState<TeamSummary[]>([]);
  const [maxMembers, setMaxMembers] = useState(8);
  const [loading, setLoading] = useState(false);
  const [busy, setBusy] = useState<ReadonlySet<string>>(new Set());
  const [nonce, setNonce] = useState(0);

  useEffect(() => {
    let cancelled = false;
    const timer = window.setTimeout(() => {
      setLoading(true);
      bridge
        .invoke('team/list', { q: query.trim() })
        .then((result) => {
          if (cancelled) return;
          setTeams(result.teams);
          setMaxMembers(result.maxMembers);
        })
        .catch(() => {
          if (!cancelled) setTeams([]);
        })
        .finally(() => {
          if (!cancelled) setLoading(false);
        });
    }, query ? 300 : 0);
    const stop = bridge.on('team.update', () => setNonce((value) => value + 1));
    return () => {
      cancelled = true;
      window.clearTimeout(timer);
      stop();
    };
  }, [query, nonce]);

  const mark = (id: string, on: boolean) =>
    setBusy((previous) => {
      const next = new Set(previous);
      if (on) next.add(id);
      else next.delete(id);
      return next;
    });

  const request = (team: TeamSummary) => {
    mark(team.teamId, true);
    bridge
      .invoke('team/request-create', { teamId: team.teamId })
      .then((result) => onNotice(result.message, 'positive'))
      .catch((reason: unknown) => onNotice(reason instanceof Error ? reason.message : String(reason), 'warning'))
      .finally(() => mark(team.teamId, false));
  };

  const withdraw = (requestId: string, teamId: string) => {
    mark(teamId, true);
    bridge
      .invoke('team/request-cancel', { requestId })
      .then((result) => onNotice(result.message, 'positive'))
      .catch((reason: unknown) => onNotice(reason instanceof Error ? reason.message : String(reason), 'warning'))
      .finally(() => mark(teamId, false));
  };

  return (
    <div className="directory">
      <input
        className="field directory__search"
        value={query}
        placeholder={t('tm.dir.search')}
        onChange={(event) => setQuery(event.target.value)}
      />
      {blockedReason && <p className="notice notice--neutral directory__blocked">{blockedReason}</p>}
      {loading && teams.length === 0 && <p className="row__meta">{t('tm.dir.loading')}</p>}
      {!loading && teams.length === 0 && (
        <p className="row__meta">{query ? t('tm.dir.noMatch') : t('tm.dir.empty')}</p>
      )}
      <ul className="rows directory__rows">
        {teams.map((team) => {
          const pending = myRequests.find((entry) => entry.teamId === team.teamId);
          const full = team.memberCount >= maxMembers;
          return (
            <li key={team.teamId} className="row directory__row">
              <TeamLogo logo={team.logo64} name={team.name} tag={team.tag} size="md" />
              <div className="row__text">
                <button type="button" className="player-link row__name directory__name" onClick={() => openTeam(team.teamId)}>
                  {team.name} <span className="directory__tag">[{team.tag}]</span>
                </button>
                <span className="row__meta">
                  {t('tm.dir.members').replace('{n}', String(team.memberCount)).replace('{max}', String(maxMembers))}
                  {full ? ` · ${t('tm.dir.full')}` : ''}
                  {pending ? ` · ${t('tm.dir.requestSent')}` : ''}
                </span>
              </div>
              <div className="row__actions">
                <Button onClick={() => openTeam(team.teamId)}>{t('common.view')}</Button>
                {pending ? (
                  <Button disabled={busy.has(team.teamId)} onClick={() => withdraw(pending.requestId, team.teamId)}>
                    {t('tm.withdraw')}
                  </Button>
                ) : (
                  <Button
                    variant="primary"
                    disabled={!canRequest || full || busy.has(team.teamId)}
                    title={!canRequest ? blockedReason : full ? t('tm.dir.rosterFull') : undefined}
                    onClick={() => request(team)}
                  >
                    {t('tm.dir.request')}
                  </Button>
                )}
              </div>
            </li>
          );
        })}
      </ul>
    </div>
  );
}
