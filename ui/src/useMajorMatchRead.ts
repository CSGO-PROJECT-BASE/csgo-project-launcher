import { useEffect, useRef, useState } from 'react';
import { bridge } from './bridge/bridge';
import { READ_RETRY_MS } from './bridge/useBridge';
import type { BridgeStatus } from './bridge/types';
import { MAJOR_NOT_READ, majorOpenFor, nextMajorRead } from './majorPick';
import type { MajorRead } from './majorPick';

/**
 * The team's Major match, read from team/major-state (24 Dec 2026). Read on
 * open, on team.update, when the window is shown again, and once a minute
 * while in view. A failed read keeps the last good answer, is marked as
 * failed, and is tried again after READ_RETRY_MS (majorPick.ts). Also used by the party invite window.
 */
export function useMajorMatchRead(status: BridgeStatus, enabled: boolean): MajorRead {
  const [read, setRead] = useState<MajorRead>(MAJOR_NOT_READ);
  const ticket = useRef(0);
  useEffect(() => {
    if (status !== 'ready' || !enabled) {
      setRead(MAJOR_NOT_READ);
      return;
    }
    let current = true;
    let retry = 0;
    const ask = () => {
      if (document.visibilityState === 'hidden') return;
      const mine = ++ticket.current;
      bridge
        .invoke('team/major-state')
        .then((state) => {
          if (!current || mine !== ticket.current) return;
          setRead((previous) => nextMajorRead(previous, { ok: true, open: majorOpenFor(state) }));
        })
        .catch(() => {
          if (!current || mine !== ticket.current) return;
          setRead((previous) => nextMajorRead(previous, { ok: false }));
          window.clearTimeout(retry);
          retry = window.setTimeout(ask, READ_RETRY_MS);
        });
    };
    ask();
    const stop = bridge.on('team.update', ask);
    const timer = window.setInterval(ask, 60_000);
    const onShow = () => {
      if (document.visibilityState === 'visible') ask();
    };
    document.addEventListener('visibilitychange', onShow);
    return () => {
      current = false;
      stop();
      window.clearInterval(timer);
      window.clearTimeout(retry);
      document.removeEventListener('visibilitychange', onShow);
    };
  }, [status, enabled]);
  return read;
}
