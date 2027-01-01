/**
 * The inventory grid, storage units, currencies and clearing out.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

import type { MoneyFormat } from '../../money';
import type { AppliedSticker } from './stickers';
import type { TradeItem } from './trading';

/**
 * `value` is not one of ClientState's sort modes -- ClientState does not know
 * what anything is worth. It is applied natively on top, by the price cache,
 * for the same reason every other rule stays native.
 */
export type InventorySort = 'recent' | 'value' | 'float' | 'rarity' | 'collection';

export interface CurrencyOption {
  code: string;
  name: string;
  symbol: string;
}

/** One inventory item, as the launcher describes it. */
/** One medal: a grid item id, its rank 1-3 by float, and the field it beat. */
export interface FloatRankEntry {
  id: number;
  /** 1 to 3 for the lowest floats on the host; 0 when this entry is a highest float medal. */
  rank: number;
  contenders: number;
  /** 8 Nov 2026: 1 to 3 for the highest floats on the host (the cracked medal). Older launchers leave it out. */
  worstRank?: number;
}

export type EquipTeam = 'T' | 'CT' | 'both' | 'none';

export interface InventoryEntry {
  id: number;
  /** The community database's id for this item; 0 for a local-only item. */
  dbItemId: number;
  /** Teams this item is equipped for right now ("T", "CT"); empty when it is not. */
  equipped: ('T' | 'CT')[];
  /** Whether the launcher can equip it, per team. Both false: not equippable here. */
  canEquip: { t: boolean; ct: boolean };
  /** Opaque key for `items/images`. Never build one; only echo it back. */
  artKey: string;
  name: string;
  collection: string;
  /** cs::to_string(ItemRarity) -- the launcher's word, not a derived one. */
  rarity: string;
  /** cs::to_string(InventoryItemType): Skin, Sticker, Case, Key, Agent, Graffiti, MusicKit (9 Oct 2026). */
  itemType?: string;
  locked: boolean;
  statTrak: boolean;
  statTrakKills: number;
  souvenir: boolean;
  nameTag: string;

  /** Only a weapon skin has a float, a wear bucket and a pattern. */
  isSkin: boolean;
  floatValue: number | null;
  wear: string | null;
  pattern: number | null;

  /** Applied stickers, in slot order, with the empty slots left out. */
  stickers: AppliedSticker[];
  /**
   * Pattern tier for that one skin (8 Nov 2026): 1 is the best placement it
   * can get, down to 4 (5 on the Crimson Kimono gloves). 0 for everything else.
   */
  patternTier: number;
  /** What the special version is called ("Blue gem", "Gold cat"); empty when patternTier is 0. */
  patternLabel?: string;

  /**
   * Three states, and they are all different.
   *
   * `priceKnown` false with `pricePending` true means a lookup is in flight --
   * NOT that the item is worthless. `priceKnown` true with a null `price` means
   * every source answered and none had one. Rendering those the same would tell
   * a player their knife is worth nothing while it is still being valued.
   */
  priceKnown: boolean;
  pricePending: boolean;
  priceCents: number | null;
  price: string | null;

  /**
   * What is inside, when this item is a storage unit. 0 on everything else.
   *
   * Stored items are not rows of their own -- the unit holds them and the unit
   * is what the grid shows -- so this is the only place their value appears.
   *
   * `storedValueCents` is null while any of the contents are still being
   * priced (`storedPending` says how many), for the same reason a single
   * item's price is: a partial total drawn as a total is a wrong number.
   */
  storedCount: number;
  storedPending: number;
  storedValueCents: number | null;
  storedValue: string | null;
}

/** The answer to `inventory/clear-under`, for a dry run and for the real thing. */
export interface ClearByPlan {
  message: string;
  count: number;
  valueCents: number;
  value: string;
  keptLocked: number;
  keptEquipped: number;
  keptUnpriced: number;
  keptPending: number;
  /** Dry run only: the dearest items that would go, local ids, dearest first, up to 12 (10 Oct 2026). */
  previewIds?: number[];
  /** `select` only (18 Oct 2026): every matching item's local id. */
  itemIds?: number[];
}

export interface ClearUnderPlan {
  message: string;
  /** Items the amount covers. */
  count: number;
  valueCents: number;
  value: string;
  /** The threshold as the launcher understood it, in the display currency. */
  maxCents: number;
  max: string;
  /** Spared because no source has a price for them. */
  keptUnpriced: number;
  /** Spared because their lookup has not finished. */
  keptPending: number;
}

/** The answer to `inventory/stored`: one unit's contents. */
export interface StoredContents {
  /** The player's own label for the unit, or "Storage Unit". */
  unitName: string;
  items: TradeItem[];
  /** The display currency, for the popover's summed total. */
  money: MoneyFormat;
}

export interface InventoryView {
  signedIn: boolean;
  items: InventoryEntry[];
  /**
   * Total of every SETTLED price, INCLUDING what is inside storage units.
   *
   * The contents are counted even though they are not rows: a total that
   * stopped at the lid was a total that went down when a player tidied up.
   * Rises as lookups land.
   */
  totalCents: number;
  total: string;
  /** How many prices are still outstanding, so the total can say it is partial. */
  pendingPrices: number;
  currency: string;
  /** The whole inventory before the filter, so "no matches" differs from "empty". */
  ownedTotal: number;
}
