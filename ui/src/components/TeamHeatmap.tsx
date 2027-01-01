import { Fragment, useMemo } from 'react';

import { useT } from '../i18n/i18n';
import { DAY_KEYS, cellIndex, hourLabel, mostActive, stampsToLocalCounts } from './weekGrid';
import './WeekGrid.css';

/**
 * When the team plays: a 7 x 24 heatmap of match start times over the last
 * `days` days, in the viewer's local time. One cell per weekday and hour;
 * the shade is that cell's share of the busiest cell, so a team that plays
 * every night at nine shows one bright row and a team that plays whenever
 * shows a wash.
 */
export function TeamHeatmap({ stamps, days }: { stamps: number[]; days: number }) {
  const t = useT();
  const counts = useMemo(() => stampsToLocalCounts(stamps), [stamps]);
  const max = Math.max(1, ...counts);
  const summary = useMemo(() => mostActive(counts, t), [counts, t]);

  if (stamps.length === 0) {
    return <p className="row__meta">{t('tm.heat.none').replace('{n}', String(days))}</p>;
  }

  return (
    <div className="week-grid-wrap">
      <p className="row__meta row__meta--wrap week-grid__summary">
        {t('tm.heat.mostActive')} <strong>{summary}</strong> ·{' '}
        {t('tm.heat.count').replace('{days}', String(days)).replace('{n}', String(stamps.length))}
      </p>
      <div className="week-grid" role="img" aria-label={t('tm.heat.aria')}>
        <div className="week-grid__corner" />
        {Array.from({ length: 24 }, (_, hour) => (
          <div key={hour} className="week-grid__hour overline">
            {hour % 3 === 0 ? String(hour).padStart(2, '0') : ''}
          </div>
        ))}
        {DAY_KEYS.map((key, day) => {
          const label = t(key);
          return (
            <Fragment key={day}>
              <div className="week-grid__day overline">{label}</div>
              {Array.from({ length: 24 }, (_, hour) => {
                const count = counts[cellIndex(day, hour)] ?? 0;
                return (
                  <div
                    key={`${day}-${hour}`}
                    className="week-grid__cell week-grid__cell--heat"
                    style={{ opacity: count === 0 ? undefined : 0.25 + (0.75 * count) / max }}
                    title={t('tm.heat.cellTitle').replace('{day}', label).replace('{hour}', hourLabel(hour)).replace('{n}', String(count))}
                  />
                );
              })}
            </Fragment>
          );
        })}
      </div>
    </div>
  );
}
