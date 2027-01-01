/* ---------------------------------------------------------------------------
 * Seasons — the TypeScript mirror of include/csgo_project/season.hpp.
 *
 * A CS:GO Project season runs from the FIRST FRIDAY of a month, 00:00 UTC,
 * to the first Friday of the month after it. The arithmetic here is a 1:1 port
 * of the native `season_for` (Howard Hinnant's day algorithms) so a season
 * derived on the page and one derived by the launcher are always the same
 * window from the same instant — see the long note in season.hpp for why this
 * is UTC and why it is integer arithmetic rather than Date math.
 *
 * KEPT IN SYNC BY HAND. If the season boundary, the Beta anchor, or the naming
 * changes on one side it MUST change on the other, exactly as the shop's
 * countdown already depends on both sides agreeing.
 *
 * Naming: the ladder launches with the first Friday of September 2026
 * (4 September 2026) as "Season 1"; everything before that is the single
 * pre-launch "Beta" season. In the backend's monotonic numbering that launch
 * season is number 9 ((2026 - 2026) * 12 + 9), so the display number is the
 * internal number minus eight, and anything below 9 is Beta.
 * ------------------------------------------------------------------------- */

import type { MessageKey } from './i18n/catalog';

/** Internal season number of the first numbered season — first Friday, Sep 2026. */
const FIRST_NUMBERED_SEASON = 9;

const SECONDS_PER_DAY = 86400;

/** Days since 1970-01-01 for a civil (proleptic Gregorian) date. Hinnant. */
function daysFromCivil(y: number, m: number, d: number): number {
  y -= m <= 2 ? 1 : 0;
  const era = Math.floor((y >= 0 ? y : y - 399) / 400);
  const yoe = y - era * 400; // [0, 399]
  const doy = Math.floor((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5) + d - 1; // [0, 365]
  const doe = yoe * 365 + Math.floor(yoe / 4) - Math.floor(yoe / 100) + doy; // [0, 146096]
  return era * 146097 + doe - 719468;
}

/** 0 = Thursday, because 1970-01-01 was one. Friday is therefore 1. */
function weekdayFromDays(days: number): number {
  return ((days % 7) + 7) % 7;
}

/** Midnight UTC on the first Friday of the given month, as epoch seconds. */
function firstFridayUtc(year: number, month: number): number {
  const firstOfMonth = daysFromCivil(year, month, 1);
  const weekday = weekdayFromDays(firstOfMonth);
  const toFriday = (1 + 7 - weekday) % 7; // 0 when the 1st IS a Friday
  return (firstOfMonth + toFriday) * SECONDS_PER_DAY;
}

export interface SeasonWindow {
  /** Monotonic season number; matches the backend's numbering. */
  number: number;
  /** Unix seconds — first Friday of the month, 00:00 UTC. */
  startsAt: number;
  /** Unix seconds — first Friday of the NEXT month, 00:00 UTC. */
  endsAt: number;
}

/** The season containing `when` (unix seconds). Port of `cs::season_for`. */
export function seasonForTimestamp(when: number): SeasonWindow {
  // Floor `when` into whole days, then civil_from_days (Hinnant) back to a date.
  let days = Math.floor(when / SECONDS_PER_DAY);
  const z = days + 719468;
  const era = Math.floor((z >= 0 ? z : z - 146096) / 146097);
  const doe = z - era * 146097;
  const yoe = Math.floor(
    (doe - Math.floor(doe / 1460) + Math.floor(doe / 36524) - Math.floor(doe / 146096)) / 365,
  );
  let y = yoe + era * 400;
  const doy = doe - (365 * yoe + Math.floor(yoe / 4) - Math.floor(yoe / 100));
  const mp = Math.floor((5 * doy + 2) / 153);
  const m = mp + (mp < 10 ? 3 : -9);
  y += m <= 2 ? 1 : 0;

  let year = y;
  let month = m;

  // Before this month's first Friday, the live season is the previous month's.
  if (when < firstFridayUtc(year, month)) {
    if (month === 1) {
      month = 12;
      year -= 1;
    } else {
      month -= 1;
    }
  }

  let nextYear = year;
  let nextMonth = month + 1;
  if (nextMonth > 12) {
    nextMonth = 1;
    nextYear += 1;
  }

  return {
    number: (year - 2026) * 12 + month,
    startsAt: firstFridayUtc(year, month),
    endsAt: firstFridayUtc(nextYear, nextMonth),
  };
}

/** The season number for a moment in time (unix seconds). */
export function seasonNumberForTimestamp(when: number): number {
  return seasonForTimestamp(when).number;
}

/**
 * The window a season number covers. Port of `cs::season_window_for_number`.
 *
 * The inverse of seasonForTimestamp, and what lets a season picker date a
 * season the player is no longer in without asking the host for something it
 * can already derive. A number at or below zero is not a season this project
 * has ever issued and yields a zeroed window rather than walking into 2025.
 */
export function seasonWindowForNumber(seasonNumber: number): SeasonWindow {
  if (seasonNumber <= 0) {
    return { number: 0, startsAt: 0, endsAt: 0 };
  }
  const zeroBased = seasonNumber - 1;
  const year = 2026 + Math.floor(zeroBased / 12);
  const month = (zeroBased % 12) + 1;
  const nextYear = month === 12 ? year + 1 : year;
  const nextMonth = month === 12 ? 1 : month + 1;
  return {
    number: seasonNumber,
    startsAt: firstFridayUtc(year, month),
    endsAt: firstFridayUtc(nextYear, nextMonth),
  };
}

/** True for any season before the numbered ladder began — the "Beta" era. */
export function isBetaSeason(seasonNumber: number): boolean {
  return seasonNumber < FIRST_NUMBERED_SEASON;
}

/** The number a player sees: 1 for the launch season, counting up from there. */
export function seasonDisplayNumber(seasonNumber: number): number {
  return seasonNumber - FIRST_NUMBERED_SEASON + 1;
}

/** The bare label: "Beta", or "1", "2", ... */
export function seasonLabel(seasonNumber: number): string {
  return isBetaSeason(seasonNumber) ? 'Beta' : String(seasonDisplayNumber(seasonNumber));
}

/** The full name as shown to players: "Season Beta", "Season 1", ... */
export function seasonName(seasonNumber: number): string {
  return `Season ${seasonLabel(seasonNumber)}`;
}

/** seasonLabel, translated: "Beta" comes from the catalogue. */
export function seasonLabelT(seasonNumber: number, t: (key: MessageKey) => string): string {
  return isBetaSeason(seasonNumber) ? t('tm.season.beta') : String(seasonDisplayNumber(seasonNumber));
}

/** seasonName, translated: "Season Beta", "Season 1", ... in the player's language. */
export function seasonNameT(seasonNumber: number, t: (key: MessageKey) => string): string {
  if (seasonNumber === YEAR_2026) return '2026';
  return isBetaSeason(seasonNumber)
    ? t('tm.season.betaName')
    : t('tm.season.name').replace('{n}', String(seasonDisplayNumber(seasonNumber)));
}

/**
 * 23 Dec 2026, Your 2026: the Stats page's "2026" choice, the calendar year in
 * UK time, the same window as the year card (year_card.hpp). Not a season, so
 * it is a value no season can have.
 */
export const YEAR_2026 = -2026;
export const YEAR_2026_FROM = 1767225600;
export const YEAR_2026_TO = 1798761600;

/** What elo/season-stats is asked for a picker value. */
export function seasonStatsScope(season: number): { season: number; year?: number } {
  return season === YEAR_2026 ? { season: 0, year: 2026 } : { season: season > 0 ? season : 0 };
}
