import { useCallback, useEffect, useRef, useState } from 'react';

import { Panel } from '../components/Panel';
import { Button } from '../components/Button';
import { bridge } from '../bridge/bridge';
import { mapImageUrl } from '../assets';
import type { BridgeStatus, PublicServerRow, PublicServers } from '../bridge/types';
import { useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import './ServerList.css';

/**
 * The Servers tab on the Play page (22 Oct 2026).
 *
 * Every game server the host sweeps, as a player may see it: casual servers
 * first, with a Join button, then the matchmaking servers, which can only be
 * watched. What is read is the host's own sweep cache -- the same one that
 * decides which servers are free for a match -- so this page never pings a
 * server itself, and asking more often than the host sweeps would only read
 * the same answer again.
 *
 * Polled only while this tab is open and the page is in view. A hidden page
 * (the launcher behind a game) asks nothing.
 *
 * The score (25 Oct 2026): a match server with a match on shows its
 * scoreline as Team A and Team B (never CT and T). Only the score -- no
 * player names, no kills, nothing the admin page shows -- so players can tell
 * how close a server is to being free. Since 11 Nov 2026 the two teams are
 * shown by their names: "Team <captain>" in matchmaking, the team's own name
 * in League and the Major (Team A / Team B from an older host).
 */

const POLL_MS = 15000;

const STATE_LABELS: Record<PublicServerRow['state'], MessageKey> = {
  casual: 'srv.state.casual',
  free: 'srv.state.free',
  match: 'srv.state.match',
  offline: 'srv.state.offline',
};

interface ServerListProps {
  status: BridgeStatus;
  /** This player is queueing: Join still works, and the page says what happens. */
  searching: boolean;
}

// The server list.
export function ServerList({ status, searching }: ServerListProps) {
  const t = useT();
  const [list, setList] = useState<PublicServers | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [notice, setNotice] = useState<{ text: string; ok: boolean } | null>(null);
  // The server a Join is on its way to. One at a time.
  const [joining, setJoining] = useState<string | null>(null);
  const [nowSeconds, setNowSeconds] = useState(() => Math.floor(Date.now() / 1000));
  const reading = useRef(false);

  const read = useCallback(() => {
    if (reading.current) return;
    reading.current = true;
    bridge
      .invoke('servers/list')
      .then((result) => {
        setList(result);
        setError(null);
      })
      .catch((reason: unknown) => {
        // The last good list stays up: a missed read is a sentence, not a
        // reason to empty a list that was right fifteen seconds ago.
        setError(reason instanceof Error ? reason.message : String(reason));
      })
      .finally(() => {
        reading.current = false;
        setNowSeconds(Math.floor(Date.now() / 1000));
      });
  }, []);

  useEffect(() => {
    if (status !== 'ready') return;
    read();
    const timer = window.setInterval(() => {
      if (document.visibilityState === 'hidden') return;
      read();
    }, POLL_MS);
    const onShow = () => {
      if (document.visibilityState === 'visible') read();
    };
    document.addEventListener('visibilitychange', onShow);
    return () => {
      window.clearInterval(timer);
      document.removeEventListener('visibilitychange', onShow);
    };
  }, [status, read]);

  const join = useCallback(
    (server: PublicServerRow) => {
      setJoining(server.id);
      setNotice(null);
      bridge
        .invoke('servers/join', { id: server.id })
        .then((result) => setNotice({ text: result.message, ok: true }))
        .catch((reason: unknown) =>
          setNotice({ text: reason instanceof Error ? reason.message : String(reason), ok: false }),
        )
        .finally(() => {
          setJoining(null);
          read();
        });
    },
    [read],
  );

  const servers = list?.servers ?? [];
  const casual = servers.filter((server) => server.kind === 'casual');
  const match = servers.filter((server) => server.kind === 'match');
  const age = list && list.polledAt > 0 ? Math.max(0, nowSeconds - list.polledAt) : null;

  return (
    <>
      <Panel
        title={t('ply.tab.servers')}
        subtitle={t('srv.subtitle')}
        actions={
          <span className="srv-checked">
            {list === null ? '' : age === null ? t('srv.updatedNever') : t('srv.updated').replace('{n}', String(age))}
          </span>
        }
      >
        {notice && <p className={`notice${notice.ok ? '' : ' notice--warning'}`}>{notice.text}</p>}
        {error && <p className="notice notice--warning">{error}</p>}
        {searching && casual.length > 0 && <p className="notice notice--neutral">{t('srv.queueHint')}</p>}

        {list === null ? (
          !error && <p className="empty-state__detail">{t('srv.loading')}</p>
        ) : servers.length === 0 ? (
          <p className="empty-state__detail">{t('srv.none')}</p>
        ) : (
          <>
            <h3 className="overline srv-group">{t('srv.casual')}</h3>
            {casual.length === 0 ? (
              <p className="empty-state__detail srv-empty">{t('srv.noCasual')}</p>
            ) : (
              <ul className="srv-list">
                {casual.map((server) => (
                  <ServerRow
                    key={server.id}
                    server={server}
                    joining={joining === server.id}
                    anyJoining={joining !== null}
                    onJoin={() => join(server)}
                  />
                ))}
              </ul>
            )}

            {match.length > 0 && (
              <>
                <h3 className="overline srv-group">{t('srv.match')}</h3>
                <ul className="srv-list">
                  {match.map((server) => (
                    <ServerRow key={server.id} server={server} joining={false} anyJoining={false} />
                  ))}
                </ul>
              </>
            )}
          </>
        )}
      </Panel>
    </>
  );
}

/**
 * "Team the owner 7 – 5 Team a player", or just "7 – 5" (higher first) when the host
 * could not tell which five are which. Team A / Team B when the host sent no
 * names. The score and nothing else.
 */
function Scoreline({ server }: { server: PublicServerRow }) {
  const t = useT();
  const leadA = server.scoreA > server.scoreB;
  const leadB = server.scoreB > server.scoreA;
  return (
    <span className="srv__scoreline">
      {server.teamsNamed && <span className="srv__team">{server.teamAName || t('srv.teamA')}</span>}
      <span className={`srv__score${leadA ? ' srv__score--lead' : ''}`}>{server.scoreA}</span>
      <span className="srv__score-dash" aria-hidden="true">
        –
      </span>
      <span className={`srv__score${leadB ? ' srv__score--lead' : ''}`}>{server.scoreB}</span>
      {server.teamsNamed && <span className="srv__team">{server.teamBName || t('srv.teamB')}</span>}
    </span>
  );
}

function ServerRow({
  server,
  joining,
  anyJoining,
  onJoin,
}: {
  server: PublicServerRow;
  joining: boolean;
  anyJoining: boolean;
  onJoin?: () => void;
}) {
  const t = useT();
  const offline = server.state === 'offline';
  const full = server.maxPlayers > 0 && server.humans >= server.maxPlayers;
  const fill = server.maxPlayers > 0 ? Math.min(1, server.humans / server.maxPlayers) : 0;

  return (
    <li className={`srv${offline ? ' srv--offline' : ''} srv--${server.kind}`}>
      <div className="srv__art">
        {server.art ? (
          <img src={mapImageUrl(server.art)} alt="" aria-hidden="true" draggable={false} />
        ) : (
          <span className="srv__art-none" aria-hidden="true" />
        )}
      </div>

      <div className="srv__identity">
        <span className="srv__name" title={server.label}>
          {server.label}
        </span>
        <span className="srv__meta">
          <span className="srv__map">{server.map || server.mapRaw || t('srv.unknownMap')}</span>
          <span className={`srv__state srv__state--${server.state}`}>
            <span className="srv__dot" aria-hidden="true" />
            {t(STATE_LABELS[server.state])}
          </span>
          {/* The round score, only on a match that reported one. */}
          {server.state === 'match' && server.scoreKnown && <Scoreline server={server} />}
        </span>
      </div>

      <div className="srv__players">
        {!offline && (
          <>
            <span className="srv__count">
              {server.maxPlayers > 0
                ? t('srv.players').replace('{n}', String(server.humans)).replace('{max}', String(server.maxPlayers))
                : server.humans}
            </span>
            <span className="srv__bar" aria-hidden="true">
              <span className="srv__bar-fill" style={{ width: `${fill * 100}%` }} />
            </span>
          </>
        )}
      </div>

      <div className="srv__action">
        {server.kind === 'casual' && onJoin && (
          <Button
            variant="primary"
            onClick={onJoin}
            disabled={!server.joinable || anyJoining}
            title={full ? t('srv.full') : undefined}
          >
            {joining ? t('srv.joining') : full ? t('srv.full') : t('srv.join')}
          </Button>
        )}

      </div>
    </li>
  );
}
