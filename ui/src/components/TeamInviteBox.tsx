// Inviting a player to the team.

import { useEffect, useState } from 'react';

import { Avatar } from './Avatar';
import { Button } from './Button';
import { PlayerLink } from './PlayerLink';
import { bridge } from '../bridge/bridge';
import type { PlayerSearchResult, TeamInvite } from '../bridge/types';
import { useT } from '../i18n/i18n';
import './TeamInviteBox.css';

interface TeamInviteBoxProps {
  /** Invites this team has open, so a searched player already invited says so. */
  invites: TeamInvite[];
  full: boolean;
  locked: boolean;
  onNotice: (text: string, tone: 'positive' | 'warning' | 'neutral') => void;
}

/**
 * The manager's invite box: type a name, pick a player, Invite. Players
 * already on a team are shown but not invitable, and an open invite is
 * withdrawable from the same row -- the two states a manager most needs to
 * see side by side.
 */
export function TeamInviteBox({ invites, full, locked, onNotice }: TeamInviteBoxProps) {
  const t = useT();
  const [query, setQuery] = useState('');
  const [results, setResults] = useState<PlayerSearchResult['players']>([]);
  const [searching, setSearching] = useState(false);
  const [busy, setBusy] = useState<ReadonlySet<string>>(new Set());

  useEffect(() => {
    const trimmed = query.trim();
    if (trimmed.length < 2) {
      setResults([]);
      return;
    }
    let cancelled = false;
    const timer = window.setTimeout(() => {
      setSearching(true);
      bridge
        .invoke('team/player-search', { q: trimmed })
        .then((result) => {
          if (!cancelled) setResults(result.players);
        })
        .catch(() => {
          if (!cancelled) setResults([]);
        })
        .finally(() => {
          if (!cancelled) setSearching(false);
        });
    }, 300);
    return () => {
      cancelled = true;
      window.clearTimeout(timer);
    };
  }, [query]);

  const mark = (id: string, on: boolean) =>
    setBusy((previous) => {
      const next = new Set(previous);
      if (on) next.add(id);
      else next.delete(id);
      return next;
    });

  const invite = (steamId: string) => {
    mark(steamId, true);
    bridge
      .invoke('team/invite-create', { steamId })
      .then((result) => onNotice(result.message, 'positive'))
      .catch((reason: unknown) => onNotice(reason instanceof Error ? reason.message : String(reason), 'warning'))
      .finally(() => mark(steamId, false));
  };

  const withdraw = (inviteId: string) => {
    mark(inviteId, true);
    bridge
      .invoke('team/invite-cancel', { inviteId })
      .then((result) => onNotice(result.message, 'positive'))
      .catch((reason: unknown) => onNotice(reason instanceof Error ? reason.message : String(reason), 'warning'))
      .finally(() => mark(inviteId, false));
  };

  const inviteFor = (steamId: string) => invites.find((entry) => entry.steamId === steamId);

  return (
    <div className="invite-box">
      <input
        className="field invite-box__search"
        value={query}
        placeholder={full ? t('tm.inv.full') : locked ? t('tm.inv.locked') : t('tm.inv.search')}
        disabled={full || locked}
        onChange={(event) => setQuery(event.target.value)}
      />
      {searching && <span className="row__meta">{t('tm.inv.searching')}</span>}
      {results.length > 0 && (
        <ul className="rows invite-box__results">
          {results.map((player) => {
            const open = inviteFor(player.steamId);
            return (
              <li key={player.steamId} className="row invite-box__row">
                <Avatar steamId={player.steamId} persona={player.name} size="md" />
                <div className="row__text">
                  <span className="row__name">
                    <PlayerLink steamId={player.steamId} persona={player.name} />
                  </span>
                  <span className="row__meta">
                    {player.onTeam ? t('tm.inv.onTeam') : open ? t('tm.inv.sent') : t('tm.inv.freeAgent')}
                  </span>
                </div>
                <div className="row__actions">
                  {open ? (
                    <Button disabled={busy.has(open.inviteId)} onClick={() => withdraw(open.inviteId)}>
                      {t('tm.withdraw')}
                    </Button>
                  ) : (
                    <Button
                      variant="primary"
                      disabled={player.onTeam || busy.has(player.steamId)}
                      onClick={() => invite(player.steamId)}
                    >
                      {t('tm.invite')}
                    </Button>
                  )}
                </div>
              </li>
            );
          })}
        </ul>
      )}
      {invites.length > 0 && (
        <>
          <p className="overline invite-box__open">{t('tm.inv.open')}</p>
          <ul className="rows">
            {invites.map((entry) => (
              <li key={entry.inviteId} className="row invite-box__row">
                <Avatar steamId={entry.steamId} persona={entry.name} size="md" />
                <div className="row__text">
                  <span className="row__name">
                    <PlayerLink steamId={entry.steamId} persona={entry.name} />
                  </span>
                  <span className="row__meta">
                    {t('tm.inv.invitedBy')
                      .replace('{name}', entry.invitedByName || t('tm.inv.aManager'))
                      .replace('{date}', new Date(entry.expiresAt * 1000).toLocaleDateString(undefined, { day: 'numeric', month: 'short' }))}
                  </span>
                </div>
                <div className="row__actions">
                  <Button disabled={busy.has(entry.inviteId)} onClick={() => withdraw(entry.inviteId)}>
                    {t('tm.withdraw')}
                  </Button>
                </div>
              </li>
            ))}
          </ul>
        </>
      )}
    </div>
  );
}
