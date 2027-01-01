/**
 * The shop.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

import type { MoneyFormat } from '../../money';

/** One thing the shop sells. */
export interface ShopItem {
  /** The item catalog's own name -- what a purchase is looked up by. */
  name: string;
  /**
   * The price, in US cents and as a formatted string.
   *
   * Set by the launcher from the price sheet; the page never sends one back.
   * Compare `priceCents` against `ShopCatalog.walletCents` for affordability,
   * and draw `price`.
   */
  priceCents: number;
  price: string;
  /**
   * 'flash' is the same card sold out of a flash round. 'tool' is the fixed
   * shelf under everything else: a name tag and a storage unit, at prices
   * that come from the tools table rather than the price sheet.
   */
  kind: 'case' | 'capsule' | 'flash' | 'tool' | 'souvenir';
  /** cs::ItemRarity, for the rarity edge the inventory cards already use. */
  rarity: string;
  collection: string;
  /**
   * False for a CS2-era container (Kilowatt Case and later, Copenhagen 2024
   * packages and later). They are sold; the page's "CS:GO era only" switch,
   * on by default, is what hides them.
   */
  csgoEra: boolean;
  /**
   * Opaque key for `items/images` -- the same path every other item picture in
   * the launcher uses. Built from the row a purchase would actually insert, so
   * the picture on the shelf is a picture of the thing that arrives.
   *
   * Empty when the launcher could not build that row, which is also the cue to
   * draw a plate rather than request a picture that does not exist.
   */
  artKey: string;
}

/** One thing a container can drop (shop/contents). */
export interface ShopContentsItem {
  name: string;
  /** The launcher's rarity word ("Mil-Spec", "Covert", "Gold"). */
  rarity: string;
  artKey: string;
}

export interface ShopContents {
  name: string;
  items: ShopContentsItem[];
  rare: ShopContentsItem[];
  /** The chance (0..1) of any knife or gloves, as the host rolls it; null for a container without. */
  rareChance: number | null;
}

/**
 * A shop item as a flash round sells it: the same card, plus the scarcity.
 *
 * `stockRemaining` is a GLOBAL count across every player on the backend, not
 * this player's allowance -- which is the whole point of a flash round, and why
 * it is read from the launcher on every refresh rather than tracked here.
 */
export interface ShopFlashRound {
  /** The backend's row id. Sent back with the purchase. */
  flashId: string;
  item: ShopItem;
  /** The flash price. Also `item.price` / `item.priceCents`. */
  priceCents: number;
  price: string;
  /**
   * What the same item costs on the ordinary shelf, for the struck-through
   * "was" figure -- or 0 cents when the shop does not otherwise stock it, in
   * which case there is no comparison to draw and the page must not invent
   * one.
   */
  shelfPriceCents: number;
  shelfPrice: string;
  stockTotal: number;
  stockRemaining: number;
  /** Unix seconds. */
  startsAt: number;
  endsAt: number;
}

export interface ShopSeason {
  number: number;
  /** Unix seconds. */
  startsAt: number;
  endsAt: number;
  now: number;
  /**
   * What to call it. Resolved by the launcher — a stored name where an
   * operator set one, the derived "Season 4" otherwise.
   *
   * DRAW THIS, do not derive it. season.ts can still turn a number into a
   * name, and must, for the places that only have a number; but a season the
   * launcher has a name for is a season that has been renamed, and deriving
   * one here would draw the old name over the new one.
   */
  displayName: string;
}

/**
 * The shop (6 Nov 2026): every container the price sheet can value -- weapon
 * cases, sticker/autograph capsules, souvenir packages -- at the sheet's own
 * figure, for every player, plus the live flash rounds and the tools shelf.
 * Items carry `kind` 'case' | 'capsule' | 'souvenir'. No shelf, no unlock,
 * no refresh tokens and no key surcharge any more.
 */
export interface ShopCatalog {
  signedIn: boolean;
  /** The player's balance. Compare the cents; draw the string. */
  walletCents: number;
  wallet: string;
  /** The currency the strings on this payload are already formatted in. */
  currency: string;
  /**
   * The currency's rate and shape, for the two amounts this page has to work
   * out for itself -- what is left after a purchase, and how much a player is
   * short. See ui/src/money.ts. Everything else arrives pre-formatted.
   */
  money: MoneyFormat;
  season: ShopSeason;
  /**
   * The most units one purchase may buy: 100 for a player, 1,000 for an
   * admin. The launcher clamps to the same figure. Missing from a launcher
   * older than 6 Nov 2026, where the page assumes 100.
   */
  maxBulk?: number;
  /** The whole catalogue, unsorted; the page filters, sorts and pages it. */
  items: ShopItem[];
  /** How many of each kind are in `items`, for the filter's labels. */
  counts?: { cases: number; capsules: number; souvenirs: number };
  /** Live at this instant only -- started, unexpired, uncancelled, in stock. */
  flashRounds: ShopFlashRound[];
  /**
   * The tools shelf -- a name tag and a storage unit at fixed prices. Always
   * stocked: it is not on the sheet and nobody curates it. Drawn as the last
   * row.
   */
  tools: ShopItem[];
  /**
   * The Name Change (27 Sep 2026). Missing from an older launcher; drawn only
   * when `available` (the host answered with a price).
   */
  nameChange?: ShopNameChange;
}

/** The Shop's Name Change card: what it costs and the rules a name follows. */
export interface ShopNameChange {
  available: boolean;
  priceCents: number;
  price: string;
  /** The name the player has now. */
  currentName: string;
  /** False until they have chosen their first (free) name on the profile page. */
  nameChosen: boolean;
  minLength: number;
  maxLength: number;
  /** Characters allowed besides letters and digits. */
  allowedExtra: string;
}
