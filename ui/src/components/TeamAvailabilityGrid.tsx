import { useEffect, useMemo, useRef, useState } from 'react';

import { Button } from './Button';
import { useT } from '../i18n/i18n';
import { DAY_KEYS, blocksToLocalCells, cellIndex, hourLabel, localCellsToBlocks } from './weekGrid';
import type { TeamAvailabilityBlock } from '../bridge/types';
import './WeekGrid.css';

/**
 * The team's weekly availability as a paintable 7 x 24 grid, in the
 * viewer's local time.
 *
 * Painting: press on a cell to set it (or clear it, if it was set), drag to
 * paint the same value across cells, release to stop. Nothing is sent until
 * Save; Reset drops the unsaved strokes. The grid is shown to anyone who
 * can see the team -- it is how the Major scheduler and other teams learn
 * when this one can play -- but only the owner and managers can edit it,
 * which is what `editable` says and the host enforces regardless.
 */
export function TeamAvailabilityGrid({
  blocks,
  editable,
  busy = false,
  onSave,
}: {
  /** UTC blocks as the host stores them. */
  blocks: TeamAvailabilityBlock[];
  editable: boolean;
  busy?: boolean;
  onSave?: (blocks: TeamAvailabilityBlock[]) => void;
}) {
  const t = useT();
  const saved = useMemo(() => blocksToLocalCells(blocks), [blocks]);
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

  const setCell = (index: number, value: boolean) => {
    setCells((current) => {
      if (current.has(index) === value) return current;
      const next = new Set(current);
      if (value) next.add(index);
      else next.delete(index);
      return next;
    });
  };

  const dirty = useMemo(() => {
    if (cells.size !== saved.size) return true;
    for (const cell of cells) if (!saved.has(cell)) return true;
    return false;
  }, [cells, saved]);

  const hours = cells.size;

  return (
    <div className="week-grid-wrap">
      <p className="row__meta row__meta--wrap week-grid__summary">
        {hours === 0
          ? editable
            ? t('tm.avail.emptyEditable')
            : t('tm.avail.emptyView')
          : hours === 1
            ? t('tm.avail.hours.one')
            : t('tm.avail.hours.other').replace('{n}', String(hours))}
      </p>
      <div
        className={`week-grid${editable ? ' week-grid--editable' : ''}`}
        role="grid"
        aria-label={t('tm.avail.aria')}
        onMouseLeave={() => {
          paint.current = null;
        }}
      >
        {/* Rows are `display: contents` (WeekGrid.css), so the grid's own
            columns still place every cell; they exist for screen readers,
            which need a grid's cells inside rows. */}
        <div className="week-grid__row" role="row">
          <div className="week-grid__corner" role="columnheader">
            <span className="sr-only">{t('tm.avail.aria')}</span>
          </div>
          {Array.from({ length: 24 }, (_, hour) => (
            <div key={hour} className="week-grid__hour overline" role="columnheader" aria-label={hourLabel(hour)}>
              {hour % 3 === 0 ? String(hour).padStart(2, '0') : ''}
            </div>
          ))}
        </div>
        {DAY_KEYS.map((key, day) => {
          const label = t(key);
          return (
            <div key={day} className="week-grid__row" role="row">
              <div className="week-grid__day overline" role="rowheader">{label}</div>
              {Array.from({ length: 24 }, (_, hour) => {
                const index = cellIndex(day, hour);
                const on = cells.has(index);
                return (
                  <div
                    key={index}
                    role="gridcell"
                    aria-selected={on}
                    className={`week-grid__cell week-grid__cell--slot${on ? ' week-grid__cell--on' : ''}`}
                    title={`${label} ${hourLabel(hour)}–${hourLabel((hour + 1) % 24)}`}
                    onMouseDown={(event) => {
                      if (!editable || busy) return;
                      event.preventDefault();
                      paint.current = { value: !on };
                      setCell(index, !on);
                    }}
                    onMouseEnter={() => {
                      if (!editable || busy || !paint.current) return;
                      setCell(index, paint.current.value);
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
          <Button
            variant="primary"
            disabled={busy || !dirty}
            onClick={() => onSave?.(localCellsToBlocks(cells))}
          >
            {t('tm.avail.save')}
          </Button>
          <Button disabled={busy || !dirty} onClick={() => setCells(saved)}>
            {t('tm.avail.reset')}
          </Button>
          <span className="row__meta row__meta--wrap">{t('tm.avail.hint')}</span>
        </div>
      )}
    </div>
  );
}
