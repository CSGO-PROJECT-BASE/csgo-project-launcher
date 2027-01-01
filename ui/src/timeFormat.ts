/**
 * Date and time helpers shared by the admin panels.
 *
 * These were copied, word for word, into five admin panels (season window,
 * team seasons, shop admin, mission rewards, season rewards). The
 * datetime-local conversion is exactly the place a timezone mistake gets made,
 * so it now lives here once and every panel uses the same one.
 *
 * All of them work in the operator's own local time, as they always did.
 */

/** Unix seconds -> the value a datetime-local input wants, in local time. */
export function toLocalInput(seconds: number): string {
  if (!seconds) return '';
  const date = new Date(seconds * 1000);
  const pad = (value: number) => String(value).padStart(2, '0');
  return (
    `${date.getFullYear()}-${pad(date.getMonth() + 1)}-${pad(date.getDate())}` +
    `T${pad(date.getHours())}:${pad(date.getMinutes())}`
  );
}

/**
 * ...and back. A `datetime-local` value is local wall-clock text with no zone,
 * and the launcher stores an instant. 0 for anything unparseable, which the
 * launcher refuses.
 */
export function fromLocalInput(value: string): number {
  if (!value.trim()) return 0;
  const parsed = Date.parse(value);
  return Number.isNaN(parsed) ? 0 : Math.floor(parsed / 1000);
}

/** Unix seconds -> a short local date and time. Blank for "never" (0). */
export function formatWhen(seconds: number): string {
  if (!seconds) return '';
  return new Date(seconds * 1000).toLocaleString(undefined, {
    day: 'numeric',
    month: 'short',
    hour: '2-digit',
    minute: '2-digit',
  });
}

/** A window as a sentence an operator can check against a calendar. */
export function windowLine(startsAt: number, endsAt: number): string {
  const date = (seconds: number) =>
    new Date(seconds * 1000).toLocaleString(undefined, {
      weekday: 'short',
      day: 'numeric',
      month: 'short',
      year: 'numeric',
      hour: '2-digit',
      minute: '2-digit',
    });
  const days = Math.round((endsAt - startsAt) / 86400);
  return `${date(startsAt)} → ${date(endsAt)} · ${days} day${days === 1 ? '' : 's'}`;
}
