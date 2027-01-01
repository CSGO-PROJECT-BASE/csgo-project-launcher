import { useCallback, useEffect, useRef, useState } from 'react';

import { Panel } from './Panel';
import { Button } from './Button';
import { bridge } from '../bridge/bridge';
import type { BridgeStatus, LfgView } from '../bridge/types';
import { useT } from '../i18n/i18n';
import './LookingForGroup.css';

/**
 * Looking for group, on the Play page.
 *
 * A player on their own presses "I want teammates now", optionally picks up
 * to three maps they like, and goes on a short list every other launcher
 * shows. Anyone on the list can be invited to a party in one click. The list
 * lives on the matchmaking host in memory: a player drops off it when their
 * launcher closes, when they start searching or join a match, when their
 * party fills, or after 30 minutes.
 *
 * Read every 15 seconds while the page is open. Cheap: a few lines of text.
 */
const REFRESH_MS = 15000;

// The list of players looking for teammates.
export function LookingForGroup({ status, mode }: { status: BridgeStatus; mode: 'competitive' | 'wingman' }) {
  const t = useT();
  const [view, setView] = useState<LfgView | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [busy, setBusy] = useState(false);
  const [picked, setPicked] = useState<string[]>([]);
  const [invited, setInvited] = useState<Set<string>>(() => new Set());
  const [nowSeconds, setNowSeconds] = useState(() => Math.floor(Date.now() / 1000));

  // 7 Oct 2026: counted up when a post or removal starts and when it
  // answers. A 15-second check that was sent before or during one is dropped,
  // so it cannot make a post just made vanish until the next check.
  const acted = useRef(0);
  const load = useCallback(() => {
    const before = acted.current;
    bridge
      .invoke('lfg/list')
      .then((next) => {
        if (acted.current !== before) return;
        setView(next);
        setError(null);
      })
      .catch((reason: unknown) => setError(reason instanceof Error ? reason.message : String(reason)));
  }, []);

  useEffect(() => {
    if (status !== 'ready') return;
    load();
    const timer = window.setInterval(() => {
      // Not while the page is hidden behind a game (10 Nov 2026 sweep).
      if (document.visibilityState === 'hidden') return;
      load();
      setNowSeconds(Math.floor(Date.now() / 1000));
    }, REFRESH_MS);
    return () => window.clearInterval(timer);
  }, [status, load]);

  if (status !== 'ready') return null;

  const pool = (mode === 'wingman' ? view?.wingmanMaps : view?.maps) ?? [];
  const toggleMap = (map: string) =>
    setPicked((current) =>
      current.includes(map) ? current.filter((m) => m !== map) : current.length >= 3 ? current : [...current, map],
    );

  const act = (run: () => Promise<LfgView>) => {
    setBusy(true);
    acted.current += 1;
    run()
      .then((next) => {
        acted.current += 1;
        setView(next);
        setError(null);
      })
      .catch((reason: unknown) => setError(reason instanceof Error ? reason.message : String(reason)))
      .finally(() => setBusy(false));
  };

  const invite = (steamId: string) => {
    setInvited((current) => new Set(current).add(steamId));
    bridge.invoke('party/invite', { steamId }).catch((reason: unknown) => {
      setInvited((current) => {
        const next = new Set(current);
        next.delete(steamId);
        return next;
      });
      setError(reason instanceof Error ? reason.message : String(reason));
    });
  };

  const ago = (postedAt: number) => {
    const minutes = Math.floor(Math.max(0, nowSeconds - postedAt) / 60);
    return minutes < 1 ? t('lfg.justNow') : t('lfg.minutesAgo').replace('{n}', String(minutes));
  };

  const entries = view?.entries ?? [];

  return (
    <Panel title={t('lfg.title')} subtitle={t('lfg.subtitle')}>
      {view?.mine ? (
        <div className="lfg__mine">
          <p className="notice notice--positive">{t('lfg.listed')}</p>
          <Button disabled={busy} onClick={() => act(() => bridge.invoke('lfg/remove'))}>
            {t('lfg.remove')}
          </Button>
        </div>
      ) : (
        <div className="lfg__post">
          {pool.length > 0 && (
            <div className="lfg__maps" role="group" aria-label={t('lfg.pickMaps')}>
              <span className="overline lfg__maps-label">{t('lfg.pickMaps')}</span>
              {pool.map((map) => (
                <button
                  type="button"
                  key={map}
                  className={picked.includes(map) ? 'lfg__map lfg__map--on' : 'lfg__map'}
                  aria-pressed={picked.includes(map)}
                  onClick={() => toggleMap(map)}
                >
                  {map}
                </button>
              ))}
            </div>
          )}
          <Button
            variant="primary"
            disabled={busy || view === null}
            onClick={() => act(() => bridge.invoke('lfg/post', { maps: picked.filter((m) => pool.includes(m)), mode }))}
          >
            {t('lfg.post')}
          </Button>
        </div>
      )}

      {entries.length === 0 ? (
        <p className="row__meta lfg__empty">{view === null && !error ? '' : t('lfg.empty')}</p>
      ) : (
        <ul className="lfg__list">
          {entries.map((entry) => (
            <li className="lfg__row" key={entry.steamId}>
              <div className="lfg__who">
                <span className="lfg__name">{entry.name}</span>
                <span className="overline lfg__meta">
                  {entry.tier || t('lfg.placements')}
                  {' · '}
                  {entry.mode === 'wingman' ? t('play.mode.wingman') : t('play.mode.competitive')}
                  {entry.partySize > 1 ? ` · ${t('lfg.party').replace('{n}', String(entry.partySize))}` : ''}
                  {entry.inGame ? ` · ${t('lfg.inGame')}` : ''}
                  {' · '}
                  {ago(entry.postedAt)}
                </span>
                {entry.maps.length > 0 && <span className="row__meta">{entry.maps.join(', ')}</span>}
              </div>
              {/* Someone already in a party cannot take an invite (the host
                  refuses it); their party's leader invites people instead,
                  so the button is only offered for players on their own. */}
              {entry.partySize <= 1 && (
                <Button disabled={invited.has(entry.steamId)} onClick={() => invite(entry.steamId)}>
                  {invited.has(entry.steamId) ? t('lfg.invited') : t('match.invite')}
                </Button>
              )}
            </li>
          ))}
        </ul>
      )}
      {error && <p className="notice notice--warning">{error}</p>}
    </Panel>
  );
}
