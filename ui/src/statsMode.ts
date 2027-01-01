import type { RecentMatch, StatsMode } from './bridge/types';

/**
 * 5v5 or Wingman (14 Nov 2026). The Stats page and the profile pages never
 * add the two together; a switch picks one. 5v5 is competitive, the
 * League and the cups. Wingman is Wingman only.
 *
 * The choice is shared by every page that shows the switch and remembered
 * between visits, so a Wingman player does not have to pick it every time.
 */

export const STATS_MODES: readonly StatsMode[] = ['5v5', 'wingman'];

const MODE_KEY = 'cs.stats.mode';

export function storedStatsMode(): StatsMode {
  try {
    return window.localStorage.getItem(MODE_KEY) === 'wingman' ? 'wingman' : '5v5';
  } catch {
    return '5v5';
  }
}

export function rememberStatsMode(mode: StatsMode): void {
  try {
    window.localStorage.setItem(MODE_KEY, mode);
  } catch {
    /* Not remembered this time; the switch still works. */
  }
}

/** Whether a scored map belongs to the chosen side of the switch. */
export function inStatsMode(row: RecentMatch, mode: StatsMode): boolean {
  return mode === 'wingman' ? row.mode === 'wingman' : row.mode !== 'wingman';
}
