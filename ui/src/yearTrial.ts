/**
 * The trial year cards (29 Dec 2026, the owner): from 26 to 29 December staff see
 * the new cards first, to find mistakes. The host makes them, sends them to
 * staff only and throws them away on the 30th (year_card_trial.hpp). This is
 * the screens' side: when to ask, when to stop, and the mark on everything.
 */

import type { MessageKey } from './i18n/catalog';
import { YEAR_PICTURE_HEIGHT, YEAR_PICTURE_WIDTH, yearDate } from './yearCard';
import { notNowKey, worthAsking, yearCardsEnd } from './yearSeason';

type T = (key: MessageKey) => string;

/** Worth asking the host: the cards' own month, and from 25 December (a day to spare for the PC's clock). */
export function worthAskingWithTrial(now: number): boolean {
  const date = new Date(now);
  return worthAsking(now) || (date.getUTCMonth() === 11 && date.getUTCDate() >= 25);
}

/** When this card goes off by itself: a trial at the end of 29 December UK, a real one a month later. */
export function cardEnds(year: number, trial: boolean): number {
  return trial ? Date.UTC(year, 11, 30, 0, 0, 0) : yearCardsEnd(year);
}

/** "Not now" on a trial never hides the real card. */
export function notNowKeyFor(year: number, trial: boolean): string {
  return trial ? `${notNowKey(year)}.trial` : notNowKey(year);
}

/** The line on every screen of a trial: who sees it, up to when it counts, and what happens to it. */
export function trialLine(t: T, last: string | undefined, locale: string): string {
  return t('yr.trial.text').replace('{last}', yearDate(last ?? '', locale));
}

/** The text to copy from a trial says so too. */
export function trialShareText(t: T, text: string): string {
  return `${t('yr.trial.mark')}: ${text}`;
}

/** "TRIAL" across the finished picture, so a saved or copied one can't pass for the real card. */
export function markTrialPicture(canvas: HTMLCanvasElement | null, t: T): HTMLCanvasElement | null {
  const ctx = canvas?.getContext('2d');
  if (!canvas || !ctx) return canvas;
  ctx.save();
  ctx.translate(YEAR_PICTURE_WIDTH / 2, YEAR_PICTURE_HEIGHT / 2);
  ctx.rotate(-Math.PI / 6);
  ctx.textAlign = 'center';
  ctx.textBaseline = 'middle';
  ctx.globalAlpha = 0.35;
  ctx.fillStyle = '#3d9bff';
  ctx.font = "800 260px 'Fraunces Soft', 'Sofia Sans', 'Segoe UI', 'Microsoft YaHei', sans-serif";
  ctx.fillText(t('yr.trial.mark'), 0, 0, YEAR_PICTURE_WIDTH * 0.95);
  ctx.restore();
  return canvas;
}
