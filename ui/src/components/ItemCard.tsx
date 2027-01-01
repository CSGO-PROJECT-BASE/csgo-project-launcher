import { memo, useEffect, useLayoutEffect, useMemo, useRef, useState } from 'react';

import type { AppliedSticker, FloatNote } from '../bridge/types';
import { charmMarkLabel, useCharmMark, useCharmMarkPicture } from '../charmMarks';
import { useT } from '../i18n/i18n';
import { formatMoney, type MoneyFormat } from '../money';
import { rarityLabelKey } from '../pages/itemFilters';
import { formatFloat, wearNameKey, WEAR_BUCKETS } from '../wear';
import { Icon } from './Icon';
import './ItemCard.css';

/**
 * ONE card for one item, wherever an item is shown.
 *
 * This started life inside Inventory.tsx, while trades and profiles drew the
 * same items as 46x32 chips. That was not a size decision so much as an
 * accident of where the code lived: the chip could not show a float, a pattern
 * or a sticker, so a trade screen quietly described less of an item than the
 * backpack did -- on the one screen where knowing exactly which item you are
 * looking at is the whole point.
 *
 * So the card moved out here and the chip is gone. An item now looks the same
 * in the grid, in the composer, in an offer and on a profile, and there is one
 * place to change what a card says.
 *
 * It renders; it decides nothing. Prices, rarity words, wear buckets, pattern
 * tiers and sticker names all arrive resolved from the launcher, because every
 * one of those is a rule and a second copy of a rule in TypeScript is a second
 * rule.
 */

/**
 * Money, in the launcher's cents. Formatting a price is not a rule.
 *
 * With `money` -- the display currency the reply that carried the cents also
 * carried -- this writes the amount the way the launcher does, in the currency
 * the player picked. Without it the cents are printed as the dollars they are,
 * which is only right for a launcher set to USD: every reply that lets a page
 * add cents up now sends `money`, so pass it through.
 */
export function formatCents(cents: number, money?: MoneyFormat | null): string {
  if (money) return formatMoney(cents, money);
  return `$${(cents / 100).toLocaleString(undefined, {
    minimumFractionDigits: 2,
    maximumFractionDigits: 2,
  })}`;
}

/**
 * The game's two-part item name (R2, 20 Oct 2026): the weapon, and the finish
 * after " | ". The quality is drawn from the flags, in its own colour, so a
 * name that already carries it ("StatTrak™ AK-47 | Slate", as some rows send)
 * has it taken off rather than printed twice. Anything without a " | "
 * (stickers, cases, keys) is all weapon and no finish.
 */
export function splitItemName(name: string, statTrak: boolean, souvenir: boolean): { weapon: string; finish: string } {
  let plain = name;
  if (statTrak) plain = plain.replace(/^StatTrak\u2122\s*/, '');
  if (souvenir) plain = plain.replace(/^Souvenir\s+/, '');
  const bar = plain.indexOf(' | ');
  return bar >= 0 ? { weapon: plain.slice(0, bar), finish: plain.slice(bar + 3) } : { weapon: plain, finish: '' };
}

/** Rarity -> the class that colours a card's edge and its label. */
export function rarityClass(rarity: string): string {
  const key = rarity.toLowerCase().replace(/[^a-z]/g, '');
  const known = [
    'consumer', 'industrial', 'milspec', 'restricted', 'classified', 'covert', 'contraband', 'gold',
  ];
  return known.includes(key) ? key : 'consumer';
}

/**
 * What a card needs, from whichever of the three shapes the launcher sends.
 *
 * InventoryEntry and TradeItem describe the same items with different fields
 * available -- a trade row has no collection or pattern, because the trade
 * queries do not join for them. Everything optional here is a field one source
 * genuinely does not carry, and the card simply leaves out what it was not
 * given rather than printing a placeholder for it.
 */
export interface CardItem {
  artKey: string;
  /**
   * The item's permanent id, where the source carries one (inventory, trade
   * and auction rows all do). The charm mark is looked up by it (11 Dec 2026).
   */
  dbItemId?: number;
  name: string;
  rarity: string;
  statTrak: boolean;
  souvenir: boolean;
  isSkin: boolean;
  wear: string | null;
  floatValue: number | null;
  stickers: AppliedSticker[];
  priceKnown: boolean;
  priceCents: number | null;
  /** The launcher's own formatting, in the player's currency, when it sent one. */
  price?: string | null;
  collection?: string;
  pattern?: number | null;
  patternTier?: number;
  /** What the special version is called ("Blue gem", "Gold cat"), for the badge's hover text. */
  patternLabel?: string;
  statTrakKills?: number;
  nameTag?: string;
  locked?: boolean;
  /**
   * On the player's not-for-trade list: never shown on anyone's Looking-for
   * board, and an offer asking for it is refused. Drawn as a mark on the
   * card; a control only where `onNoOffers` is given.
   */
  noOffers?: boolean;
  /** Teams the item is equipped for; drawn as a badge on the artwork. */
  equipped?: ('T' | 'CT')[];

  /**
   * What is inside, when this card is a storage unit.
   *
   * Optional because the trade composer and the offer rows build CardItems of
   * their own and have no units to describe. Absent reads as "not a unit",
   * which is what every one of those rows is.
   */
  storedCount?: number;
  storedPending?: number;
  storedValue?: string | null;
  storedValueCents?: number | null;

  /**
   * Float medal: 1, 2 or 3 when this is the lowest, second- or third-lowest
   * float of this exact skin across every player on the host. The host
   * decides (see inventory/float-ranks); the card only wears it. Absent or 0
   * is no medal, which is nearly every card. `floatRankOf` is the field size,
   * for the tooltip.
   */
  floatRank?: number;
  floatRankOf?: number;
  /**
   * 8 Nov 2026: 1, 2 or 3 when this is the highest, second- or third-highest
   * float of this exact skin on the host. Drawn as a cracked medal in the
   * same corner, never together with floatRank.
   */
  floatWorstRank?: number;

  /**
   * The launcher's word on the float (12 Oct 2026): 'best' is within the
   * lowest 1% this skin can roll, 'low' is low for its wear name. Drawn as a
   * green mark on the artwork's top-left corner. Only the trade-up picker
   * sends it for now; absent or '' draws nothing.
   */
  floatNote?: FloatNote;
}

/** 1 -> gold, 2 -> silver, 3 -> bronze; anything else is no medal. */
export function medalClass(rank: number | undefined): 'gold' | 'silver' | 'bronze' | null {
  return rank === 1 ? 'gold' : rank === 2 ? 'silver' : rank === 3 ? 'bronze' : null;
}

/**
 * Every image key one card needs -- the item's, and one per named sticker.
 *
 * Pages ask for artwork a screenful at a time, so they need to know what a
 * screenful actually costs. Having the card own this is what stops a page
 * requesting item art and then wondering why the stickers stayed blank.
 */
export function cardArtKeys(item: CardItem): string[] {
  const keys = [item.artKey];
  for (const sticker of item.stickers ?? []) {
    if (sticker.artKey) keys.push(sticker.artKey);
  }
  return keys;
}

interface ItemCardProps {
  item: CardItem;
  /** The whole resolved-artwork map; the card picks out what it needs. */
  images: Map<string, string>;
  selected?: boolean;
  busy?: boolean;
  /** Given only where an item is a control. A history row is a record. */
  onToggle?: () => void;
  /** Given only in your own backpack -- nothing else can lock an item. */
  onLock?: () => void;
  /** Given only in your own backpack: toggles the not-for-trade mark. */
  onNoOffers?: () => void;
  /**
   * Given only for a storage unit with something in it. Renders the unit's
   * CONTENTS control: a button of its own, outside the card's click target,
   * because the card's click already means "select this item" and a click
   * that both selected a unit and opened it would put a checkmark on
   * something the player only wanted to look inside. Hover previews; this
   * button pins (and Enter/Space on it, so the popover is not mouse-only).
   */
  onContents?: () => void;
  /** Whether the contents popover is pinned open for this card. */
  contentsOpen?: boolean;
  /**
   * Opens the 3D preview of this item. Given where an item can be looked at in
   * 3D; like the padlock it sits outside the card's click target.
   */
  onInspect?: () => void;
  /**
   * What the 3D button says (its tooltip and accessible name) when it opens
   * something other than the inspect window -- the Loadout picker's
   * "Preview in hand" (20 Oct 2026). Defaults to Inspect.
   */
  inspectLabel?: string;
  /**
   * 'compact' is the same card at two thirds the height, for rows that list
   * several offers at once. It drops the collection and the pattern line and
   * nothing else -- notably NOT the stickers, which are the reason the size
   * went up in the first place.
   *
   * 'row' (8 Oct 2026) lays the same card out sideways -- picture on the
   * left, words beside it, price on the right -- for trade offers, where a
   * stack of upright cards one per line made a single offer three screens
   * tall. It is a record, never a control: no selection, no padlock.
   */
  variant?: 'full' | 'compact' | 'row';
}

/**
 * The charm mark (11 Dec 2026): a small tile saying the item carries a charm
 * or a sticker slab. A slab shows the sticker inside it, a charm its own
 * picture, and hovering names it ("Sticker Slab: Crown (Foil)"). Draws
 * nothing for an item without one. Also used by the Loadout's slots.
 */
export function CharmMarkTile({ dbItemId, className = '' }: { dbItemId?: number; className?: string }) {
  const t = useT();
  const charm = useCharmMark(dbItemId);
  const art = useCharmMarkPicture(charm);
  if (!charm) return null;
  const label = charmMarkLabel(charm, t);
  return (
    <span
      className={`card__sticker card__sticker--charm${charm.charmId === 2 ? ' card__sticker--slab' : ''}${className ? ` ${className}` : ''}`}
      title={label}
    >
      {art ? <img src={art} alt={label} loading="lazy" /> : <span className="card__sticker-blank" aria-label={label} />}
    </span>
  );
}

/** The strip of applied stickers, along the bottom of the artwork. */
function StickerStrip({
  stickers,
  images,
  dbItemId,
}: {
  stickers: AppliedSticker[];
  images: Map<string, string>;
  dbItemId?: number;
}) {
  const t = useT();
  // The charm mark (11 Dec 2026): first in the strip, so it is never the one
  // cut off when a gun also wears four stickers.
  const charm = useCharmMark(dbItemId);
  if ((!stickers || stickers.length === 0) && !charm) return null;
  return (
    <span className="card__stickers">
      <CharmMarkTile dbItemId={dbItemId} />
      {(stickers ?? []).map((sticker) => {
        const art = sticker.artKey ? images.get(sticker.artKey) : undefined;
        // Scrape is stored per slot and has never been visible anywhere. It
        // reads as a percentage because that is how a player thinks about a
        // half-scraped sticker, and it is omitted at zero rather than printed
        // as "0% scraped", which nobody needs told.
        const named = sticker.name || t('itm.card.stickerKit').replace('{kit}', String(sticker.kit));
        const label =
          sticker.wear > 0
            ? t('itm.card.stickerScraped')
                .replace('{sticker}', named)
                .replace('{n}', String(Math.round(sticker.wear * 100)))
            : named;
        return (
          <span className="card__sticker" key={`${sticker.slot}-${sticker.kit}`} title={label}>
            {art ? (
              <img src={art} alt={label} loading="lazy" />
            ) : (
              // A sticker the launcher could not name, or whose art has not
              // landed yet, is still a sticker that is on this weapon. The
              // slot number is the honest thing to draw in the meantime.
              <span className="card__sticker-blank" aria-label={label}>
                {sticker.slot + 1}
              </span>
            )}
          </span>
        );
      })}
    </span>
  );
}

/**
 * Whether two lists on a card (its stickers, the teams it is equipped for)
 * hold the same things (7 Oct 2026). Every read of the inventory builds new
 * lists, so comparing them as objects said "different" for every card after
 * every price update, and the whole grid was drawn again for nothing.
 */
function sameList(before: unknown, after: unknown): boolean {
  if (!Array.isArray(before) || !Array.isArray(after) || before.length !== after.length) return false;
  for (let index = 0; index < before.length; index += 1) {
    const a: unknown = before[index];
    const b: unknown = after[index];
    if (a === b) continue;
    if (typeof a !== 'object' || typeof b !== 'object' || a === null || b === null) return false;
    const left = a as Record<string, unknown>;
    const right = b as Record<string, unknown>;
    const keys = Object.keys(left);
    if (keys.length !== Object.keys(right).length) return false;
    for (const key of keys) {
      if (left[key] !== right[key]) return false;
    }
  }
  return true;
}

/** Whether two cards' items would draw the same: same object, or same fields. */
function sameCardItem(before: CardItem, after: CardItem): boolean {
  if (before === after) return true;
  const a = before as unknown as Record<string, unknown>;
  const b = after as unknown as Record<string, unknown>;
  const keys = Object.keys(a);
  if (keys.length !== Object.keys(b).length) return false;
  for (const key of keys) {
    if (a[key] !== b[key] && !sameList(a[key], b[key])) return false;
  }
  return true;
}

/** Whether the artwork this one card draws is the same in both maps. */
function sameCardArt(item: CardItem, before: Map<string, string>, after: Map<string, string>): boolean {
  if (before === after) return true;
  if (before.get(item.artKey) !== after.get(item.artKey)) return false;
  for (const sticker of item.stickers ?? []) {
    if (sticker.artKey && before.get(sticker.artKey) !== after.get(sticker.artKey)) return false;
  }
  return true;
}

/** The card's controls, by the same names as the props, but never changing. */
interface CardHandlers {
  onToggle: () => void;
  onLock: () => void;
  onNoOffers: () => void;
  onContents: () => void;
  onInspect: () => void;
}

interface ItemCardViewProps {
  item: CardItem;
  images: Map<string, string>;
  selected: boolean;
  busy: boolean;
  contentsOpen: boolean;
  variant: 'full' | 'compact' | 'row';
  /** Which controls the page gave; the handlers below call whatever it gave last. */
  canToggle: boolean;
  canLock: boolean;
  canNoOffers: boolean;
  canContents: boolean;
  canInspect: boolean;
  inspectLabel?: string;
  handlers: CardHandlers;
}

/**
 * One card, wherever an item is shown.
 *
 * The card is only drawn again when something IT shows has changed. Pages
 * hand every card the whole artwork map and fresh click functions each time
 * they draw, so before this a trade composer with two big inventories drew
 * every card again for each batch of pictures that arrived and for each key
 * typed in the note. The click functions are kept in a ref instead (always
 * the latest the page gave), so they never count as a change.
 */
export function ItemCard({
  item,
  images,
  selected = false,
  busy = false,
  onToggle,
  onLock,
  onNoOffers,
  onContents,
  contentsOpen = false,
  onInspect,
  inspectLabel,
  variant = 'full',
}: ItemCardProps) {
  const latest = useRef({ onToggle, onLock, onNoOffers, onContents, onInspect });
  // Set after every draw and before the browser can deliver a click.
  useLayoutEffect(() => {
    latest.current = { onToggle, onLock, onNoOffers, onContents, onInspect };
  });
  const handlers = useMemo<CardHandlers>(
    () => ({
      onToggle: () => latest.current.onToggle?.(),
      onLock: () => latest.current.onLock?.(),
      onNoOffers: () => latest.current.onNoOffers?.(),
      onContents: () => latest.current.onContents?.(),
      onInspect: () => latest.current.onInspect?.(),
    }),
    [],
  );
  return (
    <ItemCardView
      item={item}
      images={images}
      selected={selected}
      busy={busy}
      contentsOpen={contentsOpen}
      variant={variant}
      canToggle={onToggle !== undefined}
      canLock={onLock !== undefined}
      canNoOffers={onNoOffers !== undefined}
      canContents={onContents !== undefined}
      canInspect={onInspect !== undefined}
      inspectLabel={inspectLabel}
      handlers={handlers}
    />
  );
}

const ItemCardView = memo(function ItemCardView({
  item,
  images,
  selected,
  busy,
  contentsOpen,
  variant,
  canToggle,
  canLock,
  canNoOffers,
  canContents,
  canInspect,
  inspectLabel,
  handlers,
}: ItemCardViewProps) {
  const t = useT();
  const [artFailed, setArtFailed] = useState(false);
  const image = images.get(item.artKey);
  // 18 Oct 2026: a picture that failed to load is tried again -- twice, a
  // few seconds apart, with a throwaway query on the address so the browser
  // does not hand back its cached failure. The image CDN refuses some
  // requests when a page asks for a few hundred pictures at once, and one
  // refusal used to leave the card on "No image" for as long as it existed.
  const [artTry, setArtTry] = useState(0);
  useEffect(() => {
    setArtFailed(false);
    setArtTry(0);
  }, [image]);
  useEffect(() => {
    if (!artFailed || artTry >= 2) return undefined;
    const timer = window.setTimeout(() => {
      setArtTry((n) => n + 1);
      setArtFailed(false);
    }, artTry === 0 ? 2500 : 10000);
    return () => window.clearTimeout(timer);
  }, [artFailed, artTry]);
  const artSrc = image && artTry > 0 ? `${image}${image.includes('?') ? '&' : '?'}retry=${artTry}` : image;
  const showArt = image !== undefined && image !== '' && !artFailed;

  // StatTrak and Souvenir are separate market items; the card labels them so
  // they cannot be mistaken for the plain version at a glance.
  // "StatTrak™" is a trademark and stays as it is in every language.
  const split = splitItemName(item.name, item.statTrak, item.souvenir);
  const plainName = split.finish ? `${split.weapon} | ${split.finish}` : split.weapon;
  const displayName = item.souvenir
    ? t('itm.card.souvenirName').replace('{name}', plainName)
    : item.statTrak
      ? `StatTrak™ ${plainName}`
      : plainName;
  const rarityKey = rarityLabelKey(item.rarity);
  const rarityText = rarityKey ? t(rarityKey) : item.rarity;
  const wearKey = item.wear ? wearNameKey(item.wear) : null;
  const wearText = wearKey ? t(wearKey) : item.wear;
  const floatText = item.floatValue !== null ? formatFloat(item.floatValue) : '';
  const nameTone = item.souvenir ? 'souvenir' : item.statTrak ? 'stattrak' : 'plain';
  // The game's two-line name (20 Oct 2026): weapon in bold, finish under it
  // in regular weight, the quality in its own colour in front of the weapon.
  // Anything without a " | " (stickers, cases, keys) stays one line.
  const qualityPrefix = item.souvenir
    ? t('itm.card.souvenirName').replace('{name}', '').trim()
    : item.statTrak
      ? 'StatTrak™'
      : '';
  const { weapon: weaponPart, finish: finishPart } = split;
  const wearShort = item.wear ? (WEAR_BUCKETS.find((bucket) => bucket.label === item.wear)?.short ?? item.wear) : '';
  // What the tile no longer prints (collection, pattern, StatTrak kills)
  // stays one hover away, and in Inspect.
  const detailTitle = [
    displayName,
    rarityText,
    item.collection,
    item.isSkin && item.floatValue !== null
      ? (wearText ? t('itm.card.floatWear').replace('{value}', floatText).replace('{wear}', wearText) : t('itm.card.float').replace('{value}', floatText))
      : null,
    item.pattern != null ? t('itm.card.pattern').replace('{n}', String(item.pattern)) : null,
    item.statTrak && item.statTrakKills !== undefined ? t('itm.card.stKillsTitle').replace('{n}', String(item.statTrakKills)) : null,
  ].filter(Boolean).join('\n');

  // Three states, never collapsed: a price still resolving is not "no price",
  // and neither of those means the item is worth nothing. `price` is the
  // launcher's own string where it sent one; formatCents covers the trade
  // shapes, which carry cents and no formatting.
  //
  // A STORAGE UNIT with something in it wears its contents' value as its
  // price. The unit itself is worth next to nothing and nothing else on the
  // card is where a player looks for "what is this worth", so a badge saying
  // "No price" over four knives was the wrong answer in the right place. The
  // three-state rule still holds: while any of the contents is unpriced the
  // badge says so rather than showing a partial total as a total.
  const holdsItems = (item.storedCount ?? 0) > 0;

  // The medal. A shade over the whole card AND a badge on the artwork: the
  // shade is what a player sees scrolling past, the badge is what says which
  // of the three it is, and the title says what it beat.
  const medal = item.isSkin ? medalClass(item.floatRank) : null;
  const medalTitle = medal
    ? (item.floatRankOf ? t('itm.card.medalOf') : t('itm.card.medal'))
        .replace('{rank}', String(item.floatRank))
        .replace('{name}', item.name)
        .replace('{total}', String(item.floatRankOf ?? ''))
    : '';
  // The cracked medal (8 Nov 2026): the highest floats, in the same corner.
  const worstMedal = item.isSkin && !medal ? medalClass(item.floatWorstRank) : null;
  const worstTitle = worstMedal
    ? (item.floatRankOf ? t('itm.card.worstMedalOf') : t('itm.card.worstMedal'))
        .replace('{rank}', String(item.floatWorstRank))
        .replace('{name}', item.name)
        .replace('{total}', String(item.floatRankOf ?? ''))
    : '';
  const storedText = holdsItems
    ? (item.storedValue ??
      (item.storedValueCents != null ? formatCents(item.storedValueCents) : null))
    : null;
  const priceText = holdsItems
    ? (storedText ?? '…')
    : item.priceKnown
      ? (item.price ?? (item.priceCents !== null ? formatCents(item.priceCents) : t('itm.card.noPrice')))
      : '…';
  const priceTone = holdsItems
    ? storedText !== null
      ? ''
      : ' card__price--pending'
    : item.priceKnown
      ? (item.price ?? item.priceCents) !== null
        ? ''
        : ' card__price--none'
      : ' card__price--pending';

  const body = (
    <>
      <span className="card__render">
        {showArt ? (
          <img
            className="card__art"
            src={artSrc}
            alt=""
            loading="lazy"
            onError={() => setArtFailed(true)}
          />
        ) : (
          <span className="card__art-placeholder">{image === undefined ? '' : t('itm.card.noImage')}</span>
        )}

        <StickerStrip stickers={item.stickers} images={images} dbItemId={item.dbItemId} />

        {medal && (
          <span className={`card__medal card__medal--${medal}`} title={medalTitle}>
            <Icon name="medal" size={14} />
            <span className="card__medal-rank">#{item.floatRank}</span>
          </span>
        )}
        {worstMedal && (
          <span className={`card__medal card__medal--worst card__medal--worst-${worstMedal}`} title={worstTitle}>
            <Icon name="medal-broken" size={14} />
            <span className="card__medal-rank">#{item.floatWorstRank}</span>
          </span>
        )}

        {item.isSkin && item.floatNote && (
          <span
            className={`card__floatnote card__floatnote--${item.floatNote}${canLock ? ' card__floatnote--by-lock' : ''}`}
            title={
              item.floatNote === 'best'
                ? t('itm.card.floatBestTitle')
                : t('itm.card.floatLowTitle').replace('{wear}', wearText ?? '')
            }
          >
            {item.floatNote === 'best' ? t('itm.card.floatBest') : t('itm.card.floatLow')}
          </span>
        )}

        {(item.patternTier ?? 0) > 0 && (
          <span
            className="card__tier"
            title={item.patternLabel ? `${t('itm.card.premiumPattern')}: ${item.patternLabel}` : t('itm.card.premiumPattern')}
          >
            T{item.patternTier}
          </span>
        )}

        {item.equipped && item.equipped.length > 0 && (
          <span
            className="card__equipped"
            title={
              item.equipped.length > 1
                ? t('itm.card.equippedBoth')
                : t('itm.card.equippedFor').replace('{team}', item.equipped[0] ?? '')
            }
          >
            {item.equipped.map((team) => (
              <span key={team} className={`card__team card__team--${team.toLowerCase()}`}>
                {team}
              </span>
            ))}
          </span>
        )}

        <span className="card__bar" aria-hidden="true" />
      </span>

      <span className={`card__name card__name--${nameTone}`} title={detailTitle}>
        <span className="card__weapon">
          {qualityPrefix && <span className="card__quality">{qualityPrefix} </span>}
          {weaponPart}
        </span>
        {finishPart && <span className="card__finish">{finishPart}</span>}
      </span>
      <span className={`card__rarity card__rarity--${rarityClass(item.rarity)}`}>
        {rarityText}
      </span>
      <span className="card__line">
      {item.isSkin && item.floatValue !== null && (
        // UP TO TEN DECIMAL PLACES, not three.
        //
        // The wear is a 32-bit float in the game and in the database, and the
        // bridge widens it to a double before serialising at %.17g -- so what
        // arrives here is the exact stored value, not an approximation of it.
        // Three places rounded away everything that makes one Field-Tested
        // different from another: two 0.249 skins can be worlds apart in price,
        // and the number that says which is the fourth digit onward. Padding
        // zeros are dropped (8 Oct 2026): "0.0089" is the value, "0.0089000000"
        // only looked more exact.
        //
        // The wear name is its own piece and moves onto a second line when the
        // two do not fit side by side (8 Oct 2026). It used to be cut to
        // "(Fa..." at the end of one line, which is no use to anybody.
        // `title` puts the whole line back on hover regardless.
        <span
          className="card__float"
          title={
            wearText
              ? t('itm.card.floatWear')
                  .replace('{value}', floatText)
                  .replace('{wear}', wearText)
              : t('itm.card.float').replace('{value}', floatText)
          }
        >
          {wearShort && <span className="card__wear">{wearShort}</span>}
          <span className="card__float-value">{floatText}</span>
        </span>
      )}
      {/* A trade row has no float join, so it carries the wear bucket alone.
          Printing it here means the composer still says Field-Tested. */}
      {item.isSkin && item.floatValue === null && item.wear && (
        <span className="card__float">{wearText}</span>
      )}
        <span className={`card__price${priceTone}`}>{priceText}</span>
      </span>
      {/* WHAT IS IN THE UNIT.
          Storage units are the one card whose value is not its own: the unit
          is worth almost nothing and the four knives inside it are not rows,
          so without this line a player's most valuable holding is invisible.
          Contents still being priced say so rather than showing a partial
          total -- an under-count presented as a total is worse than a wait. */}
      {holdsItems && (
        <span
          className="card__stored"
          title={t('itm.card.storedTitle').replace('{n}', String(item.storedCount))}
        >
          {t('itm.card.stored').replace('{n}', String(item.storedCount))}
          {/* The value moved up to the price badge; this line only still
              says how many are unpriced, while any are. */}
          {(item.storedPending ?? 0) > 0 && (
            <span className="card__stored-value">
              {t('itm.card.pricing').replace('{n}', String(item.storedPending))}
            </span>
          )}
        </span>
      )}
    </>
  );

  const className =
    `card${variant === 'compact' ? ' card--compact' : variant === 'row' ? ' card--row' : ''} card--${rarityClass(item.rarity)}` +
    (medal ? ` card--medal-${medal}` : worstMedal ? ' card--medal-worst' : '') +
    (selected ? ' card--selected' : '');

  return (
    <article className={className}>
      {/* The lock is its own control ABOVE the card's click target, for the
          same reason the classic hit-test registers it first: pressing the
          padlock must not also select the item under it. */}
      {canLock && (
        <button
          type="button"
          className={`card__lock${item.locked ? ' card__lock--on' : ''}`}
          title={item.locked ? t('itm.card.locked') : t('itm.card.lock')}
          aria-pressed={item.locked}
          disabled={busy}
          onClick={handlers.onLock}
        >
          <Icon name={item.locked ? 'lock' : 'unlock'} size={14} />
        </button>
      )}

      {/* The not-for-trade mark: the padlock's sibling, under it, and like it
          outside the card's click target. A control in your own backpack; a
          plain mark anywhere else the item is drawn. */}
      {canNoOffers ? (
        <button
          type="button"
          className={`card__nooffers${item.noOffers ? ' card__nooffers--on' : ''}`}
          title={
            item.noOffers ? t('itm.card.noOffersOn') : t('itm.card.noOffersMark')
          }
          aria-pressed={item.noOffers}
          disabled={busy}
          onClick={handlers.onNoOffers}
        >
          <Icon name="no-trade" size={14} />
        </button>
      ) : (
        item.noOffers && (
          <span className="card__nooffers card__nooffers--on card__nooffers--static" title={t('itm.card.notForTrade')}>
            <Icon name="no-trade" size={14} />
          </span>
        )
      )}

      {canInspect && (
        <button
          type="button"
          className="card__inspect"
          title={inspectLabel ?? t('itm.preview.open')}
          aria-label={inspectLabel ?? t('itm.preview.open')}
          aria-haspopup="dialog"
          onClick={handlers.onInspect}
        >
          <Icon name="inspect" size={16} />
        </button>
      )}

      {canToggle ? (
        <button type="button" className="card__body" aria-pressed={selected} onClick={handlers.onToggle}>
          {body}
        </button>
      ) : (
        // Not a button. A history row and a profile backpack are records, and
        // making every item of every past trade a focus stop would bury the
        // page's real controls in them.
        <span className="card__body card__body--static">{body}</span>
      )}

      {selected && (
        <span className="card__check" aria-hidden="true">
          <Icon name="check" size={16} />
        </span>
      )}

      {canContents && (
        <button
          type="button"
          className={`card__contents${contentsOpen ? ' card__contents--on' : ''}`}
          title={contentsOpen ? t('itm.card.closeContents') : t('itm.card.showContents')}
          aria-label={contentsOpen ? t('itm.card.closeContents') : t('itm.card.showContents')}
          aria-haspopup="dialog"
          aria-expanded={contentsOpen}
          disabled={busy}
          onClick={handlers.onContents}
        >
          {/* A word beside the box (8 Oct 2026): the box alone did not say
              what it was for, and the hover panel tells players to press it. */}
          <Icon name="storage" size={14} />
          <span className="card__contents-label">{t('itm.card.contents')}</span>
        </button>
      )}
    </article>
  );
}, sameCardView);

function sameCardView(before: ItemCardViewProps, after: ItemCardViewProps): boolean {
  return (
    before.selected === after.selected &&
    before.busy === after.busy &&
    before.contentsOpen === after.contentsOpen &&
    before.variant === after.variant &&
    before.canToggle === after.canToggle &&
    before.canLock === after.canLock &&
    before.canNoOffers === after.canNoOffers &&
    before.canContents === after.canContents &&
    before.canInspect === after.canInspect &&
    before.inspectLabel === after.inspectLabel &&
    before.handlers === after.handlers &&
    sameCardItem(before.item, after.item) &&
    sameCardArt(after.item, before.images, after.images)
  );
}
