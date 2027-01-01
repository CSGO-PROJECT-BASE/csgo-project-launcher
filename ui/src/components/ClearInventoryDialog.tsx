import { useEffect, useMemo, useState } from 'react';

import { Button } from './Button';
import { MoneyRead, unitsFormat } from './MoneyRead';
import { ItemCard, cardArtKeys } from './ItemCard';
import { useItemImages } from '../pages/inventoryImages';
import { bridge } from '../bridge/bridge';
import type { ClearByPlan, InventoryEntry } from '../bridge/types';
import { useI18n } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import { ITEM_TYPES, RARITY_ORDER, rarityLabelKey } from '../pages/itemFilters';
import type { ItemTypeFilter } from '../pages/itemFilters';
import { typedUnitsOrNaN } from '../typedMoney';
import './AfterMatch.css';
import './ClearInventoryDialog.css';

/**
 * Clear inventory (9 Oct 2026): the one clear button, and what it clears is
 * chosen here -- by type, rarity, float range, price range, collection and
 * name -- with a live count and value before anything is pressed twice.
 *
 * The filters are evaluated by the launcher (inventory/clear-by), which is
 * where the money lives: the dialog sends amounts in the display currency
 * and gets back a figure, never cents to compare. Locked and equipped items,
 * storage units and their contents are always kept, whatever the filters
 * say; an item whose price is still being looked up is never deleted; one
 * no source has a price for is deleted only when the box for it is ticked.
 *
 * The facets (which rarities and collections to offer) come from the grid's
 * own rows, so the dialog only ever offers what the player holds.
 *
 * SELECT MODE (18 Oct 2026): the same dialog, the same filters and the same
 * launcher matcher, behind the Inventory page's "Select by filter". Nothing
 * is deleted: the plan comes back with every matching item's id and the
 * button hands them to the grid as its selection. Every type starts ticked,
 * equipped items count, locked ones only when "Leave out locked items" is
 * unticked, and without a price range an unpriced item still matches.
 *
 * QUICK SELL MODE (8 Nov 2026): the same filters again, behind the Inventory
 * page's "Quick sell" button, for players who want to sell in bulk the way
 * the auto trade-up picks. Only the types quick sell takes are offered
 * (weapon skins, knives and gloves, stickers; knives and gloves start
 * unticked). Locked and equipped items are always kept. The matching items
 * go to the Quick sell dialog, which shows the price before anything is sold.
 */

type TypeId = Exclude<ItemTypeFilter, 'all'>;
const TYPE_DEFAULT_ON: Record<TypeId, boolean> = {
  weapons: true,
  special: false,
  stickers: true,
  cases: false,
  other: true,
};
const TYPE_ALL_ON: Record<TypeId, boolean> = {
  weapons: true,
  special: true,
  stickers: true,
  cases: true,
  other: true,
};
const TYPE_QUICKSELL_ON: Record<TypeId, boolean> = {
  weapons: true,
  special: false,
  stickers: true,
  cases: false,
  other: false,
};
// The types quick sell takes: skins, stickers and (6 Dec 2026) cases. Cases
// start unticked here so a bulk sell never takes them by surprise; keys are
// never sold (they share the cases group, so they are skipped below).
const QUICKSELL_TYPES: ReadonlySet<TypeId> = new Set<TypeId>(['weapons', 'special', 'stickers', 'cases']);
const GOLD = 'Gold';

function typeOf(item: InventoryEntry): TypeId {
  if (item.rarity === GOLD) return 'special';
  const kind = item.itemType ?? '';
  if (kind === 'Sticker') return 'stickers';
  if (kind === 'Case' || kind === 'Key') return 'cases';
  if (kind === 'Skin') return 'weapons';
  return 'other';
}

export function ClearInventoryDialog({
  items,
  currency,
  symbol,
  busy,
  onRun,
  onClose,
  mode = 'clear',
  onSelect,
  onQuickSell,
}: {
  /** The grid's rows: the facets are read from these. */
  items: InventoryEntry[];
  currency: string;
  symbol: string;
  busy: boolean;
  /** Clear mode: runs the armed delete. Unused in select mode. */
  onRun?: (run: () => Promise<{ message: string }>) => void;
  onClose: () => void;
  /** 'select' (18 Oct 2026): pick the grid's selection instead of deleting.
   *  'quicksell' (8 Nov 2026): pick what to quick sell. */
  mode?: 'clear' | 'select' | 'quicksell';
  /** Select mode: the matching items' local ids. */
  onSelect?: (itemIds: number[]) => void;
  /** Quick sell mode: the matching items, equipped ones already left out. */
  onQuickSell?: (items: InventoryEntry[]) => void;
}) {
  const { t, count } = useI18n();
  const quickSelling = mode === 'quicksell';
  // Quick sell asks the launcher the same question select mode does (which
  // items match, nothing deleted), so most of select mode's rules apply.
  const selecting = mode === 'select' || quickSelling;
  const [types, setTypes] = useState<Record<TypeId, boolean>>({
    ...(quickSelling ? TYPE_QUICKSELL_ON : selecting ? TYPE_ALL_ON : TYPE_DEFAULT_ON),
  });
  const [skipLocked, setSkipLocked] = useState(true);
  const [rarities, setRarities] = useState<ReadonlySet<string> | null>(null);  // null = all
  const [collections, setCollections] = useState<ReadonlySet<string> | null>(null);  // null = all
  const [floatMin, setFloatMin] = useState('');
  const [floatMax, setFloatMax] = useState('');
  const [priceMin, setPriceMin] = useState('');
  const [priceMax, setPriceMax] = useState('');
  const [includeUnpriced, setIncludeUnpriced] = useState(false);
  const [query, setQuery] = useState('');
  const [collectionQuery, setCollectionQuery] = useState('');
  const [plan, setPlan] = useState<ClearByPlan | null>(null);
  // The dearest of what would go, as cards (10 Oct 2026): the plan names
  // the ids, the grid's own rows draw them.
  const { images, request: requestArt } = useItemImages();
  const byId = useMemo(() => new Map(items.map((item) => [item.id, item])), [items]);
  // Quick sell mode: what the plan matched, less anything equipped or of a
  // kind quick sell does not take. Locked items never match (skipLocked).
  const sellPicks = useMemo(() => {
    if (!quickSelling || !plan) return { picked: [] as InventoryEntry[], equipped: 0 };
    let equipped = 0;
    const picked: InventoryEntry[] = [];
    for (const id of plan.itemIds ?? []) {
      const item = byId.get(id);
      if (!item || item.locked || item.name === 'Storage Unit' || item.itemType === 'Key') continue;
      if (!QUICKSELL_TYPES.has(typeOf(item))) continue;
      if (item.equipped.length > 0) {
        equipped += 1;
        continue;
      }
      picked.push(item);
    }
    return { picked, equipped };
  }, [quickSelling, plan, byId]);
  const previewItems = useMemo(
    () => (plan?.previewIds ?? []).map((id) => byId.get(id)).filter((item): item is InventoryEntry => item !== undefined),
    [plan, byId],
  );
  useEffect(() => {
    const keys = previewItems.flatMap((item) => cardArtKeys(item));
    if (keys.length > 0) requestArt(keys);
  }, [previewItems, requestArt]);
  const [planError, setPlanError] = useState<string | null>(null);
  const [armed, setArmed] = useState(false);

  // The facets, from what the player holds (loose items only: the grid
  // already leaves stored items out).
  const rarityFacet = useMemo(() => {
    const counts = new Map<string, number>();
    for (const item of items) counts.set(item.rarity, (counts.get(item.rarity) ?? 0) + 1);
    const order = [...RARITY_ORDER];
    return [...counts.entries()]
      .sort((a, b) => order.indexOf(a[0]) - order.indexOf(b[0]))
      .map(([rarity, count]) => ({ rarity, count }));
  }, [items]);
  const collectionFacet = useMemo(() => {
    const counts = new Map<string, number>();
    for (const item of items) {
      if (item.collection) counts.set(item.collection, (counts.get(item.collection) ?? 0) + 1);
    }
    return [...counts.entries()].sort((a, b) => a[0].localeCompare(b[0])).map(([name, count]) => ({ name, count }));
  }, [items]);
  const typeCounts = useMemo(() => {
    const counts: Record<TypeId, number> = { weapons: 0, special: 0, stickers: 0, cases: 0, other: 0 };
    for (const item of items) counts[typeOf(item)] += 1;
    return counts;
  }, [items]);

  const num = (text: string): number | null => {
    if (text.trim() === '') return null;
    const value = Number(text.replace(',', '.'));
    return Number.isFinite(value) && value >= 0 ? value : NaN;
  };
  const fMin = num(floatMin);
  const fMax = num(floatMax);
  const pMin = typedUnitsOrNaN(priceMin, symbol, currency);
  const pMax = typedUnitsOrNaN(priceMax, symbol, currency);
  const valid =
    ![fMin, fMax, pMin, pMax].some((v) => v !== null && Number.isNaN(v)) &&
    (fMin === null || fMin <= 1) &&
    (fMax === null || fMax <= 1) &&
    (fMin === null || fMax === null || fMin <= fMax) &&
    (pMin === null || pMax === null || pMin <= pMax);

  const request = (dryRun: boolean) => ({
    types: (Object.keys(types) as TypeId[]).filter((id) => types[id]),
    rarities: rarities === null ? [] : [...rarities],
    collections: collections === null ? [] : [...collections],
    floatMin: fMin ?? 0,
    floatMax: fMax ?? 1,
    priceMin: pMin ?? 0,
    priceMax: pMax ?? 0,
    currency,
    includeUnpriced,
    query,
    dryRun,
    ...(selecting ? { select: true, skipLocked: quickSelling ? true : skipLocked } : {}),
  });

  // The plan follows every control, a beat behind the keystrokes.
  const requestKey = JSON.stringify(request(true));
  useEffect(() => {
    setArmed(false);
    if (!valid) {
      setPlan(null);
      setPlanError(null);
      return undefined;
    }
    let cancelled = false;
    const timer = window.setTimeout(() => {
      bridge
        .invoke('inventory/clear-by', JSON.parse(requestKey))
        .then((result) => {
          if (cancelled) return;
          setPlan(result);
          setPlanError(null);
        })
        .catch((reason: unknown) => {
          if (cancelled) return;
          setPlan(null);
          setPlanError(reason instanceof Error ? reason.message : String(reason));
        });
    }, 300);
    return () => {
      cancelled = true;
      window.clearTimeout(timer);
    };
    // requestKey captures every input; items changing (a deletion landed)
    // re-plans through the parent's refresh.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [requestKey, valid, items]);

  useEffect(() => {
    const onKey = (event: KeyboardEvent) => {
      if (event.key === 'Escape' && !busy) onClose();
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, [busy, onClose]);

  const toggleIn = (set: ReadonlySet<string> | null, all: string[], value: string): ReadonlySet<string> | null => {
    const next = new Set(set === null ? all : set);
    if (next.has(value)) next.delete(value);
    else next.add(value);
    return next.size === all.length ? null : next;
  };
  const rarityNames = rarityFacet.map((f) => f.rarity);
  const collectionNames = collectionFacet.map((f) => f.name);
  const shownCollections = collectionFacet.filter(
    (f) => collectionQuery.trim() === '' || f.name.toLowerCase().includes(collectionQuery.trim().toLowerCase()),
  );
  const kept: string[] = [];
  if (quickSelling) {
    if (plan?.keptLocked) kept.push(t('itm.sel.keptLocked').replace('{n}', String(plan.keptLocked)));
    if (sellPicks.equipped > 0) kept.push(t('itm.clr.keptEquipped').replace('{n}', String(sellPicks.equipped)));
  } else if (selecting) {
    if (plan?.keptLocked) kept.push(t('itm.sel.keptLocked').replace('{n}', String(plan.keptLocked)));
  } else if (plan?.keptLocked) kept.push(t('itm.clr.keptLocked').replace('{n}', String(plan.keptLocked)));
  if (plan?.keptEquipped) kept.push(t('itm.clr.keptEquipped').replace('{n}', String(plan.keptEquipped)));
  if (plan?.keptPending) kept.push(t('itm.clr.keptPending').replace('{n}', String(plan.keptPending)));
  if (plan?.keptUnpriced) kept.push(t('itm.clr.keptUnpriced').replace('{n}', String(plan.keptUnpriced)));

  const label = (key: MessageKey) => t(key);

  return (
    <div className="dialog-overlay" role="dialog" aria-modal="true" aria-labelledby="clear-inv-title">
      <div className="dialog clear-inv">
        <header className="clear-inv__head">
          <div>
            <p className="overline aftermatch__eyebrow">{t('nav.inventory')}</p>
            <h2 id="clear-inv-title" className="clear-inv__title">
              {quickSelling ? t('itm.qsb.title') : selecting ? t('itm.sel.title') : t('itm.clr.title')}
            </h2>
          </div>
          <Button onClick={onClose} disabled={busy}>{t('common.cancel')}</Button>
        </header>
        <p className="row__meta clear-inv__hint">
          {quickSelling ? t('itm.qsb.hint') : selecting ? t('itm.sel.hint') : t('itm.clr.hint')}
        </p>

        <div className="clear-inv__body">
          <section className="clear-inv__section">
            <p className="overline aftermatch__section-title">{t('itm.clr.types')}</p>
            <div className="clear-inv__checks">
              {ITEM_TYPES.filter((type) => type.id !== 'all' && (!quickSelling || QUICKSELL_TYPES.has(type.id as TypeId))).map((type) => {
                const id = type.id as TypeId;
                return (
                  <label key={id} className="clear-inv__check">
                    <input
                      type="checkbox"
                      checked={types[id]}
                      disabled={busy}
                      onChange={(event) => setTypes({ ...types, [id]: event.target.checked })}
                    />
                    {label(type.labelKey)} <span className="row__meta">({typeCounts[id]})</span>
                  </label>
                );
              })}
            </div>
          </section>

          <section className="clear-inv__section">
            <p className="overline aftermatch__section-title">{t('itm.clr.rarities')}</p>
            <div className="clear-inv__checks">
              {rarityFacet.map((f) => {
                const key = rarityLabelKey(f.rarity);
                return (
                  <label key={f.rarity} className="clear-inv__check">
                    <input
                      type="checkbox"
                      checked={rarities === null || rarities.has(f.rarity)}
                      disabled={busy}
                      onChange={() => setRarities(toggleIn(rarities, rarityNames, f.rarity))}
                    />
                    {key ? t(key) : f.rarity} <span className="row__meta">({f.count})</span>
                  </label>
                );
              })}
            </div>
          </section>

          <section className="clear-inv__section clear-inv__section--ranges">
            <p className="overline aftermatch__section-title">{t('itm.clr.ranges')}</p>
            <div className="clear-inv__range">
              <span className="clear-inv__label">{t('itm.clr.float')}</span>
              <input className="field clear-inv__num" type="text" inputMode="decimal" placeholder="0.00" value={floatMin} disabled={busy} onChange={(e) => setFloatMin(e.target.value)} />
              <span className="row__meta">–</span>
              <input className="field clear-inv__num" type="text" inputMode="decimal" placeholder="1.00" value={floatMax} disabled={busy} onChange={(e) => setFloatMax(e.target.value)} />
              <span className="row__meta">{t('itm.clr.floatNote')}</span>
            </div>
            <div className="clear-inv__range">
              <span className="clear-inv__label">{t('itm.clr.price')}</span>
              <span className="row__meta">{symbol}</span>
              <input className="field clear-inv__num" type="text" inputMode="decimal" placeholder="0" value={priceMin} disabled={busy} onChange={(e) => setPriceMin(e.target.value)} />
              <span className="row__meta">–</span>
              <input className="field clear-inv__num" type="text" inputMode="decimal" placeholder="∞" value={priceMax} disabled={busy} onChange={(e) => setPriceMax(e.target.value)} />
              <span className="row__meta">{currency}</span>
              {quickSelling ? null : selecting ? (
                <label className="clear-inv__check">
                  <input type="checkbox" checked={skipLocked} disabled={busy} onChange={(e) => setSkipLocked(e.target.checked)} />
                  {t('itm.sel.skipLocked')}
                </label>
              ) : (
                <label className="clear-inv__check">
                  <input type="checkbox" checked={includeUnpriced} disabled={busy} onChange={(e) => setIncludeUnpriced(e.target.checked)} />
                  {t('itm.clr.includeUnpriced')}
                </label>
              )}
            </div>
            <MoneyRead text={priceMin} format={unitsFormat(symbol, currency)} />
            <MoneyRead text={priceMax} format={unitsFormat(symbol, currency)} />
            <div className="clear-inv__range">
              <span className="clear-inv__label">{t('itm.clr.name')}</span>
              <input className="field clear-inv__query" type="text" value={query} placeholder={t('itm.inv.search')} spellCheck={false} autoComplete="off" disabled={busy} onChange={(e) => setQuery(e.target.value)} />
            </div>
          </section>

          <section className="clear-inv__section">
            <div className="clear-inv__collections-head">
              <p className="overline aftermatch__section-title">{t('itm.clr.collections')}</p>
              <input className="field clear-inv__query" type="text" value={collectionQuery} placeholder={t('itm.clr.findCollection')} spellCheck={false} autoComplete="off" onChange={(e) => setCollectionQuery(e.target.value)} />
              <Button disabled={busy || collections === null} onClick={() => setCollections(null)}>{t('itm.clr.all')}</Button>
              <Button disabled={busy || (collections !== null && collections.size === 0)} onClick={() => setCollections(new Set())}>{t('itm.clr.none')}</Button>
            </div>
            <div className="clear-inv__checks clear-inv__checks--scroll">
              {shownCollections.map((f) => (
                <label key={f.name} className="clear-inv__check">
                  <input
                    type="checkbox"
                    checked={collections === null || collections.has(f.name)}
                    disabled={busy}
                    onChange={() => setCollections(toggleIn(collections, collectionNames, f.name))}
                  />
                  {f.name} <span className="row__meta">({f.count})</span>
                </label>
              ))}
              {shownCollections.length === 0 && <p className="row__meta">{t('itm.inv.noMatches')}</p>}
            </div>
          </section>
          {previewItems.length > 0 && plan && (
            <section className="clear-inv__section">
              <p className="overline aftermatch__section-title">
                {t(selecting ? 'itm.sel.previewTitle' : 'itm.clr.previewTitle')
                  .replace('{n}', String(previewItems.length))
                  .replace('{total}', String(plan.count))}
              </p>
              <ul className="clear-inv__preview">
                {previewItems.map((item) => (
                  <li key={item.id} className="clear-inv__preview-card">
                    <ItemCard item={item} images={images} variant="compact" />
                  </li>
                ))}
              </ul>
            </section>
          )}
        </div>

        <footer className="clear-inv__foot">
          <p className={`clear-inv__plan${armed ? ' notice notice--warning' : ' row__meta'}`}>
            {!valid
              ? t('itm.clr.invalid')
              : planError
                ? planError
                : plan === null
                  ? t('common.loading')
                  : quickSelling
                    ? count('itm.qsb.match', sellPicks.picked.length).replace('{n}', String(sellPicks.picked.length))
                    : plan.message}
            {plan && kept.length > 0 && (
              <span className="row__meta">
                {' '}
                {selecting ? kept.join(', ') : t('itm.clr.kept').replace('{detail}', kept.join(', '))}
              </span>
            )}
          </p>
          {quickSelling ? (
            <Button
              variant="primary"
              disabled={busy || !valid || !plan || sellPicks.picked.length === 0}
              onClick={() => onQuickSell?.(sellPicks.picked)}
            >
              {sellPicks.picked.length > 0
                ? t('itm.qsb.sellN').replace('{n}', sellPicks.picked.length.toLocaleString())
                : t('itm.qsb.title')}
            </Button>
          ) : selecting ? (
            <Button
              variant="primary"
              disabled={busy || !valid || !plan || plan.count === 0}
              onClick={() => onSelect?.(plan?.itemIds ?? [])}
            >
              {plan && plan.count > 0 ? t('itm.sel.selectN').replace('{n}', String(plan.count)) : t('itm.sel.title')}
            </Button>
          ) : (
          <Button
            variant="danger"
            disabled={busy || !valid || !plan || plan.count === 0}
            onClick={() => {
              if (!armed) {
                setArmed(true);
                return;
              }
              onRun?.(() => bridge.invoke('inventory/clear-by', request(false)));
            }}
          >
            {armed && plan
              ? t('itm.cu.confirmN').replace('{n}', String(plan.count))
              : plan && plan.count > 0
                ? t('itm.cu.deleteN').replace('{n}', String(plan.count))
                : t('itm.cu.delete')}
          </Button>
          )}
        </footer>
      </div>
    </div>
  );
}
