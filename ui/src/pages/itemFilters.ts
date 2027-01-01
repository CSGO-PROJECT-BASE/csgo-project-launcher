import type { TradeItem } from '../bridge/types';
import type { MessageKey } from '../i18n/catalog';

/**
 * One set of search / sort / filter rules for every list of somebody's items
 * that is not the signed-in player's own grid: a public inventory page, and
 * both halves of the trade composer (M39, 2026-09-11). The own grid sorts on
 * the launcher side (inventory/list); these lists arrive whole and are
 * narrowed here, so the three pages agree on what "Rarity" or "Weapons" means.
 */
export type ItemSortId = 'recent' | 'value' | 'float' | 'rarity' | 'collection' | 'name';
export type ItemTypeFilter = 'all' | 'weapons' | 'special' | 'stickers' | 'cases' | 'other';

export interface ItemFilters {
  query: string;
  sort: ItemSortId;
  type: ItemTypeFilter;
  /** The launcher's rarity word, or '' for any. */
  rarity: string;
}

export const DEFAULT_ITEM_FILTERS: ItemFilters = { query: '', sort: 'recent', type: 'all', rarity: '' };

export const ITEM_SORTS: { id: ItemSortId; labelKey: MessageKey }[] = [
  { id: 'recent', labelKey: 'itm.sort.recent' },
  { id: 'value', labelKey: 'itm.sort.value' },
  { id: 'float', labelKey: 'itm.sort.float' },
  { id: 'rarity', labelKey: 'itm.sort.rarity' },
  { id: 'collection', labelKey: 'itm.sort.collection' },
  { id: 'name', labelKey: 'itm.sort.name' },
];

export const ITEM_TYPES: { id: ItemTypeFilter; labelKey: MessageKey }[] = [
  { id: 'all', labelKey: 'itm.type.all' },
  { id: 'weapons', labelKey: 'itm.type.weapons' },
  { id: 'special', labelKey: 'itm.type.special' },
  { id: 'stickers', labelKey: 'itm.type.stickers' },
  { id: 'cases', labelKey: 'itm.type.cases' },
  { id: 'other', labelKey: 'itm.type.other' },
];

/**
 * In the launcher's own words (cs::to_string(RarityTier)), lowest first.
 *
 * The top tier is "Gold" -- that is the word the launcher writes for
 * RarityTier::Extraordinary (knives and gloves), and the one every row
 * carries. This list once said "Extraordinary", which matched nothing: knives
 * ranked BELOW Consumer under the rarity sort (an unknown word scored -1),
 * the "Knives & gloves" type filter was always empty, and the rarity picker
 * offered a tier no item had. The words here must be the launcher's, not the
 * game's.
 */
export const RARITY_ORDER = [
  'Consumer',
  'Industrial',
  'Mil-Spec',
  'Restricted',
  'Classified',
  'Covert',
  'Contraband',
  'Gold',
];

/**
 * The launcher's rarity word -> its translated name. The launcher's words stay
 * the values everywhere (filters, sorting, CSS classes); only the text drawn
 * for the player goes through this.
 */
const RARITY_KEYS: Record<string, MessageKey> = {
  Consumer: 'itm.rarity.consumer',
  Industrial: 'itm.rarity.industrial',
  'Mil-Spec': 'itm.rarity.milspec',
  Restricted: 'itm.rarity.restricted',
  Classified: 'itm.rarity.classified',
  Covert: 'itm.rarity.covert',
  Contraband: 'itm.rarity.contraband',
  Gold: 'itm.rarity.gold',
};

/** The catalogue key for a rarity word, or null for one this table does not know. */
export function rarityLabelKey(rarity: string): MessageKey | null {
  return RARITY_KEYS[rarity] ?? null;
}

/** The launcher's word for the knife-and-glove tier. */
const GOLD_RARITY = 'Gold';

function rarityRank(rarity: string): number {
  const index = RARITY_ORDER.indexOf(rarity);
  return index < 0 ? -1 : index;
}

function typeOf(item: TradeItem): ItemTypeFilter {
  if (item.rarity === GOLD_RARITY) return 'special';
  const kind = item.itemType ?? '';
  if (kind === 'Sticker') return 'stickers';
  if (kind === 'Case' || kind === 'Key') return 'cases';
  if (kind === 'Skin') return 'weapons';
  return 'other';
}

// Applies the filters and the order to a list of items.
export function applyItemFilters(items: readonly TradeItem[], filters: ItemFilters): TradeItem[] {
  const needle = filters.query.trim().toLowerCase();
  const kept = items.filter((item) => {
    if (needle && !item.name.toLowerCase().includes(needle)) return false;
    if (filters.type !== 'all' && typeOf(item) !== filters.type) return false;
    if (filters.rarity && item.rarity !== filters.rarity) return false;
    return true;
  });
  const sorted = [...kept];
  switch (filters.sort) {
    case 'value':
      // Unpriced last, whatever the order; a storage unit counts its contents.
      sorted.sort(
        (a, b) =>
          ((b.priceCents ?? 0) + (b.storedValueCents ?? 0)) -
          ((a.priceCents ?? 0) + (a.storedValueCents ?? 0)),
      );
      break;
    case 'float':
      // Lowest float first; items without one go to the end.
      sorted.sort((a, b) => (a.floatValue ?? 2) - (b.floatValue ?? 2));
      break;
    case 'rarity':
      sorted.sort((a, b) => rarityRank(b.rarity) - rarityRank(a.rarity) || a.name.localeCompare(b.name));
      break;
    case 'collection':
      sorted.sort(
        (a, b) => (a.collection ?? '').localeCompare(b.collection ?? '') || a.name.localeCompare(b.name),
      );
      break;
    case 'name':
      sorted.sort((a, b) => a.name.localeCompare(b.name));
      break;
    case 'recent':
    default:
      sorted.sort((a, b) => (b.acquiredAt ?? 0) - (a.acquiredAt ?? 0));
      break;
  }
  return sorted;
}
