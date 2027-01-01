// A skin's coloured name.

import type { SkinDatabaseRow } from '../../bridge/types';
import { useT } from '../../i18n/i18n';
import type { MessageKey } from '../../i18n/catalog';
import { rarityLabelKey } from '../../pages/itemFilters';
import { WEAR_BUCKETS, wearNameKey } from '../../wear';

const STAR = '\u2605 ';

/** The skin's whole name, coloured the way the game colours StatTrak and Souvenir. */
export function SkinName({ skin }: { skin: SkinDatabaseRow }) {
  const t = useT();
  const star = skin.name.startsWith(STAR);
  const full = skin.statTrak ? `${star ? STAR : ''}StatTrak\u2122 ${star ? skin.name.slice(STAR.length) : skin.name}` : skin.name;
  const tone = skin.statTrak ? ' skindb__name--stattrak' : skin.souvenir ? ' skindb__name--souvenir' : '';
  return (
    <span className={`skindb__name${tone}`} dir="auto">
      {skin.souvenir ? t('itm.card.souvenirName').replace('{name}', full) : full}
    </span>
  );
}

/** A 0 to 1 bar in the five wear bands, with a mark where this float sits. */
export function FloatBar({ value }: { value: number }) {
  return (
    <span className="skindb__float-bar" aria-hidden="true">
      {WEAR_BUCKETS.map((band) => (
        <span
          key={band.id}
          className={`skindb__band skindb__band--${band.id.toLowerCase()}`}
          style={{ flexGrow: band.max - band.min }}
        />
      ))}
      <span className="skindb__float-mark" style={{ insetInlineStart: `${Math.min(1, Math.max(0, value)) * 100}%` }} />
    </span>
  );
}

/** Where a skin came from; one the website adds later shows in its own words. */
const SOURCE_WORDS: Record<string, MessageKey> = {
  mint_unbox: 'skindb.source.unbox',
  mint_purchase: 'skindb.source.purchase',
  mint_tradeup: 'skindb.source.tradeup',
  mint_red_tradeup: 'skindb.source.redTradeup',
  drop: 'skindb.source.drop',
  season_reward: 'itm.hist.reason.season',
};

/** The database's fixed words in the player's language. */
export function useSkinWords(): {
  wear: (skin: SkinDatabaseRow) => string;
  rarity: (skin: SkinDatabaseRow) => string;
  source: (value: string, label: string) => string;
} {
  const t = useT();
  return {
    wear: (skin) => {
      const key = skin.wear ? wearNameKey(skin.wear) : null;
      return key ? t(key) : (skin.wear ?? '');
    },
    rarity: (skin) => {
      const key = rarityLabelKey(skin.rarity);
      return key ? t(key) : skin.rarity;
    },
    source: (value, label) => {
      const key = SOURCE_WORDS[value];
      return key ? t(key) : label;
    },
  };
}
