import { useEffect, useMemo, useRef, useState } from 'react';

import { Button } from './Button';
import { useI18n, useT } from '../i18n/i18n';
import { blocksToLocalCells, cellIndex, hourLabel } from './weekGrid';
import type { MajorRange, TeamAvailabilityBlock } from '../bridge/types';
import './WeekGrid.css';

/**
 * The Major's calendar (10 Nov 2026): one row per day the Major is played,
 * 24 hours across, in the viewer's own local time. The captain paints the
 * hours the team can play; the host puts each match where two teams' hours
 * overlap. Hours before the Major starts or after its last day are greyed
 * out and cannot be ticked.
 *
 * Painting works like the weekly Availability grid: press to set (or clear),
 * drag to paint, Save to send. "Fill in from our weekly times" ticks every
 * hour the team's weekly Availability already covers.
 */

/** Local midnight of the day `seconds` falls on, as a Date. */
function localDay(seconds: number): Date {
  const date = new Date(seconds * 1000);
  return new Date(date.getFullYear(), date.getMonth(), date.getDate());
}

/** The unix second an hour cell starts at: the browser's own rules handle summer time. */
function cellStart(day: Date, hour: number): number {
  return Math.floor(new Date(day.getFullYear(), day.getMonth(), day.getDate(), hour, 0, 0).getTime() / 1000);
}

function rangesToCells(ranges: MajorRange[]): Set<number> {
  const cells = new Set<number>();
  for (const range of ranges) {
    // Every whole hour inside the range (ranges are ticked in hours).
    for (let at = Math.ceil(range.start / 3600) * 3600; at + 3600 <= range.end; at += 3600) cells.add(at);
  }
  return cells;
}

function cellsToRanges(cells: Set<number>): MajorRange[] {
  const sorted = Array.from(cells).sort((a, b) => a - b);
  const ranges: MajorRange[] = [];
  for (const start of sorted) {
    const last = ranges[ranges.length - 1];
    if (last && last.end === start) last.end = start + 3600;
    else ranges.push({ start, end: start + 3600 });
  }
  return ranges;
}

export function MajorTimesGrid({
  from,
  until,
  ranges,
  editable,
  busy = false,
  weekly,
  onSave,
}: {
  /** The first moment a match can be (the times deadline). */
  from: number;
  /** The Major's last day ends here. */
  until: number;
  ranges: MajorRange[];
  editable: boolean;
  busy?: boolean;
  /** The team's weekly Availability, for "fill in"; null while unknown. */
  weekly: TeamAvailabilityBlock[] | null;
  onSave?: (ranges: MajorRange[]) => void;
}) {
  const t = useT();
  const { locale } = useI18n();
  // 10 Nov 2026 sweep: keyed on what the ranges SAY, not on the array itself.
  // The Major page reads its state again every minute and on every team
  // notice, and hands down a fresh array each time (or a fresh [] when the
  // team has none), which used to wipe hours a captain had ticked but not
  // saved yet. Now the grid is only reset when the saved hours really change.
  const rangesKey = ranges.map((range) => `${range.start}-${range.end}`).join(',');
  // eslint-disable-next-line react-hooks/exhaustive-deps
  const saved = useMemo(() => rangesToCells(ranges), [rangesKey]);
  const [cells, setCells] = useState<Set<number>>(saved);
  useEffect(() => setCells(saved), [saved]);
  const paint = useRef<{ value: boolean } | null>(null);

  useEffect(() => {
    const stop = () => {
      paint.current = null;
    };
    window.addEventListener('mouseup', stop);
    return () => window.removeEventListener('mouseup', stop);
  }, []);

  // One row per local day from the Major's first to its last.
  const days = useMemo(() => {
    const out: Date[] = [];
    if (until <= from) return out;
    const day = localDay(from);
    const last = localDay(until - 1);
    while (day.getTime() <= last.getTime() && out.length < 62) {
      out.push(new Date(day));
      day.setDate(day.getDate() + 1);
    }
    return out;
  }, [from, until]);

  const usable = (start: number) => start >= from && start + 3600 <= until;

  const setCell = (start: number, value: boolean) => {
    if (!usable(start)) return;
    setCells((current) => {
      if (current.has(start) === value) return current;
      const next = new Set(current);
      if (value) next.add(start);
      else next.delete(start);
      return next;
    });
  };

  const dirty = useMemo(() => {
    if (cells.size !== saved.size) return true;
    for (const cell of cells) if (!saved.has(cell)) return true;
    return false;
  }, [cells, saved]);

  const fillFromWeekly = () => {
    if (!weekly) return;
    const week = blocksToLocalCells(weekly);
    const next = new Set(cells);
    for (const day of days) {
      for (let hour = 0; hour < 24; hour += 1) {
        const start = cellStart(day, hour);
        const at = new Date(start * 1000);
        if (usable(start) && week.has(cellIndex(at.getDay(), at.getHours()))) next.add(start);
      }
    }
    setCells(next);
  };

  const dayLabel = (day: Date) =>
    day.toLocaleDateString(locale, { weekday: 'short', day: 'numeric', month: 'short' });

  return (
    <div className="week-grid-wrap">
      <p className="row__meta row__meta--wrap week-grid__summary">
        {cells.size === 0
          ? editable
            ? t('mj.times.emptyEditable')
            : t('mj.times.emptyView')
          : t('mj.times.hours').replace('{n}', String(cells.size))}
      </p>
      <div
        className={`week-grid week-grid--dates${editable ? ' week-grid--editable' : ''}`}
        role="grid"
        aria-label={t('mj.times.aria')}
        onMouseLeave={() => {
          paint.current = null;
        }}
      >
        <div className="week-grid__row" role="row">
          <div className="week-grid__corner" role="columnheader">
            <span className="sr-only">{t('mj.times.aria')}</span>
          </div>
          {Array.from({ length: 24 }, (_, hour) => (
            <div key={hour} className="week-grid__hour overline" role="columnheader" aria-label={hourLabel(hour)}>
              {hour % 3 === 0 ? String(hour).padStart(2, '0') : ''}
            </div>
          ))}
        </div>
        {days.map((day) => {
          const label = dayLabel(day);
          return (
            <div key={day.getTime()} className="week-grid__row" role="row">
              <div className="week-grid__day overline" role="rowheader">
                {label}
              </div>
              {Array.from({ length: 24 }, (_, hour) => {
                const start = cellStart(day, hour);
                const on = cells.has(start);
                const open = usable(start);
                return (
                  <div
                    key={start}
                    role="gridcell"
                    aria-selected={on}
                    aria-disabled={!open}
                    className={`week-grid__cell week-grid__cell--slot${on ? ' week-grid__cell--on' : ''}${
                      open ? '' : ' week-grid__cell--off'
                    }`}
                    title={`${label} ${hourLabel(hour)}–${hourLabel((hour + 1) % 24)}`}
                    onMouseDown={(event) => {
                      if (!editable || busy || !open) return;
                      event.preventDefault();
                      paint.current = { value: !on };
                      setCell(start, !on);
                    }}
                    onMouseEnter={() => {
                      if (!editable || busy || !paint.current) return;
                      setCell(start, paint.current.value);
                    }}
                  />
                );
              })}
            </div>
          );
        })}
      </div>
      {editable && (
        <div className="week-grid__tools">
          <Button variant="primary" disabled={busy || !dirty} onClick={() => onSave?.(cellsToRanges(cells))}>
            {t('mj.times.save')}
          </Button>
          <Button disabled={busy || !dirty} onClick={() => setCells(saved)}>
            {t('tm.avail.reset')}
          </Button>
          <Button disabled={busy || !weekly || weekly.length === 0} onClick={fillFromWeekly}>
            {t('mj.times.fill')}
          </Button>
          <span className="row__meta row__meta--wrap">{t('mj.times.hint')}</span>
        </div>
      )}
    </div>
  );
}
