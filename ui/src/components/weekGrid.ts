import type { TeamAvailabilityBlock } from '../bridge/types';
import type { MessageKey } from '../i18n/catalog';

/**
 * Shared by the activity heatmap and the availability painter: a 7 x 24
 * grid of LOCAL weekday x hour cells, with the conversions to and from the
 * host's UTC storage.
 *
 * Availability is stored as UTC blocks (day 0-6 from Sunday, minutes from
 * midnight UTC) so that two teams in two time zones compare the same
 * numbers. The page draws and paints in the viewer's local time, because
 * "we play Tuesdays after 8" is a local sentence. The conversion goes
 * through a real Date on a reference week so the browser's own zone rules
 * (offset, DST as of that week) do the arithmetic, not a hand-typed offset.
 */

/** Short weekday names, Sunday first, as catalogue keys: pass each through t(). */
export const DAY_KEYS: readonly MessageKey[] = [
  'tm.day.sun',
  'tm.day.mon',
  'tm.day.tue',
  'tm.day.wed',
  'tm.day.thu',
  'tm.day.fri',
  'tm.day.sat',
];

/** The Sunday 00:00 UTC that starts the current week. */
function referenceSundayUtc(): number {
  const now = new Date();
  const day = now.getUTCDay();
  return Date.UTC(now.getUTCFullYear(), now.getUTCMonth(), now.getUTCDate() - day);
}

/** Cell index into a 7 x 24 array. */
export function cellIndex(day: number, hour: number): number {
  return day * 24 + hour;
}

/** UTC blocks -> a set of local (day, hour) cell indexes. */
export function blocksToLocalCells(blocks: TeamAvailabilityBlock[]): Set<number> {
  const sunday = referenceSundayUtc();
  const cells = new Set<number>();
  for (const block of blocks) {
    const startHour = Math.floor(block.start / 60);
    const endHour = Math.ceil(block.end / 60);
    for (let hour = startHour; hour < endHour; hour += 1) {
      const at = new Date(sunday + (block.day * 24 + hour) * 3600 * 1000);
      cells.add(cellIndex(at.getDay(), at.getHours()));
    }
  }
  return cells;
}

/** Local cells -> UTC hour blocks (the host merges adjacent ones per day). */
export function localCellsToBlocks(cells: Set<number>): TeamAvailabilityBlock[] {
  const sunday = new Date(referenceSundayUtc());
  // The local Sunday of the reference week: walk back from the UTC one.
  const localSunday = new Date(sunday.getFullYear(), sunday.getMonth(), sunday.getDate());
  while (localSunday.getDay() !== 0) localSunday.setDate(localSunday.getDate() - 1);
  const blocks: TeamAvailabilityBlock[] = [];
  for (const cell of Array.from(cells).sort((a, b) => a - b)) {
    const day = Math.floor(cell / 24);
    const hour = cell % 24;
    const at = new Date(localSunday.getFullYear(), localSunday.getMonth(), localSunday.getDate() + day, hour, 0, 0);
    const utcDay = at.getUTCDay();
    const utcStart = at.getUTCHours() * 60 + at.getUTCMinutes();
    blocks.push({ day: utcDay, start: utcStart, end: Math.min(utcStart + 60, 1440) });
  }
  return blocks;
}

/** Unix-second stamps -> counts per local (day, hour) cell. */
export function stampsToLocalCounts(stamps: number[]): number[] {
  const counts = new Array<number>(7 * 24).fill(0);
  for (const stamp of stamps) {
    const at = new Date(stamp * 1000);
    const index = cellIndex(at.getDay(), at.getHours());
    counts[index] = (counts[index] ?? 0) + 1;
  }
  return counts;
}

export function hourLabel(hour: number): string {
  return `${String(hour).padStart(2, '0')}:00`;
}

/**
 * "Most active": the busiest three-hour window of the local day, summed
 * across the week, and the weekdays that contribute most to it.
 */
export function mostActive(counts: number[], t: (key: MessageKey) => string): string | null {
  const byHour = new Array<number>(24).fill(0);
  for (let day = 0; day < 7; day += 1) {
    for (let hour = 0; hour < 24; hour += 1) byHour[hour] = (byHour[hour] ?? 0) + (counts[cellIndex(day, hour)] ?? 0);
  }
  const total = byHour.reduce((sum, value) => sum + value, 0);
  if (total === 0) return null;
  let bestStart = 0;
  let bestSum = -1;
  for (let start = 0; start < 24; start += 1) {
    const sum = (byHour[start] ?? 0) + (byHour[(start + 1) % 24] ?? 0) + (byHour[(start + 2) % 24] ?? 0);
    if (sum > bestSum) {
      bestSum = sum;
      bestStart = start;
    }
  }
  const byDay = DAY_KEYS.map((key, day) => {
    let sum = 0;
    for (let offset = 0; offset < 3; offset += 1) sum += counts[cellIndex(day, (bestStart + offset) % 24)] ?? 0;
    return { label: t(key), sum };
  })
    .filter((entry) => entry.sum > 0)
    .sort((a, b) => b.sum - a.sum)
    .slice(0, 3)
    .map((entry) => entry.label);
  return t(byDay.length ? 'tm.heat.windowDays' : 'tm.heat.window')
    .replace('{from}', hourLabel(bestStart))
    .replace('{to}', hourLabel((bestStart + 3) % 24))
    .replace('{days}', byDay.join(', '));
}
