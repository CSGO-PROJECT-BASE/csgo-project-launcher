
import type { AppliedSticker } from './stickers';

/** Why there is no answer; empty when there is one. */
export type SkinDatabaseProblem = '' | 'offline' | 'busy' | 'not_set_up' | 'not_listed' | 'gone' | 'failed';

export interface SkinDatabaseSticker extends AppliedSticker {
  /** Steam's picture address, or empty. */
  picture: string;
  /** In the player's currency; null with no price. */
  price: string | null;
}

/** One skin. The first half is the trade item's shape, so the 3D preview takes it as it is. */
export interface SkinDatabaseRow {
  dbItemId: number;
  name: string;
  artKey: string;
  picture: string;
  rarity: string;
  collection: string;
  isSkin: boolean;
  wear: string | null;
  floatValue: number | null;
  pattern: number | null;
  statTrak: boolean;
  souvenir: boolean;
  stickers: SkinDatabaseSticker[];
  nameTag: string;
  tournament: string;
  /** mint_unbox, drop, ... ; `sourceLabel` is the website's English for it. */
  source: string;
  sourceLabel: string;
  acquiredAt: number;
  ownerSteamId: string;
  ownerName: string;
  priceCents: number | null;
  price: string | null;
}

export interface SkinDatabaseList {
  problem: SkinDatabaseProblem;
  skins: SkinDatabaseRow[];
  total: number;
  /** A value order was asked for and there were no prices to order by. */
  pricesUnavailable: boolean;
}

/** The website's own search names; every value is text. */
export type SkinDatabaseQuery = Record<string, string>;

export type SkinDatabaseChoiceList = 'collections' | 'stickers' | 'tournaments' | 'sources';

export interface SkinDatabaseChoices {
  problem: SkinDatabaseProblem;
  choices: { value: string; label: string }[];
}
