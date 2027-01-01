// Players looking for a team.

import { useMemo, useState } from 'react';

import { Avatar } from '../components/Avatar';
import { Button } from '../components/Button';
import { LftToggle } from '../components/LftToggle';
import { Panel } from '../components/Panel';
import { PlayerLink } from '../components/PlayerLink';
import { bridge } from '../bridge/bridge';
import { useLftList, useTeamHome } from '../bridge/useBridge';
import { usePlayerRank } from '../ranks';
import { tierClass } from '../rankTier';
import type { BridgeStatus, LftPlayer } from '../bridge/types';
import { useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import './Players.css';

interface PlayersProps {
  status: BridgeStatus;
}

type Sort = 'recent' | 'elo' | 'games';

function ago(seconds: number, now: number, t: (key: MessageKey) => string): string {
  if (!seconds) return t('tm.players.never');
  const delta = Math.max(0, now - seconds);
  if (delta < 120) return t('tm.players.onlineNow');
  if (delta < 3600) return t('lfg.minutesAgo').replace('{n}', String(Math.floor(delta / 60)));
  if (delta < 86400) return t('tm.players.hoursAgo').replace('{n}', String(Math.floor(delta / 3600)));
  return t('tm.players.daysAgo').replace('{n}', String(Math.floor(delta / 86400)));
}

/**
 * The Players tab: everyone who ticked "Looking for a team", with an Invite
 * button for owners and managers. The tick itself sits at the top so the
 * list and the way onto it are one page.
 */
export function Players({ status }: PlayersProps) {
  const t = useT();
  const { list, error } = useLftList(status);
  const { home } = useTeamHome(status);
  const [query, setQuery] = useState('');
  const [sort, setSort] = useState<Sort>('recent');
  const [notice, setNotice] = useState<{ text: string; tone: 'positive' | 'warning' | 'neutral' } | null>(null);
  const [busy, setBusy] = useState<ReadonlySet<string>>(new Set());
  const notify = (text: string, tone: 'positive' | 'warning' | 'neutral') => setNotice({ text, tone });

  const players = useMemo(() => {
    const needle = query.trim().toLowerCase();
    const rows = (list?.players ?? []).filter(
      (player) => !needle || player.name.toLowerCase().includes(needle) || player.note.toLowerCase().includes(needle),
    );
    const byKey: Record<Sort, (a: LftPlayer, b: LftPlayer) => number> = {
      recent: (a, b) => b.lastSeenAt - a.lastSeenAt,
      elo: (a, b) => b.skillRating - a.skillRating || b.lastSeenAt - a.lastSeenAt,
      games: (a, b) => b.gamesPlayed - a.gamesPlayed || b.lastSeenAt - a.lastSeenAt,
    };
    return rows.sort(byKey[sort]);
  }, [list, query, sort]);

  const invite = (player: LftPlayer) => {
    setBusy((previous) => new Set(previous).add(player.steamId));
    bridge
      .invoke('team/invite-create', { steamId: player.steamId })
      .then((result) => notify(result.message, 'positive'))
      .catch((reason: unknown) => notify(reason instanceof Error ? reason.message : String(reason), 'warning'))
      .finally(() =>
        setBusy((previous) => {
          const next = new Set(previous);
          next.delete(player.steamId);
          return next;
        }),
      );
  };

  const invitedIds = new Set((home?.invites ?? []).map((entry) => entry.steamId));
  const now = list?.now ?? Math.floor(Date.now() / 1000);

  return (
    <>
      {home && (
        <Panel title={t('tm.lft.title')}>
          <LftToggle enabled={home.lft.enabled} note={home.lft.note} onTeam={home.team !== null} onNotice={notify} />
        </Panel>
      )}
      {/* players__panel: the search and sort drop under the title when the
          column is narrow, instead of squeezing the title onto two lines (8 Oct 2026). */}
      <Panel
        className="players__panel"
        title={t('tm.players.title')}
        subtitle={list ? t(list.canInvite ? 'tm.players.listedCanInvite' : 'tm.players.listedManagers').replace('{n}', String(list.players.length)) : undefined}
        actions={
          <div className="players__controls">
            <input className="field players__search" value={query} placeholder={t('tm.players.search')} onChange={(event) => setQuery(event.target.value)} />
            <div className="tabs players__sort" role="tablist" aria-label={t('tm.players.sort')}>
              {(['recent', 'elo', 'games'] as Sort[]).map((key) => (
                <button key={key} type="button" role="tab" aria-selected={sort === key} className={`tab${sort === key ? ' tab--current' : ''}`} onClick={() => setSort(key)}>
                  {key === 'recent' ? t('tm.players.sortRecent') : key === 'elo' ? t('tm.stats.col.elo') : t('tm.players.sortGames')}
                </button>
              ))}
            </div>
          </div>
        }
      >
        {notice && <p className={`notice notice--${notice.tone}`}>{notice.text}</p>}
        {!list && <p className="row__meta">{error ?? t('tm.players.loading')}</p>}
        {list && players.length === 0 && (
          <div className="empty-state">
            <p className="overline empty-state__title">{t('tm.players.emptyTitle')}</p>
            <p className="empty-state__detail">
              {query ? t('tm.players.noMatch') : t('tm.players.emptyDetail')}
            </p>
          </div>
        )}
        <ul className="rows">
          {players.map((player) => (
            <PlayerRow
              key={player.steamId}
              player={player}
              now={now}
              canInvite={list?.canInvite ?? false}
              invited={invitedIds.has(player.steamId)}
              busy={busy.has(player.steamId)}
              onInvite={() => invite(player)}
            />
          ))}
        </ul>
      </Panel>
    </>
  );
}

function PlayerRow({
  player, now, canInvite, invited, busy, onInvite,
}: {
  player: LftPlayer;
  now: number;
  canInvite: boolean;
  invited: boolean;
  busy: boolean;
  onInvite: () => void;
}) {
  const t = useT();
  const rank = usePlayerRank(player.steamId);
  return (
    <li className="row players__row">
      <Avatar steamId={player.steamId} persona={player.name} size="md" />
      <div className="row__text">
        <span className="row__name">
          <PlayerLink steamId={player.steamId} persona={player.name} />
          {rank && !player.placing && (
            <span className={`players__rank rank-tier--${tierClass(rank.rankTier)}`} title={t('tm.players.skillRating').replace('{n}', String(rank.skillRating))}>
              {t('tm.roster.rank').replace('{rank}', rank.rankTier)}
            </span>
          )}
          {player.placing && <span className="players__rank">{t('tm.players.placing')}</span>}
        </span>
        <span className="row__meta">
          {t('tm.players.gamesCount').replace('{n}', String(player.gamesPlayed))} · {ago(player.lastSeenAt, now, t)}
          {player.note && <span className="players__note"> · {player.note}</span>}
        </span>
      </div>
      {canInvite && (
        <div className="row__actions">
          <Button variant="primary" disabled={busy || invited} onClick={onInvite}>
            {invited ? t('tm.invited') : t('tm.invite')}
          </Button>
        </div>
      )}
    </li>
  );
}
