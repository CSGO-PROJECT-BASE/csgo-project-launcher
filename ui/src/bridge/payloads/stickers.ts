/**
 * Stickers and the Sticker Studio.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

import type { MoneyFormat } from '../../money';

/** One sticker of a craft: the player's own item, or one bought first. */
export type CraftStickerPick = {
  slot: number;
  /** The catalog's number for the sticker (its defIndex); the launcher checks it. */
  kit: number;
  placement?: StickerPlacement;
} & (
  | { stickerItemId: number; buy?: undefined }
  | {
      stickerItemId?: undefined;
      /** A sticker the player does not own: bought from the host at the sheet price just before the craft. */
      // 20 Dec 2026: priceCents is the price the tile showed; the host
      // refuses the purchase if its own price is higher.
      buy: { name: string; priceCents?: number };
    }
);

export interface CraftResult {
  /**
   * False when stickers were bought but the craft was then refused: they
   * are in the inventory (nothing charged twice) and `bought` names them by
   * slot, so the studio keeps them on the gun as owned stickers. Missing
   * from a launcher older than 6 Nov 2026, which never bought anything.
   */
  crafted?: boolean;
  message: string;
  stickers: AppliedSticker[];
  /** The stickers bought for this craft, by slot, with their new local ids. */
  bought?: { slot: number; stickerItemId: number; name: string }[];
}

export interface StudioStickerMatch {
  name: string;
  /** The catalog's number for the sticker (its defIndex): what the host sells by. */
  kit: number;
  rarity: string;
  /** The sheet price, or the flat price for a sticker the sheet cannot value: every match is for sale. */
  price: string;
  priceCents: number;
  /** Empty for a `names` lookup (the tray has the picture) and for a sticker with no artwork. */
  artKey: string;
}

export interface StudioStickerSearch {
  items: StudioStickerMatch[];
  signedIn: boolean;
  wallet: string;
  walletCents: number;
  /** The display currency the strings are in, for the one sum the studio adds up itself. */
  money: MoneyFormat;
  /** More matched than `limit`; the player should narrow the search. */
  truncated: boolean;
}

export interface AppliedSticker {
  /** The sticker kit id. Stable, and unique per sticker design. */
  kit: number;
  /** 0-based slot on the weapon. Slots are positional and can have gaps. */
  slot: number;
  /** "Sticker | Titan | Katowice 2014", or empty when unknown. */
  name: string;
  /** Opaque key for `items/images`; empty when the kit could not be named. */
  artKey: string;
  /** Scrape wear, 0 (pristine) to 1. */
  wear: number;
  /**
   * Where the player put it when they moved it off its slot's own spot
   * (csgo_gc's free sticker placement, 20 Oct 2026); absent when it sits on
   * the slot's spot. Handed back to `items/preview` so the 3D viewer draws
   * it there.
   */
  placement?: StickerPlacement;
}

export interface StickerPlacement {
  across: number;
  up: number;
  rotate: number;
  size: number;
}
