/**
 * Charms.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

/**
 * A sticker's placement, as csgo_gc keeps it: a slide along the gun's surface
 * (across, up: game units), a turn (degrees, clockwise) and a size (1 = the
 * game's).
 */
/** Where a charm hangs (charm_placement.hpp): slid across and up from a sticker slot's own spot. */
export interface CharmPlacement {
  anchor: number;
  across: number;
  up: number;
  /** Degrees, turned about the vertical. */
  rotate: number;
  /** How far it stands off the gun, 0.2 to 0.9. */
  out: number;
}

/** A charm on one of the player's guns. `charmId` 1 Dog Tag, 2 Sticker Slab. */
export interface WeaponCharm {
  itemId: number;
  charmId: number;
  name: string;
  stickerKit: number;
  stickerName: string;
  stickerArtKey: string;
  placement: CharmPlacement;
  /** A CS2 charm (8 Dec 2026): it has a pattern, 0 to 100000. Missing from an older launcher. */
  hasPattern?: boolean;
  pattern?: number;
}

/** The charm on an item, for the mark on its card (inventory/charm-marks). `charmId` 1 Dog Tag, 2 Sticker Slab. */
export interface CharmMark {
  dbItemId: number;
  charmId: number;
  name: string;
  /** For a sticker slab: the sticker inside it. */
  stickerKit: number;
  stickerName: string;
  stickerArtKey: string;
  /** A CS2 charm's own picture, /charms/icons/<id>.png; '' for a slab or a Dog Tag. */
  icon: string;
  hasPattern: boolean;
  pattern: number;
}

/** A CS2 charm's price in one pattern (inventory/charm-price). */
export interface CharmPatternQuote {
  charmId: number;
  pattern: number;
  cents: number;
  /** In the player's currency. */
  price: string;
  /** From a CSFloat listing; false = its usual price (nothing listed, or CSFloat out of reach). */
  fromMarket: boolean;
  /** The patterns the listing was looked for in. */
  low: number;
  high: number;
  listings: number;
}

export interface WeaponCharmsView {
  available: boolean;
  error: string;
  charms: WeaponCharm[];
  dogTagCents: number;
  dogTagPrice: string;
  slabFeeCents: number;
  slabFee: string;
  /** The CS2 charms on sale (6 Dec 2026), ids 101 and up; missing from an older launcher. */
  catalog?: Cs2CharmOnSale[];
}

/** One of CS2's own charms, as the Sticker studio sells it. */
export interface Cs2CharmOnSale {
  id: number;
  name: string;
  /** High Grade, Remarkable, Exotic or Extraordinary. */
  grade: string;
  priceCents: number;
  price: string;
  /** Its picture, /charms/icons/<id>.png. */
  icon: string;
}
