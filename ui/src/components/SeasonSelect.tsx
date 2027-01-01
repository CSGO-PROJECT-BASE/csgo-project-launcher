import { useId, useMemo } from 'react';

import { useT } from '../i18n/i18n';
import { YEAR_2026, seasonNameT, seasonWindowForNumber } from '../season';
import { Select } from './Select';
import './SeasonSelect.css';

/**
 * The season picker, shared by the profile's stats and by the ladder.
 *
 * The launcher's Select, like every other picker -- the wallet currency, the
 * locale, the inventory sort: keyboard-navigable, never clipped by a panel,
 * and drawn in the launcher's own style rather than the platform's. The
 * season's dates go in the option's hint column, so the list reads as a table
 * rather than one long label per row.
 *
 * THE VALUE IS THE INTERNAL SEASON NUMBER, never the displayed one. "Season 1"
 * is internal season 9 (see season.ts); putting the display number on the wire
 * is how a page ends up asking the host for a season nobody ever played. The
 * label comes from seasonName(), so the picker, the profile chart's season
 * dividers and the shop countdown all name a season identically.
 */

/** The value meaning "not narrowed to a season" -- every season at once. */
export const ALL_SEASONS = 0;

/** "6 Feb - 6 Mar", the window a season covered. Derived, never fetched. */
function windowLabel(seasonNumber: number): string {
  const window = seasonWindowForNumber(seasonNumber);
  if (window.startsAt === 0) return '';
  const format = (at: number) =>
    new Date(at * 1000).toLocaleDateString(undefined, { day: 'numeric', month: 'short' });
  // endsAt is the NEXT season's first Friday, i.e. exclusive -- the last day
  // this season was live is the one before it.
  return `${format(window.startsAt)} - ${format(window.endsAt - 86400)}`;
}

export function SeasonSelect({
  label,
  seasons,
  value,
  onChange,
  allLabel,
  disabled = false,
  withYear = false,
}: {
  /** The overline above the control. */
  label: string;
  /** Internal season numbers the host says have data, in any order. */
  seasons: readonly number[];
  value: number;
  onChange: (season: number) => void;
  allLabel?: string;
  disabled?: boolean;
  /** 23 Dec 2026: also offer "2026", the calendar year (the Stats page). */
  withYear?: boolean;
}) {
  const id = useId();
  const t = useT();

  // Newest first: the season somebody wants is almost always the one that just
  // ended or the one running now, and it should not be at the bottom of the
  // list. The host sends them oldest-first because that is the order it walks
  // the table in, which is a fact about the query rather than about the page.
  //
  // A currently-selected season is kept in the list even if the host stopped
  // reporting it, so the control can never show a blank value.
  const options = useMemo(() => {
    const unique = new Set(seasons.filter((season) => season > 0));
    if (value > 0) unique.add(value);
    return [...unique].sort((a, b) => b - a);
  }, [seasons, value]);

  return (
    <label className="season-select" htmlFor={id}>
      <span className="overline season-select__label">{label}</span>
      <Select
        id={id}
        className="season-select__input"
        value={String(value)}
        disabled={disabled || options.length === 0}
        aria-label={label}
        onChange={(next) => onChange(Number(next))}
        options={[
          { value: String(ALL_SEASONS), label: allLabel ?? t('tm.season.all') },
          ...(withYear
            ? [
                {
                  value: String(YEAR_2026),
                  label: '2026',
                  hint: `${new Date(Date.UTC(2026, 0, 1)).toLocaleDateString(undefined, { day: 'numeric', month: 'short', timeZone: 'UTC' })} - ${new Date(Date.UTC(2026, 11, 31)).toLocaleDateString(undefined, { day: 'numeric', month: 'short', timeZone: 'UTC' })}`,
                },
              ]
            : []),
          ...options.map((season) => ({
            value: String(season),
            label: seasonNameT(season, t),
            hint: windowLabel(season) || undefined,
          })),
        ]}
      />
    </label>
  );
}
