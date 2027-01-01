import { useCallback, useEffect, useMemo, useState } from 'react';
import type { ReactNode } from 'react';

import { bridge } from '../bridge/bridge';
/** What the facets are counted from: the grid's rows, or anything shaped like them. */
export interface FacetItem {
  rarity: string;
  collection?: string;
}
import { useI18n } from '../i18n/i18n';
import { ITEM_TYPES, RARITY_ORDER, rarityLabelKey } from '../pages/itemFilters';
import type { ItemTypeFilter } from '../pages/itemFilters';
import { typedUnitsOrNaN } from '../typedMoney';
import { WEAR_BUCKETS } from '../wear';
import { FilterPill, OptionRow, RangeInputs, Tick } from './FilterPill';
import { MoneyRead, unitsFormat } from './MoneyRead';
import './InventoryFilterBar.css';

/**
 * 16 Dec 2026: the fold-down panel (every filter laid out at once, a wall of
 * chips, boxes and checkboxes) is replaced by a FILTER BAR: one row of pills,
 * Type, Rarity, Float, Price, Collection, Padlock (and Equipped on the
 * Inventory), each opening its own small pop-out with just that filter. A
 * pill that is in use turns blue and says what it is set to ("Covert +1",
 * "0.00 to 0.07", "Under £5") with an x to drop it, and Clear all sits at
 * the end. Float has the five wear names to click as well as exact numbers,
 * and Price has quick ranges as well as exact numbers.
 *
 * The rules below are unchanged from the first version:
 *
 * The Inventory page's standing filter (18 Oct 2026): a panel that folds
 * down under the toolbar and narrows the GRID -- and keeps narrowing it as
 * items come and go -- by the same type, rarity, float, price and collection
 * filters Clear inventory and Select by filter use, plus the padlock. The
 * name filter is the search box above it.
 *
 * Matching is the launcher's (`inventory/clear-by` with `select`), so the
 * three agree exactly about what a "Covert under £5" is, and the price range
 * is typed in the display currency like everywhere else. The answer is a set
 * of item ids the grid keeps; the padlock is the one filter applied here,
 * because the grid's own rows already say it.
 *
 * The filters live with the page (and in localStorage), so folding the panel
 * up keeps them in force.
 */

export type FilterTypeId = Exclude<ItemTypeFilter, 'all'>;

export interface InventoryFilters {
  /** Empty = every type. */
  types: FilterTypeId[];
  /** Empty = every rarity. */
  rarities: string[];
  /** Empty = every collection. */
  collections: string[];
  floatMin: string;
  floatMax: string;
  priceMin: string;
  priceMax: string;
  locked: 'any' | 'locked' | 'unlocked';
}

export const NO_FILTERS: InventoryFilters = {
  types: [],
  rarities: [],
  collections: [],
  floatMin: '',
  floatMax: '',
  priceMin: '',
  priceMax: '',
  locked: 'any',
};

const STORAGE_KEY = 'cs.inventory.filters';

export function readStoredFilters(storageKey: string = STORAGE_KEY): InventoryFilters {
  try {
    const raw = window.localStorage.getItem(storageKey);
    if (!raw) return NO_FILTERS;
    const parsed = JSON.parse(raw) as Partial<InventoryFilters>;
    return {
      ...NO_FILTERS,
      ...parsed,
      types: Array.isArray(parsed.types) ? parsed.types : [],
      rarities: Array.isArray(parsed.rarities) ? parsed.rarities : [],
      collections: Array.isArray(parsed.collections) ? parsed.collections : [],
    };
  } catch {
    return NO_FILTERS;
  }
}

export function storeFilters(filters: InventoryFilters, storageKey: string = STORAGE_KEY): void {
  try {
    window.localStorage.setItem(storageKey, JSON.stringify(filters));
  } catch {
    // storage unavailable: the filters last as long as the page
  }
}

/** How many separate filters are in force (for the toggle's badge). */
export function activeFilterCount(filters: InventoryFilters): number {
  let n = 0;
  if (filters.types.length > 0) n += 1;
  if (filters.rarities.length > 0) n += 1;
  if (filters.collections.length > 0) n += 1;
  if (filters.floatMin.trim() !== '' || filters.floatMax.trim() !== '') n += 1;
  if (filters.priceMin.trim() !== '' || filters.priceMax.trim() !== '') n += 1;
  if (filters.locked !== 'any') n += 1;
  return n;
}

function parseNumber(text: string): number | null {
  if (text.trim() === '') return null;
  const value = Number(text.replace(',', '.'));
  return Number.isFinite(value) && value >= 0 ? value : Number.NaN;
}

/** The ranges make sense (no minimum above its maximum, no float above 1). */
export function filtersValid(filters: InventoryFilters, currency = 'USD'): boolean {
  const fMin = parseNumber(filters.floatMin);
  const fMax = parseNumber(filters.floatMax);
  const pMin = typedUnitsOrNaN(filters.priceMin, '', currency);
  const pMax = typedUnitsOrNaN(filters.priceMax, '', currency);
  return (
    ![fMin, fMax, pMin, pMax].some((v) => v !== null && Number.isNaN(v)) &&
    (fMin === null || fMin <= 1) &&
    (fMax === null || fMax <= 1) &&
    (fMin === null || fMax === null || fMin <= fMax) &&
    (pMin === null || pMax === null || pMin <= pMax)
  );
}

/**
 * The grid's filter: the ids that match, or null when nothing beyond the
 * padlock is set (no launcher round trip needed). Re-asked a beat after any
 * change and whenever the inventory itself changes.
 */
export function useInventoryFilterMatches(
  filters: InventoryFilters,
  items: readonly unknown[],
  currency: string,
): { matches: ReadonlySet<number> | null; working: boolean } {
  const [matches, setMatches] = useState<ReadonlySet<number> | null>(null);
  const [working, setWorking] = useState(false);
  const native =
    filters.types.length > 0 ||
    filters.rarities.length > 0 ||
    filters.collections.length > 0 ||
    filters.floatMin.trim() !== '' ||
    filters.floatMax.trim() !== '' ||
    filters.priceMin.trim() !== '' ||
    filters.priceMax.trim() !== '';
  const valid = filtersValid(filters, currency);
  const request = JSON.stringify({
    types: filters.types,
    rarities: filters.rarities,
    collections: filters.collections,
    floatMin: parseNumber(filters.floatMin) ?? 0,
    floatMax: parseNumber(filters.floatMax) ?? 1,
    priceMin: typedUnitsOrNaN(filters.priceMin, '', currency) ?? 0,
    priceMax: typedUnitsOrNaN(filters.priceMax, '', currency) ?? 0,
    currency,
    includeUnpriced: false,
    query: '',
    dryRun: true,
    select: true,
    skipLocked: false,
    includeUnits: true,
  });
  useEffect(() => {
    if (!native || !valid) {
      setMatches(null);
      setWorking(false);
      return undefined;
    }
    let cancelled = false;
    setWorking(true);
    const timer = window.setTimeout(() => {
      bridge
        .invoke('inventory/clear-by', JSON.parse(request))
        .then((result) => {
          if (!cancelled) setMatches(new Set(result.itemIds ?? []));
        })
        .catch(() => {
          // A filter the launcher could not run shows everything rather than nothing.
          if (!cancelled) setMatches(null);
        })
        .finally(() => {
          if (!cancelled) setWorking(false);
        });
    }, 250);
    return () => {
      cancelled = true;
      window.clearTimeout(timer);
    };
  }, [request, native, valid, items]);
  return { matches: native && valid ? matches : null, working };
}

// ---------------------------------------------------------------------------
// The filter bar (16 Dec 2026)
// ---------------------------------------------------------------------------

type PillId = 'types' | 'rarities' | 'float' | 'price' | 'collections' | 'locked';

/** Quick price ranges, in the display currency. */
const PRICE_PRESETS: { min: string; max: string }[] = [
  { min: '', max: '1' },
  { min: '1', max: '10' },
  { min: '10', max: '100' },
  { min: '100', max: '1000' },
  { min: '1000', max: '' },
];

const RARITY_SWATCH: Record<string, string> = {
  Consumer: 'var(--rarity-consumer)',
  Industrial: 'var(--rarity-industrial)',
  'Mil-Spec': 'var(--rarity-milspec)',
  Restricted: 'var(--rarity-restricted)',
  Classified: 'var(--rarity-classified)',
  Covert: 'var(--rarity-covert)',
  Contraband: 'var(--rarity-contraband)',
  Gold: 'var(--rarity-gold)',
};

function trimNumber(text: string): string {
  const value = parseNumber(text);
  if (value === null || Number.isNaN(value)) return text.trim();
  return String(value);
}

/** "0.00 to 0.07" style float text for a pill. */
function floatText(value: string, fallback: string): string {
  const n = parseNumber(value);
  if (n === null || Number.isNaN(n)) return fallback;
  return n.toFixed(n !== 0 && n < 0.01 ? 4 : 2);
}

function moneyText(symbol: string, value: string): string {
  const n = typedUnitsOrNaN(value, symbol, 'USD');
  if (n === null || Number.isNaN(n)) return value;
  return `${symbol}${n.toLocaleString(undefined, { maximumFractionDigits: 2 })}`;
}

/** Which wear names a float range covers exactly, as a first and last index. */
function wearSpan(filters: InventoryFilters): { first: number; last: number } | null {
  const min = parseNumber(filters.floatMin);
  const max = parseNumber(filters.floatMax);
  if ((min === null && max === null) || Number.isNaN(min) || Number.isNaN(max)) return null;
  const lo = min ?? 0;
  const hi = max ?? 1;
  const first = WEAR_BUCKETS.findIndex((b) => Math.abs(b.min - lo) < 1e-6);
  const last = WEAR_BUCKETS.findIndex((b) => Math.abs(b.max - hi) < 1e-6);
  if (first < 0 || last < 0 || last < first) return null;
  return { first, last };
}

export function InventoryFilterBar({
  filters,
  onChange,
  items,
  currency,
  symbol,
  working,
  sections = {},
  equippedOnly,
  onEquippedOnly,
}: {
  filters: InventoryFilters;
  onChange: (next: InventoryFilters) => void;
  /** The grid's rows: the counts in the pop-outs are read from these. */
  items: readonly FacetItem[];
  /**
   * Which pills to draw (all by default). The trade-up picker hides type,
   * rarity and padlock: it has its own rarity and StatTrak pickers, and only
   * unlocked skins are offered there anyway.
   */
  sections?: { types?: boolean; rarities?: boolean; locked?: boolean };
  currency: string;
  symbol: string;
  working: boolean;
  /** The Inventory's "Equipped" switch, drawn as the last pill when given. */
  equippedOnly?: boolean;
  onEquippedOnly?: (on: boolean) => void;
}) {
  const { t } = useI18n();
  const [openPill, setOpenPill] = useState<PillId | null>(null);
  const [collectionQuery, setCollectionQuery] = useState('');
  const close = useCallback(() => setOpenPill(null), []);
  const set = <K extends keyof InventoryFilters>(key: K, value: InventoryFilters[K]) =>
    onChange({ ...filters, [key]: value });
  const toggle = (list: string[], value: string) =>
    list.includes(value) ? list.filter((entry) => entry !== value) : [...list, value];

  const rarityFacet = useMemo(() => {
    const counts = new Map<string, number>();
    for (const item of items) counts.set(item.rarity, (counts.get(item.rarity) ?? 0) + 1);
    const order = [...RARITY_ORDER];
    return [...counts.entries()]
      .sort((a, b) => order.indexOf(b[0]) - order.indexOf(a[0]))
      .map(([rarity, count]) => ({ rarity, count }));
  }, [items]);
  const collectionFacet = useMemo(() => {
    const counts = new Map<string, number>();
    for (const item of items) {
      if (item.collection) counts.set(item.collection, (counts.get(item.collection) ?? 0) + 1);
    }
    return [...counts.entries()].sort((a, b) => a[0].localeCompare(b[0])).map(([name, count]) => ({ name, count }));
  }, [items]);
  const needle = collectionQuery.trim().toLowerCase();
  const shownCollections = collectionFacet
    .filter((f) => needle === '' || f.name.toLowerCase().includes(needle))
    // The ticked ones stay on top, so they are never lost down the list.
    .sort((a, b) => Number(filters.collections.includes(b.name)) - Number(filters.collections.includes(a.name)));

  const valid = filtersValid(filters, currency);
  const anyActive = activeFilterCount(filters) > 0 || equippedOnly === true;
  const rarityName = (rarity: string) => {
    const key = rarityLabelKey(rarity);
    return key ? t(key) : rarity;
  };
  const listSummary = (names: string[]): string | null => {
    if (names.length === 0) return null;
    const first = names[0] ?? '';
    return names.length === 1 ? first : `${first} +${names.length - 1}`;
  };

  // ---- what each pill says when it is in use ----
  const typeSummary = listSummary(
    filters.types.map((id) => {
      const type = ITEM_TYPES.find((entry) => entry.id === id);
      return type ? t(type.labelKey) : id;
    }),
  );
  const raritySummary = listSummary(
    [...filters.rarities].sort((a, b) => RARITY_ORDER.indexOf(b) - RARITY_ORDER.indexOf(a)).map(rarityName),
  );
  const span = wearSpan(filters);
  const floatActive = filters.floatMin.trim() !== '' || filters.floatMax.trim() !== '';
  const floatSummary = !floatActive
    ? null
    : span
      ? span.first === span.last
        ? (WEAR_BUCKETS[span.first]?.short ?? '')
        : `${WEAR_BUCKETS[span.first]?.short ?? ''} – ${WEAR_BUCKETS[span.last]?.short ?? ''}`
      : `${floatText(filters.floatMin, '0.00')} – ${floatText(filters.floatMax, '1.00')}`;
  const priceActive = filters.priceMin.trim() !== '' || filters.priceMax.trim() !== '';
  const priceSummary = !priceActive
    ? null
    : filters.priceMin.trim() === ''
      ? t('itm.flt.under').replace('{v}', moneyText(symbol, filters.priceMax))
      : filters.priceMax.trim() === ''
        ? t('itm.flt.over').replace('{v}', moneyText(symbol, filters.priceMin))
        : `${moneyText(symbol, filters.priceMin)} – ${moneyText(symbol, filters.priceMax)}`;
  const collectionSummary =
    filters.collections.length === 0
      ? null
      : filters.collections.length === 1
        ? (filters.collections[0] ?? '').replace(/^The\s+/u, '').replace(/\s+Collection$/u, '')
        : t('itm.flt.nCollections').replace('{n}', String(filters.collections.length));
  const lockedSummary =
    filters.locked === 'locked' ? t('itm.flt.lockedOnly') : filters.locked === 'unlocked' ? t('itm.flt.unlockedOnly') : null;

  // ---- the wear names ----
  const clickWear = (index: number) => {
    const bucket = WEAR_BUCKETS[index];
    if (!bucket) return;
    let first = index;
    let last = index;
    if (span) {
      if (span.first === index && span.last === index) {
        onChange({ ...filters, floatMin: '', floatMax: '' });
        return;
      }
      if (index < span.first || index > span.last) {
        // Outside the run: stretch it to reach this one.
        first = Math.min(span.first, index);
        last = Math.max(span.last, index);
      }
    }
    const from = WEAR_BUCKETS[first];
    const to = WEAR_BUCKETS[last];
    if (!from || !to) return;
    onChange({ ...filters, floatMin: String(from.min), floatMax: String(to.max) });
  };
  const fMin = parseNumber(filters.floatMin);
  const fMax = parseNumber(filters.floatMax);
  const trackLo = fMin === null || Number.isNaN(fMin) ? 0 : Math.min(1, fMin);
  const trackHi = fMax === null || Number.isNaN(fMax) ? 1 : Math.min(1, fMax);

  const pill = (
    id: PillId,
    label: string,
    summary: string | null,
    onClear: () => void,
    children: ReactNode,
    wide?: boolean,
  ) => (
    <FilterPill
      id={id}
      label={label}
      summary={summary}
      active={summary !== null}
      open={openPill === id}
      onOpen={setOpenPill}
      onClose={close}
      onClear={onClear}
      clearLabel={t('itm.flt.clearOne')}
      wide={wide}
    >
      {children}
    </FilterPill>
  );

  return (
    <div className="fbar" role="toolbar" aria-label={t('itm.flt.button')}>
      <span className="fbar__lead" aria-hidden="true">
        <svg width="14" height="14" viewBox="0 0 14 14" focusable="false">
          <path d="M1.5 3h11M3.5 7h7M5.5 11h3" stroke="currentColor" strokeWidth="1.7" strokeLinecap="round" />
        </svg>
      </span>

      {sections.types !== false &&
        pill('types', t('itm.flt.type'), typeSummary, () => set('types', []), (
          <div className="fbar__list">
            {ITEM_TYPES.filter((type) => type.id !== 'all').map((type) => {
              const typeId = type.id as FilterTypeId;
              return (
                <OptionRow
                  key={typeId}
                  on={filters.types.includes(typeId)}
                  onClick={() => set('types', toggle(filters.types, typeId) as FilterTypeId[])}
                >
                  {t(type.labelKey)}
                </OptionRow>
              );
            })}
          </div>
        ))}

      {sections.rarities !== false &&
        pill('rarities', t('itm.flt.rarity'), raritySummary, () => set('rarities', []), (
          <div className="fbar__list">
            {rarityFacet.map((f) => (
              <OptionRow
                key={f.rarity}
                on={filters.rarities.includes(f.rarity)}
                count={f.count}
                swatch={RARITY_SWATCH[f.rarity] ?? 'var(--text-muted)'}
                onClick={() => set('rarities', toggle(filters.rarities, f.rarity))}
              >
                {rarityName(f.rarity)}
              </OptionRow>
            ))}
            {rarityFacet.length === 0 && <p className="fbar__empty">{t('itm.inv.noMatches')}</p>}
          </div>
        ))}

      {pill('float', t('itm.flt.float'), floatSummary, () => onChange({ ...filters, floatMin: '', floatMax: '' }), (
        <div className="fbar__section">
          <p className="fbar__cap">{t('itm.flt.wearHint')}</p>
          <div className="fbar__wears">
            {WEAR_BUCKETS.map((bucket, index) => {
              const on = span !== null && index >= span.first && index <= span.last;
              return (
                <button
                  key={bucket.id}
                  type="button"
                  className={`fbar__wear${on ? ' fbar__wear--on' : ''}`}
                  aria-pressed={on}
                  title={`${t(bucket.labelKey)} (${bucket.min.toFixed(2)} – ${bucket.max.toFixed(2)})`}
                  onClick={() => clickWear(index)}
                >
                  <span className="fbar__wear-short">{bucket.short}</span>
                  <span className="fbar__wear-range">{bucket.min.toFixed(2)}</span>
                </button>
              );
            })}
          </div>
          {/* The range on the real 0 to 1 scale, with the wear borders marked. */}
          <div className="fbar__track" aria-hidden="true">
            {WEAR_BUCKETS.slice(1).map((bucket) => (
              <span key={bucket.id} className="fbar__track-tick" style={{ left: `${bucket.min * 100}%` }} />
            ))}
            <span
              className="fbar__track-fill"
              style={{ left: `${trackLo * 100}%`, width: `${Math.max(0.5, (trackHi - trackLo) * 100)}%` }}
            />
          </div>
          <RangeInputs
            min={filters.floatMin}
            max={filters.floatMax}
            minPlaceholder="0.00"
            maxPlaceholder="1.00"
            onMin={(v) => set('floatMin', v)}
            onMax={(v) => set('floatMax', v)}
            t={t}
          />
          {!valid && <p className="fbar__warn">{t('itm.clr.invalid')}</p>}
        </div>
      ))}

      {pill('price', t('itm.flt.price'), priceSummary, () => onChange({ ...filters, priceMin: '', priceMax: '' }), (
        <div className="fbar__section">
          <div className="fbar__presets">
            {PRICE_PRESETS.map((preset) => {
              const on = trimNumber(filters.priceMin) === preset.min && trimNumber(filters.priceMax) === preset.max;
              const text =
                preset.min === ''
                  ? t('itm.flt.under').replace('{v}', moneyText(symbol, preset.max))
                  : preset.max === ''
                    ? t('itm.flt.over').replace('{v}', moneyText(symbol, preset.min))
                    : `${moneyText(symbol, preset.min)} – ${moneyText(symbol, preset.max)}`;
              return (
                <button
                  key={`${preset.min}-${preset.max}`}
                  type="button"
                  className={`fbar__preset${on ? ' fbar__preset--on' : ''}`}
                  aria-pressed={on}
                  onClick={() =>
                    on
                      ? onChange({ ...filters, priceMin: '', priceMax: '' })
                      : onChange({ ...filters, priceMin: preset.min, priceMax: preset.max })
                  }
                >
                  {text}
                </button>
              );
            })}
          </div>
          <p className="fbar__cap">{t('itm.flt.exact').replace('{currency}', currency)}</p>
          <RangeInputs
            min={filters.priceMin}
            max={filters.priceMax}
            minPlaceholder="0"
            maxPlaceholder="∞"
            prefix={symbol}
            onMin={(v) => set('priceMin', v)}
            onMax={(v) => set('priceMax', v)}
            t={t}
          />
          <MoneyRead text={filters.priceMin} format={unitsFormat(symbol, currency)} />
          <MoneyRead text={filters.priceMax} format={unitsFormat(symbol, currency)} />
          {!valid && <p className="fbar__warn">{t('itm.clr.invalid')}</p>}
        </div>
      ))}

      {pill(
        'collections',
        t('itm.flt.collection'),
        collectionSummary,
        () => set('collections', []),
        <div className="fbar__section">
          <div className="fbar__find">
            <svg width="13" height="13" viewBox="0 0 14 14" aria-hidden="true" focusable="false">
              <circle cx="6" cy="6" r="4.2" fill="none" stroke="currentColor" strokeWidth="1.6" />
              <path d="M9.2 9.2 12.5 12.5" stroke="currentColor" strokeWidth="1.6" strokeLinecap="round" />
            </svg>
            <input
              className="fbar__find-input"
              value={collectionQuery}
              placeholder={t('itm.clr.findCollection')}
              spellCheck={false}
              autoComplete="off"
              autoFocus
              onChange={(e) => setCollectionQuery(e.target.value)}
            />
          </div>
          <div className="fbar__list fbar__list--scroll">
            {shownCollections.map((f) => (
              <OptionRow
                key={f.name}
                on={filters.collections.includes(f.name)}
                count={f.count}
                onClick={() => set('collections', toggle(filters.collections, f.name))}
              >
                {f.name}
              </OptionRow>
            ))}
            {shownCollections.length === 0 && <p className="fbar__empty">{t('itm.inv.noMatches')}</p>}
          </div>
          {filters.collections.length > 0 && (
            <div className="fbar__pop-foot">
              <span>{t('itm.flt.nPicked').replace('{n}', String(filters.collections.length))}</span>
              <button type="button" className="fbar__link" onClick={() => set('collections', [])}>
                {t('itm.flt.clearOne')}
              </button>
            </div>
          )}
        </div>,
        true,
      )}

      {sections.locked !== false &&
        pill('locked', t('itm.flt.locked'), lockedSummary, () => set('locked', 'any'), (
          <div className="fbar__list">
            {(
              [
                ['any', 'itm.flt.lockedAny'],
                ['locked', 'itm.flt.lockedOnly'],
                ['unlocked', 'itm.flt.unlockedOnly'],
              ] as const
            ).map(([value, key]) => (
              <OptionRow
                key={value}
                radio
                on={filters.locked === value}
                onClick={() => {
                  set('locked', value);
                  close();
                }}
              >
                {t(key)}
              </OptionRow>
            ))}
          </div>
        ))}

      {onEquippedOnly && (
        <button
          type="button"
          className={`fbar__pill fbar__toggle${equippedOnly ? ' fbar__pill--on' : ''}`}
          aria-pressed={equippedOnly === true}
          onClick={() => onEquippedOnly(!equippedOnly)}
        >
          <span className="fbar__box">{equippedOnly && <Tick />}</span>
          {t('itm.flt.equipped')}
        </button>
      )}

      <span className="fbar__end">
        {!valid ? (
          <span className="fbar__state fbar__state--warn">{t('itm.flt.checkRanges')}</span>
        ) : working ? (
          <span className="fbar__state">
            <span className="fbar__spinner" aria-hidden="true" />
            {t('itm.flt.working')}
          </span>
        ) : null}
        {anyActive && (
          <button
            type="button"
            className="fbar__clear"
            onClick={() => {
              onChange(NO_FILTERS);
              onEquippedOnly?.(false);
              setCollectionQuery('');
            }}
          >
            {t('itm.flt.clearAll')}
          </button>
        )}
      </span>
    </div>
  );
}
