/**
 * Trading.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

import type { MoneyFormat } from '../../money';
import type { PresenceLabel } from './friends';
import type { AppliedSticker } from './stickers';

/**
 * One item attached to a trade, or one in a tradeable inventory.
 *
 * Identity here is the DATABASE item id: a trade names items in the shared
 * inventory, and a local id only means something inside one launcher.
 */
export interface TradeItem {
  dbItemId: number;
  artKey: string;
  name: string;
  rarity: string;
  /** M39: for sorting and filtering somebody's list without the launcher. */
  collection?: string;
  acquiredAt?: number;
  /** cs::to_string(InventoryItemType): Skin, Sticker, Case, Key, ... */
  itemType?: string;
  statTrak: boolean;
  /** The StatTrak count (0 when not StatTrak). Absent from older launchers. */
  statTrakKills?: number;
  souvenir: boolean;
  isSkin: boolean;
  wear: string | null;
  floatValue: number | null;
  /**
   * The paint seed the host recorded, so the 3D preview can draw somebody
   * else's item with its own pattern. Null for a non-skin, and for an item
   * whose seed the host never stored.
   */
  pattern?: number | null;
  /** null while a lookup is in flight, or when no source has a price. */
  priceCents: number | null;
  /**
   * The same price, written in the display currency -- what the card draws.
   * Null exactly when `priceCents` is. Present so a trade card says "£" when
   * the backpack does, instead of printing the cents as dollars.
   */
  price?: string | null;
  priceKnown: boolean;
  /**
   * Applied stickers, in the same shape the inventory grid gets.
   *
   * An item wearing four stickers has to look like the same item here as it
   * does in the backpack, or there is no way to tell it is the one you meant.
   */
  stickers: AppliedSticker[];

  /**
   * What is inside, when this item is a storage unit ON A TRADE SCREEN.
   *
   * On `trade/mine` and `trade/partner` a unit carries the live count and
   * value of its contents (the same three-state rule as the inventory grid:
   * `storedValueCents` is null while any of them is still being priced), so
   * the composer can say what is really being offered. On `trade/list` a
   * unit carries `contents` -- the items it HELD when the offer was made,
   * from the host's snapshot, not the live state: the receiver sees what was
   * offered, and if that has since changed the trade is already cancelling.
   */
  storedCount?: number;
  storedPending?: number;
  storedValueCents?: number | null;
  /** `storedValueCents` in the display currency; null when it is. */
  storedValue?: string | null;
  contents?: TradeItem[];
}

export interface TradeOffer {
  tradeId: string;
  /** True when they offered it to you; false when you sent it. */
  incoming: boolean;
  /** 0 pending, 1 completed, 2 cancelled by sender, 3 declined by receiver. */
  status: number;
  /**
   * Why it ended when nobody ended it: a trade carrying a storage unit
   * cancels ITSELF (status 2) when the unit's contents change before it is
   * accepted. Empty for every trade a person resolved.
   */
  cancelReason: string;
  createdAt: number;
  resolvedAt: number;
  with: string;
  withSteamId: string;
  giving: TradeItem[];
  getting: TradeItem[];
  /**
   * What the items on each side are RECKONED to be worth. An estimate, and one
   * that climbs as price lookups land.
   */
  givingCents: number;
  gettingCents: number;
  /**
   * Money in the offer, kept separate from the item valuations above because
   * it is a different kind of number: this is an exact amount that will leave a
   * wallet, not a guess at what a skin is worth. Adding the two would make a
   * figure that is part fact and part estimate.
   *
   * Already formatted by the launcher -- render the string, do not rebuild it.
   * Nothing is held while the offer is pending; the wallets move on accept.
   */
  givingMoney: string;
  givingMoneyCents: number;
  gettingMoney: string;
  gettingMoneyCents: number;
  /**
   * When a pending offer expires, epoch seconds; 0 when the community host
   * has no expiry. The page draws the countdown and disables Accept at zero;
   * the host refuses regardless, so this is a courtesy, not a rule.
   */
  expiresAt: number;
  /** What the sender wrote with the offer. '' when nothing. */
  note: string;
  /** The offer this one answered (a counter), as its trade id; '' when none. */
  counterOf: string;
}

/** A player you blocked. */
export interface BlockedPlayer {
  steamId: string;
  persona: string;
  createdAt: number;
}

export interface TradeSettings {
  /** 0 anyone, 1 friends only, 2 nobody. */
  offersFrom: number;
  /** Also show who is looking for YOUR items on the Looking-for tab. */
  reverseView: boolean;
}

/** One catalog row the Looking-for composer can pick. */
export interface CatalogDefinition {
  definitionId: string;
  name: string;
  /** InventoryItemType: 0 skin, 1 sticker, 2 agent, 3 graffiti, 4 case, 5 key, 6 music kit. */
  itemType: number;
  rarity: number;
}

/** One entry on your Looking-for list. */
export interface TradeWant {
  wantId: string;
  definitionId: string;
  name: string;
  /** Float bounds of the wear buckets ticked; 0..1 is "any wear". */
  wearMin: number;
  wearMax: number;
  /** -1 any, 0 must not be StatTrak, 1 must be. */
  statTrak: number;
  createdAt: number;
}

/**
 * One owner of an item that satisfies a want -- or, in the reverse view, one
 * seeker of an item you own. Either way `steamId` is who the Send offer button
 * addresses and `item` is the item the offer is about.
 */
export interface TradeWantMatch {
  wantId: string;
  steamId: string;
  persona: string;
  /** The same label a friends-list row carries, decided the same way. */
  presence: PresenceLabel;
  online: boolean;
  lastSeenAt: number;
  item: TradeItem;
}

export interface TradeView {
  /** False when the community backend is not up; not an error. */
  available: boolean;
  pending: TradeOffer[];
  history: TradeOffer[];
  /**
   * The display currency, for the figures the page adds up itself (a side's
   * items plus what its storage units hold). Absent when `available` is
   * false. Everything else arrives pre-formatted; see ui/src/money.ts.
   */
  money?: MoneyFormat;
}
