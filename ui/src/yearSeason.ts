/**
 * Which year the year card is for, and when it may show (29 Dec 2026, the owner:
 * a month from 30 December, then off, and back every year). The host decides
 * (year_card_season.hpp) and names the year; this is the screens' side of it,
 * so a launcher left open, or one asking An older host, still goes off in time.
 */

import type { MessageKey } from './i18n/catalog';

type T = (key: MessageKey) => string;

/** An older host names no year: its cards are 2026's. */
export const FIRST_CARD_YEAR = 2026;

/**
 * The oopsies and 2026's own dates ("From 4 September...") are written for
 * this year. In any other year those screens are left out and the lines with
 * the host's dates are used. New oopsies: change the words and this year.
 */
export const OOPSIES_YEAR = 2026;

/** The end of 29 January after the card's year, UK time (winter time, so UTC). */
export function yearCardsEnd(year: number): number {
  return Date.UTC(year + 1, 0, 30, 0, 0, 0);
}

/** Worth asking the host at all: late December and January, with a day to spare for the PC's clock. */
export function worthAsking(now: number): boolean {
  const date = new Date(now);
  const month = date.getUTCMonth();
  return month === 0 || (month === 11 && date.getUTCDate() >= 29);
}

/** "Not now" is kept for each year, under the name the first version used for 2026. */
export function notNowKey(year: number): string {
  return `cs.yourYear${year}.notNow`;
}

/** The words with the card's year filled in. */
export function withYear(t: T, year: number): T {
  return (key) => t(key).split('{year}').join(String(year));
}
