/**
 * The date sums behind the news panel's "Coming up" lines.
 *
 * Everything here is in UK time, because the community's release day, its
 * season dates and its busy evenings are all set in UK time, whatever time
 * zone the player's PC is in. Kept apart from the component so the sums can
 * be read (and checked) on their own.
 */

export interface UkClock {
  year: number;
  /** 1 to 12. */
  month: number;
  day: number;
  hour: number;
  minute: number;
}

/** What the clock on a wall in London says at this instant. */
export function ukClock(atMs: number): UkClock {
  const parts = new Intl.DateTimeFormat('en-GB', {
    timeZone: 'Europe/London',
    year: 'numeric',
    month: 'numeric',
    day: 'numeric',
    hour: 'numeric',
    minute: 'numeric',
    hourCycle: 'h23',
  }).formatToParts(new Date(atMs));
  const get = (type: string) => Number(parts.find((part) => part.type === type)?.value ?? '0');
  return { year: get('year'), month: get('month'), day: get('day'), hour: get('hour') % 24, minute: get('minute') };
}

/** A calendar day as a whole number, so two days can be subtracted. */
function dayNumber(year: number, month: number, day: number): number {
  return Math.floor(Date.UTC(year, month - 1, day) / 86400000);
}

/** The first Friday of a month (the day of the month, 1 to 7). */
function firstFriday(year: number, month: number): number {
  const weekday = new Date(Date.UTC(year, month - 1, 1)).getUTCDay(); // 0 = Sunday
  return 1 + ((5 - weekday + 7) % 7);
}

/**
 * The next monthly release: the first Friday of this month if it has not
 * passed yet (today counts), otherwise the first Friday of next month.
 * Returned as a UK calendar date and the whole days until it.
 */
export function nextReleaseDay(nowMs: number): { year: number; month: number; day: number; daysAway: number } {
  const now = ukClock(nowMs);
  let year = now.year;
  let month = now.month;
  let day = firstFriday(year, month);
  if (day < now.day) {
    month += 1;
    if (month > 12) {
      month = 1;
      year += 1;
    }
    day = firstFriday(year, month);
  }
  return { year, month, day, daysAway: dayNumber(year, month, day) - dayNumber(now.year, now.month, now.day) };
}

/** Whole UK calendar days from now until a moment (0 = later today). */
export function ukDaysUntil(nowMs: number, atMs: number): number {
  const a = ukClock(nowMs);
  const b = ukClock(atMs);
  return dayNumber(b.year, b.month, b.day) - dayNumber(a.year, a.month, a.day);
}

/**
 * Where the player is relative to the busy window (UK clock hours, `to` not
 * included; 22 to 2 wraps past midnight). Busy now, or minutes until it starts.
 */
export function busyWindowState(nowMs: number, fromHour: number, toHour: number): { busyNow: boolean; minutesAway: number } {
  const now = ukClock(nowMs);
  const inside =
    fromHour < toHour ? now.hour >= fromHour && now.hour < toHour : now.hour >= fromHour || now.hour < toHour;
  if (inside) return { busyNow: true, minutesAway: 0 };
  const nowMinutes = now.hour * 60 + now.minute;
  const startMinutes = fromHour * 60;
  return { busyNow: false, minutesAway: (startMinutes - nowMinutes + 1440) % 1440 };
}

/** A UK clock hour as "19:00". */
export function hourLabel(hour: number): string {
  return `${hour < 10 ? '0' : ''}${hour}:00`;
}
