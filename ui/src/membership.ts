import { bridge } from './bridge/bridge';
import type { Perks } from './analysis';

/**
 * Free and paid limits (19 Nov 2026): the few helpers the locked pages share.
 *
 * What is locked comes from the host (Admin, Donator perks) through
 * profile/perks. Memberships are bought on Patreon and switched on by linking
 * Patreon on the website's Shop page, so every "See memberships" button opens
 * that page in the player's own browser.
 */
export const SHOP_URL = 'https://example.com/pages/shop.html';
export const PATREON_URL = 'https://www.patreon.com/c/your-page/membership';

export function openUrl(url: string): void {
  void bridge.invoke('shell/open-external', { url }).catch(() => undefined);
}

export function openShop(): void {
  openUrl(SHOP_URL);
}

/** Whether this match's 2D replay is locked for the viewer. */
export function replayLocked(perks: Perks | null, endedAt: number | undefined): boolean {
  const limits = perks?.limits;
  if (!limits?.replay) return false;
  if (limits.replayHours <= 0 || !endedAt) return true;
  return Date.now() / 1000 - endedAt > limits.replayHours * 3600;
}
