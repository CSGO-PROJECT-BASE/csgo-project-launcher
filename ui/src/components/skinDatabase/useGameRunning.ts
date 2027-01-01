// Lets go of the list while the game is open.

import { useEffect, useState } from 'react';

import { bridge } from '../../bridge/bridge';

const ASK_EVERY_MS = 4000;

/**
 * Whether the game is open. The Skin Database lets go of its rows and pictures
 * while it is, so the launcher takes no extra memory from a match. The copy
 * that films clips out of sight does not count.
 */
export function useGameRunning(): boolean {
  const [running, setRunning] = useState(false);
  useEffect(() => {
    let cancelled = false;
    const ask = () => {
      bridge
        .invoke('game/state')
        .then((state) => {
          if (!cancelled) setRunning(state.running && state.filming !== true);
        })
        .catch(() => undefined);
    };
    ask();
    const timer = window.setInterval(ask, ASK_EVERY_MS);
    return () => {
      cancelled = true;
      window.clearInterval(timer);
    };
  }, []);
  return running;
}
