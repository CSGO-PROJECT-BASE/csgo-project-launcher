import { useEffect, useRef, useState } from 'react';
import { bridge } from '../bridge/bridge';
import { useT } from '../i18n/i18n';
import { Button } from './Button';

/*
 * A tip on Play for "My connection is bad: smoother players" (Settings, In
 * game; the owner, Q263): shown at most once on this PC, to a player whose own
 * ping loses answers on two checks in a row, the last at least 10 percent.
 * Nothing is switched unless the player presses the button. Not shown to a
 * player with values in their own autoexec: those are kept with the choice on,
 * so the button could not promise anything.
 *
 * Two things are not the player's connection and never count (29 Dec 2026):
 * a server that answers nothing at all is switched off or restarting, and a
 * second look within 90 seconds may be the same reading again (the launcher
 * keeps each for 30 seconds; Play measures every two minutes).
 */
const SHOWN = 'cs.smoothTipShown';
const APART_MS = 90_000;

export interface PingReading {
  known: boolean;
  bestMs: number;
  servers?: { bestMs: number; lossPercent: number }[];
}

/** Lost answers in percent, over the servers that are up. */
export function lossOfLiveServers(reading: PingReading): number {
  const up = (reading.servers ?? []).filter((server) => server.bestMs >= 0);
  if (!reading.known || up.length === 0) return 0;
  return up.reduce((sum, server) => sum + server.lossPercent, 0) / up.length;
}

// The tip for players with a bad connection.
export function SmoothPlayersTip({ ping }: { ping: PingReading | null }) {
  const t = useT();
  const last = useRef({ at: 0, loss: 0 });
  const [shown, setShown] = useState(false);
  const [done, setDone] = useState<string | null>(null);

  useEffect(() => {
    if (!ping || !ping.known) return;
    const now = Date.now();
    if (last.current.at > 0 && now - last.current.at < APART_MS) return;
    const before = last.current.loss;
    const loss = lossOfLiveServers(ping);
    last.current = { at: now, loss };
    if (loss < 10 || before <= 0 || localStorage.getItem(SHOWN) === '1') return;
    bridge
      .invoke('settings/get')
      .then((current) => {
        if (current.smoothPlayers !== false || current.ownInterp || localStorage.getItem(SHOWN) === '1') return;
        localStorage.setItem(SHOWN, '1');
        setShown(true);
      })
      .catch(() => undefined);
  }, [ping]);

  if (!shown) return null;
  const turnOn = () => {
    bridge
      .invoke('settings/smooth-players', { enabled: true })
      .then(() => setDone(t('sys.settings.smooth.done.on')))
      .catch((reason: unknown) => setDone(reason instanceof Error ? reason.message : String(reason)));
  };
  return (
    <div className="notice notice--neutral">
      <p>{done ?? t('ply.smoothTip')}</p>
      <div className="row__actions">
        {done === null && <Button onClick={turnOn}>{t('ply.smoothTip.on')}</Button>}
        <Button onClick={() => setShown(false)}>{t(done === null ? 'ply.smoothTip.no' : 'ply.smoothTip.ok')}</Button>
      </div>
    </div>
  );
}
