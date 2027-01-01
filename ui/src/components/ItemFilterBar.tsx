import { ITEM_SORTS, ITEM_TYPES, RARITY_ORDER, rarityLabelKey } from '../pages/itemFilters';
import type { ItemFilters, ItemSortId, ItemTypeFilter } from '../pages/itemFilters';
import { useT } from '../i18n/i18n';
import { Select } from './Select';

import './ItemFilterBar.css';

/**
 * Search, sort, type and rarity for a list of items -- the same four controls
 * on the public inventory page and on both sides of the trade composer, so a
 * player who learned one has learned the other (M39).
 */
interface ItemFilterBarProps {
  value: ItemFilters;
  onChange: (next: ItemFilters) => void;
  placeholder?: string;
  /** 'compact' fits a trade side; the full bar has room to breathe. */
  variant?: 'full' | 'compact';
}

// The row of filters above a list of items.
export function ItemFilterBar({ value, onChange, placeholder, variant = 'full' }: ItemFilterBarProps) {
  const t = useT();
  const sortOptions = ITEM_SORTS.map((option) => ({ value: option.id, label: t(option.labelKey) }));
  const typeOptions = ITEM_TYPES.map((option) => ({ value: option.id, label: t(option.labelKey) }));
  const rarityOptions = [
    { value: '', label: t('itm.filter.anyRarity') },
    ...RARITY_ORDER.map((rarity) => {
      const key = rarityLabelKey(rarity);
      return { value: rarity, label: key ? t(key) : rarity };
    }),
  ];
  const set = <K extends keyof ItemFilters>(key: K, next: ItemFilters[K]) =>
    onChange({ ...value, [key]: next });
  return (
    <div className={`ifb ifb--${variant}`}>
      <input
        className="field ifb__search"
        type="text"
        value={value.query}
        placeholder={placeholder ?? t('itm.filter.search')}
        spellCheck={false}
        autoComplete="off"
        onChange={(event) => set('query', event.target.value)}
      />
      <Select
        className="ifb__select"
        value={value.sort}
        options={sortOptions}
        aria-label={t('itm.sort.label')}
        onChange={(next) => set('sort', next as ItemSortId)}
      />
      <Select
        className="ifb__select"
        value={value.type}
        options={typeOptions}
        aria-label={t('itm.type.label')}
        onChange={(next) => set('type', next as ItemTypeFilter)}
      />
      <Select
        className="ifb__select"
        value={value.rarity}
        options={rarityOptions}
        aria-label={t('itm.sort.rarity')}
        onChange={(next) => set('rarity', next)}
      />
    </div>
  );
}
