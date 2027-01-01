// The "come and play" card.

import { useCallback, useEffect, useState } from 'react';

import { Button } from './Button';
import { bridge } from '../bridge/bridge';
import type { BridgeStatus, CommandResult } from '../bridge/types';
import { useT } from '../i18n/i18n';
import './IdleNudgePopup.css';

type Nudge = CommandResult<'mm/idle-nudge'>;

interface IdleNudgeCardProps {
  status: BridgeStatus;
  /**
   * Where it sits. 'rail': the top of the side column, beside the page.
   * 'strip': a slim line above the page, only drawn when the window is too
   * narrow for the side column. Both are part of the layout: neither is ever
   * drawn over anything.
   */
  placement: 'rail' | 'strip';
  /** Opens the Play page once the search has started. */
  onJoined: () => void;
}

/**
 * The "come and play" card (18 Nov 2026, second round).
 *
 * The launcher decides when it shows (see idle_nudge.hpp): thirty minutes in
 * the launcher without searching, being in a match or having the game open,
 * while the player is looking at the launcher and enough people are
 * searching. It is a card in the side column -- never a window over the page,
 * never a notification -- so it cannot get in the way of anything. Join
 * starts the search (and earns 2 cases once a day when that match is
 * finished); Not now hides it for an hour. The numbers stay live while it is up.
 */
export function IdleNudgeCard({ status, placement, onJoined }: IdleNudgeCardProps) {
  const t = useT();
  const [nudge, setNudge] = useState<Nudge | null>(null);
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState<string | null>(null);

  const read = useCallback(() => {
    bridge
      .invoke('mm/idle-nudge', { action: 'get' })
      .then((next) => {
        setNudge(next);
        if (!next.pending) setError(null);
      })
      .catch(() => undefined);
  }, []);

  useEffect(() => {
    if (status !== 'ready') return undefined;
    read();
    return bridge.on('mm.idle-nudge', read);
  }, [status, read]);

  const later = useCallback(() => {
    setNudge(null);
    setError(null);
    void bridge.invoke('mm/idle-nudge', { action: 'later' }).catch(() => undefined);
  }, []);

  const join = useCallback(() => {
    if (nudge === null) return;
    setBusy(true);
    setError(null);
    const search =
      nudge.mode === 'wingman' ? bridge.invoke('mm/search-wingman-nudge') : bridge.invoke('mm/search-nudge');
    search
      .then(() => {
        setNudge(null);
        void bridge.invoke('mm/idle-nudge', { action: 'dismiss' }).catch(() => undefined);
        onJoined();
      })
      .catch((reason: unknown) => {
        // Banned from matchmaking, no game path, in a party someone else
        // leads: the launcher's own sentence, shown as it is.
        setError(reason instanceof Error ? reason.message : String(reason));
      })
      .finally(() => setBusy(false));
  }, [nudge, onJoined]);

  if (nudge === null || !nudge.pending) return null;

  const body = t(nudge.mode === 'wingman' ? 'nudge.body.wingman' : 'nudge.body.competitive')
    .replace('{n}', String(nudge.searching))
    .replace('{m}', String(nudge.needed));

  return (
    <section className={`idle-nudge idle-nudge--${placement}`} aria-labelledby={`idle-nudge-title-${placement}`}>
      <div className="idle-nudge__pulse" aria-hidden="true">
        <span className="idle-nudge__count">{nudge.searching}</span>
      </div>
      <div className="idle-nudge__text">
        <h2 id={`idle-nudge-title-${placement}`} className="idle-nudge__title">
          {t('nudge.title')}
        </h2>
        <p className="idle-nudge__body">{body}</p>
        <p className="idle-nudge__reward">{t('nudge.reward')}</p>
        {error && <p className="notice notice--warning idle-nudge__error">{error}</p>}
      </div>
      <div className="idle-nudge__actions">
        <Button variant="primary" onClick={join} disabled={busy}>
          {t('nudge.join')}
        </Button>
        <Button variant="secondary" onClick={later} disabled={busy}>
          {t('nudge.later')}
        </Button>
      </div>
    </section>
  );
}
