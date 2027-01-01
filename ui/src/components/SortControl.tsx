import { Select } from './Select';
import { useI18n } from '../i18n/i18n';
import { NATURAL_DIR, SORT_LABELS, directionLabel } from '../inventorySort';
import type { SortChoice, SortDir, SortField } from '../inventorySort';
import './SortControl.css';

/**
 * "Sort by [Value v] [↓ High to low]" (16 Dec 2026).
 *
 * Two joined controls: the picker says WHAT the list is sorted by, the button
 * beside it says WHICH WAY and flips it. The button's words follow the field
 * (A to Z for a name, Newest first for the date, High to low for a number)
 * so it always reads as plain English. Picking a new field starts it the way
 * that field is normally wanted (cheapest float first, dearest value first),
 * and `defaults` lets a list change that (the trade-up picker wants the
 * cheapest skins at the top).
 */
export function SortControl({
  value,
  fields,
  onChange,
  defaults,
  className,
}: {
  value: SortChoice;
  fields: readonly SortField[];
  onChange: (next: SortChoice) => void;
  defaults?: Partial<Record<SortField, SortDir>>;
  className?: string;
}) {
  const { t } = useI18n();
  const options = fields.map((field) => ({ value: field, label: t(SORT_LABELS[field]) }));
  const flipped = value.dir === 'asc';
  return (
    <div className={`sortctl${className ? ` ${className}` : ''}`} role="group" aria-label={t('itm.sort.label')}>
      <span className="sortctl__label" aria-hidden="true">{t('itm.sort.by')}</span>
      <Select
        className="sortctl__field"
        value={value.by}
        options={options}
        onChange={(next) => {
          const by = next as SortField;
          onChange({ by, dir: defaults?.[by] ?? NATURAL_DIR[by] });
        }}
        aria-label={t('itm.sort.by')}
      />
      <button
        type="button"
        className="sortctl__dir"
        onClick={() => onChange({ ...value, dir: flipped ? 'desc' : 'asc' })}
        title={t('itm.sort.flip')}
        aria-label={`${t('itm.sort.flip')}: ${t(directionLabel(value.by, value.dir))}`}
      >
        <svg
          className={`sortctl__arrow${flipped ? ' sortctl__arrow--up' : ''}`}
          width="14"
          height="14"
          viewBox="0 0 14 14"
          aria-hidden="true"
          focusable="false"
        >
          <path
            d="M7 2.5v9M3.5 8 7 11.5 10.5 8"
            fill="none"
            stroke="currentColor"
            strokeWidth="1.7"
            strokeLinecap="round"
            strokeLinejoin="round"
          />
        </svg>
        <span key={`${value.by}-${value.dir}`} className="sortctl__dir-text">
          {t(directionLabel(value.by, value.dir))}
        </span>
      </button>
    </div>
  );
}
