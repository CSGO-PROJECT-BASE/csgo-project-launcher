import type { SkinDatabaseQuery } from '../../bridge/types';

/**
 * What the Skin Database can be narrowed by: the website's ten groups of
 * filters, under its own names. Each filter takes one value, as it does there.
 */
export type SkinKind = '' | 'weapon' | 'knife' | 'glove';
export type SkinSort = 'lowfloat' | 'highfloat' | 'highvalue' | 'lowvalue' | 'newid' | 'oldid';

/** The website has five sticker boxes. */
export const STICKER_SLOTS = 5;

export interface SkinFilters {
  kind: SkinKind;
  floatMin: string;
  floatMax: string;
  statTrak: boolean;
  souvenir: boolean;
  normal: boolean;
  pattern: string;
  stickers: string[];
  rarity: string;
  collection: string;
  tournament: string;
  source: string;
  owner: string;
  ageMin: string;
  ageMax: string;
}

export const NO_SKIN_FILTERS: SkinFilters = {
  kind: '',
  floatMin: '',
  floatMax: '',
  statTrak: false,
  souvenir: false,
  normal: false,
  pattern: '',
  stickers: [],
  rarity: '',
  collection: '',
  tournament: '',
  source: '',
  owner: '',
  ageMin: '',
  ageMax: '',
};

function number(text: string): number | null {
  const clean = text.trim().replace(',', '.');
  if (clean === '') return null;
  const value = Number(clean);
  return Number.isFinite(value) && value >= 0 ? value : Number.NaN;
}

function rangeFine(min: string, max: string, most: number): boolean {
  const lo = number(min);
  const hi = number(max);
  if (Number.isNaN(lo) || Number.isNaN(hi)) return false;
  return (lo ?? 0) <= most && (hi ?? 0) <= most && (lo === null || hi === null || lo <= hi);
}

const whole = (text: string) => text.trim() === '' || /^\d{1,5}$/.test(text.trim());

export const floatFine = (f: SkinFilters) => rangeFine(f.floatMin, f.floatMax, 1);
export const ageFine = (f: SkinFilters) => whole(f.ageMin) && whole(f.ageMax) && rangeFine(f.ageMin, f.ageMax, 99_999);
export const patternFine = (f: SkinFilters) => whole(f.pattern);
export const ownerFine = (f: SkinFilters) => f.owner.trim() === '' || /^\d{17}$/.test(f.owner.trim());
export const filtersFine = (f: SkinFilters) => floatFine(f) && ageFine(f) && patternFine(f) && ownerFine(f);

/** The question for the website, with nothing in it that is not set. */
export function skinQuery(search: string, sort: SkinSort, f: SkinFilters): SkinDatabaseQuery {
  const query: SkinDatabaseQuery = { sort };
  const put = (key: string, value: string) => {
    if (value.trim() !== '') query[key] = value.trim();
  };
  const decimal = (text: string) => String(number(text) ?? '');
  put('search', search);
  put('itemType', f.kind);
  put('minFloat', decimal(f.floatMin));
  put('maxFloat', decimal(f.floatMax));
  put('statTrak', f.statTrak ? 'true' : '');
  put('souvenir', f.souvenir ? 'true' : '');
  put('normal', f.normal ? 'true' : '');
  put('patternSeed', f.pattern);
  put('rarity', f.rarity);
  put('collection', f.collection);
  put('tournamentEventId', f.tournament);
  put('source', f.source);
  put('ownerSteamId', f.owner);
  put('minAge', f.ageMin);
  put('maxAge', f.ageMax);
  f.stickers.slice(0, STICKER_SLOTS).forEach((name, slot) => put(`sticker${slot}`, name));
  return query;
}
