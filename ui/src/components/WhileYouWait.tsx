import { useCallback, useEffect, useRef, useState } from 'react';

import { Button } from './Button';
import { bridge } from '../bridge/bridge';
import { mapImageUrl } from '../assets';
import type { PublicServerRow } from '../bridge/types';
import { useT } from '../i18n/i18n';
import './WhileYouWait.css';

/**
 * "While you wait" (25 Oct 2026): the Overwatch-style card under the queue
 * clock. While a player is searching it offers the open servers by kind --
 * Deathmatch and Casual -- with one Join each. Joining keeps the search
 * running: the ready check still comes up in the launcher, and accepting it
 * moves the open game straight onto the match server (servers/join and
 * mm/connect both join in the game that is already open).
 *
 * One tile per kind: the joinable server of that kind with the most players
 * on it, so the player lands where the game is. A kind with no server listed
 * is left out; with none at all the card does not show.
 *
 * Polled every 15 seconds while it is on screen and the page is visible --
 * the same cache read the Servers tab makes, never a ping of its own.
 */

const POLL_MS = 15000;
const MODES: Array<PublicServerRow['mode']> = ['deathmatch', 'casual'];

interface WhileYouWaitProps {
  /** When this search began, so "Not now" lasts for this search only. */
  searchKey: number;
}

function bestOf(servers: PublicServerRow[], mode: PublicServerRow['mode']): PublicServerRow | null {
  const ofMode = servers.filter((server) => server.kind === 'casual' && server.mode === mode);
  if (ofMode.length === 0) return null;
  const ranked = [...ofMode].sort((a, b) => {
    if (a.joinable !== b.joinable) return a.joinable ? -1 : 1;
    return b.humans - a.humans;
  });
  return ranked[0] ?? null;
}

// What to look at while the search runs.
export function WhileYouWait({ searchKey }: WhileYouWaitProps) {
  const t = useT();
  const [servers, setServers] = useState<PublicServerRow[] | null>(null);
  const [joining, setJoining] = useState<string | null>(null);
  const [notice, setNotice] = useState<{ text: string; ok: boolean } | null>(null);
  const [hiddenFor, setHiddenFor] = useState<number | null>(null);
  const reading = useRef(false);

  const read = useCallback(() => {
    if (reading.current) return;
    reading.current = true;
    bridge
      .invoke('servers/list')
      .then((result) => setServers(result.servers))
      // A host without the list, or a missed read: the card simply stays as
      // it was (or does not show). The queue is what matters here.
      .catch(() => undefined)
      .finally(() => {
        reading.current = false;
      });
  }, []);

  useEffect(() => {
    read();
    const timer = window.setInterval(() => {
      if (document.visibilityState === 'hidden') return;
      read();
    }, POLL_MS);
    return () => window.clearInterval(timer);
  }, [read]);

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

  if (hiddenFor === searchKey) return null;
  // 6 Dec 2026: on the Thursday fun modes day the two fun servers take the
  // card (the deathmatch server is one of them that day).
  const funServers = (servers ?? [])
    .filter((server) => server.kind === 'casual' && server.mode === 'fun')
    .sort((a, b) => (a.joinable !== b.joinable ? (a.joinable ? -1 : 1) : b.humans - a.humans))
    .slice(0, 2);
  const tiles =
    funServers.length > 0
      ? funServers
      : MODES.map((mode) => (servers ? bestOf(servers, mode) : null)).filter(
          (server): server is PublicServerRow => server !== null,
        );
  if (tiles.length === 0) return null;

  return (
    <section className="wyw" aria-labelledby="wyw-title">
      <header className="wyw__head">
        <div>
          <span className="wyw__kicker">{t('wyw.kicker')}</span>
          <h3 className="wyw__title" id="wyw-title">
            {t('wyw.title')}
          </h3>
        </div>
        <button type="button" className="wyw__dismiss" onClick={() => setHiddenFor(searchKey)}>
          {t('wyw.notNow')}
        </button>
      </header>

      <ul className={`wyw__tiles wyw__tiles--${tiles.length}`}>
        {tiles.map((server) => {
          const full = server.maxPlayers > 0 && server.humans >= server.maxPlayers;
          const offline = server.state === 'offline';
          const busy = joining === server.id;
          return (
            <li key={server.id} className={`wyw-tile wyw-tile--${server.mode}${offline ? ' wyw-tile--offline' : ''}`}>
              {server.art && (
                <img className="wyw-tile__art" src={mapImageUrl(server.art)} alt="" aria-hidden="true" draggable={false} />
              )}
              <span className="wyw-tile__shade" aria-hidden="true" />
              <div className="wyw-tile__body">
                <span className="wyw-tile__mode">
                  {server.mode === 'fun'
                    ? server.label
                    : server.mode === 'deathmatch'
                      ? t('wyw.deathmatch')
                      : t('wyw.casual')}
                </span>
                <span className="wyw-tile__blurb">
                  {server.mode === 'fun'
                    ? t('wyw.funBlurb')
                    : server.mode === 'deathmatch'
                      ? t('wyw.deathmatchBlurb')
                      : t('wyw.casualBlurb')}
                </span>
                <span className="wyw-tile__meta">
                  <span className={`wyw-tile__dot${offline ? ' wyw-tile__dot--off' : ''}`} aria-hidden="true" />
                  {offline
                    ? t('srv.state.offline')
                    : `${server.map || server.mapRaw || t('srv.unknownMap')} · ${
                        server.maxPlayers > 0
                          ? t('srv.players').replace('{n}', String(server.humans)).replace('{max}', String(server.maxPlayers))
                          : String(server.humans)
                      }`}
                </span>
              </div>
              <Button
                variant="primary"
                className="wyw-tile__join"
                disabled={!server.joinable || joining !== null}
                onClick={() => join(server)}
              >
                {busy ? t('srv.joining') : full ? t('srv.full') : t('wyw.join')}
              </Button>
            </li>
          );
        })}
      </ul>

      <p className="wyw__foot">{t('wyw.foot')}</p>
      {notice && <p className={`notice${notice.ok ? '' : ' notice--warning'} wyw__notice`}>{notice.text}</p>}
    </section>
  );
}
