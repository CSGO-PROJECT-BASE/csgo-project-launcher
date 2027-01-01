// A long list with a search box.

import { useEffect, useMemo, useState } from 'react';

import { bridge } from '../../bridge/bridge';
import type { SkinDatabaseChoiceList } from '../../bridge/types';
import { useT } from '../../i18n/i18n';
import { OptionRow } from '../FilterPill';

export interface Choice {
  value: string;
  label: string;
}

/** Long lists (the stickers run to thousands) draw this many and leave the rest to the search box. */
const MOST_SHOWN = 80;

/** One of the database's own lists of choices, asked for the first time its filter is opened. */
export function useChoices(list: SkinDatabaseChoiceList, wanted: boolean): { choices: Choice[] | null; failed: boolean } {
  const [choices, setChoices] = useState<Choice[] | null>(null);
  const [failed, setFailed] = useState(false);
  useEffect(() => {
    if (!wanted || choices !== null) return undefined;
    let cancelled = false;
    setFailed(false);
    bridge
      .invoke('skindb/choices', { list })
      .then((answer) => {
        if (cancelled) return;
        if (answer.problem === '') setChoices(answer.choices);
        else setFailed(true);
      })
      .catch(() => {
        if (!cancelled) setFailed(true);
      });
    return () => {
      cancelled = true;
    };
  }, [list, wanted, choices]);
  return { choices, failed };
}

/** A find box over a list where one thing is picked; picking it again lets it go. */
export function ChoiceList({
  choices,
  failed,
  value,
  onPick,
  placeholder,
}: {
  choices: Choice[] | null;
  failed: boolean;
  value: string;
  onPick: (value: string) => void;
  placeholder: string;
}) {
  const t = useT();
  const [find, setFind] = useState('');
  const shown = useMemo(() => {
    const words = find.trim().toLowerCase().split(/\s+/).filter(Boolean);
    const found = (choices ?? []).filter((choice) => {
      const label = choice.label.toLowerCase();
      return words.every((word) => label.includes(word));
    });
    // The picked one stays on top, so it is never lost down the list.
    const rows = [...found.filter((choice) => choice.value === value), ...found.filter((choice) => choice.value !== value)];
    return { total: found.length, rows: rows.slice(0, MOST_SHOWN) };
  }, [choices, find, value]);

  if (failed) return <p className="fbar__warn">{t('skindb.choicesFailed')}</p>;
  if (choices === null) return <span className="fbar__spinner" role="status" aria-label={t('skindb.loading')} />;
  return (
    <>
      <div className="fbar__find">
        <svg width="13" height="13" viewBox="0 0 14 14" aria-hidden="true" focusable="false">
          <circle cx="6" cy="6" r="4.2" fill="none" stroke="currentColor" strokeWidth="1.6" />
          <path d="M9.2 9.2 12.5 12.5" stroke="currentColor" strokeWidth="1.6" strokeLinecap="round" />
        </svg>
        <input
          className="fbar__find-input"
          value={find}
          placeholder={placeholder}
          aria-label={placeholder}
          spellCheck={false}
          autoComplete="off"
          autoFocus
          onChange={(event) => setFind(event.target.value)}
        />
      </div>
      <div className="fbar__list fbar__list--scroll">
        {shown.rows.map((choice) => (
          <OptionRow
            key={choice.value}
            radio
            on={choice.value === value}
            onClick={() => onPick(choice.value === value ? '' : choice.value)}
          >
            {choice.label}
          </OptionRow>
        ))}
        {shown.rows.length === 0 && <p className="fbar__empty">{t('skindb.nothingFound')}</p>}
        {shown.total > shown.rows.length && (
          <p className="fbar__empty">
            {t('skindb.moreChoices').replace('{n}', (shown.total - shown.rows.length).toLocaleString())}
          </p>
        )}
      </div>
    </>
  );
}
