// A once a second tick, only while something needs it.

import { useEffect, useState } from 'react';

const nowSeconds = () => Math.floor(Date.now() / 1000);

/**
 * A once-a-second tick (unix seconds), live only while `active` is true.
 *
 * Shared by the Play page, the match accept prompt, the queue cards and the
 * honour duels. The timer exists only for as long as there is a clock on
 * screen, and stops when the component goes away.
 *
 * 18 Nov 2026: the value is read fresh on every render instead of kept from
 * the last tick. Before, a hook that had gone quiet (no ready check showing)
 * kept the time it stopped at, so the next ready check's first frame counted
 * from minutes in the past: the accept prompt showed a huge number for a
 * moment and its ring took that as its full length, then sat almost empty
 * for the whole countdown. The timer is also lined up with the turn of each
 * second, so the number changes when the second really changes.
 */
export function useSecondTick(active: boolean): number {
  const [, setTick] = useState(0);
  useEffect(() => {
    if (!active) return;
    let timer = 0;
    const schedule = () => {
      // A few milliseconds past the turn of the next second.
      timer = window.setTimeout(() => {
        setTick((n) => n + 1);
        schedule();
      }, 1000 - (Date.now() % 1000) + 15);
    };
    setTick((n) => n + 1);
    schedule();
    return () => window.clearTimeout(timer);
  }, [active]);
  return nowSeconds();
}
