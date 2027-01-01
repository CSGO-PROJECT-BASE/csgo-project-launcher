import { useCallback, useState } from 'react';
import type { ReactNode } from 'react';

import { ItemPreview3D } from '../ItemPreview3D';
import type { ItemPreviewSource } from '../ItemPreview3D';
import type { InspectDetail } from './InspectFacts';
import type { AppliedSticker } from '../../bridge/types';
import { formatFloat } from '../../wear';

/**
 * Opening the 3D preview of an item that is NOT in this launcher's own
 * backpack: a trade offer, the composer's two sides, a profile showcase, a
 * player's inventory page, a Looking-for match. Those rows are TradeItems --
 * the host's shape, with the name, float, paint seed and stickers the
 * preview needs -- and `items/preview` takes exactly that, by name.
 *
 * One hook per page: `inspect(item)` opens the window, `element` is the
 * window to render once at the bottom of the page.
 */

/** What a card has to carry for the 3D button to make sense on it. */
export interface InspectableItem {
  dbItemId: number;
  name: string;
  isSkin: boolean;
  statTrak: boolean;
  /** The count the StatTrak counter shows, when the row carries it. */
  statTrakKills?: number;
  wear: string | null;
  floatValue: number | null;
  pattern?: number | null;
  stickers: AppliedSticker[];
  /** Either marks a storage unit, which has no model. */
  storedCount?: number;
  contents?: unknown;
  /** "Stickers" / "Sticker" mark a sticker, which is shown on its own card. */
  collection?: string;
  itemType?: string;
}

/**
 * The vanilla knives, exactly as the launcher names them (12 Oct 2026).
 *
 * A knife with no finish is stored under its plain name -- "Karambit", not
 * "★ Karambit" -- the rows in src/base_item_catalog.hpp. It is not a skin
 * (no float, no wear, no pattern), so the old check (isSkin, or a name
 * starting with the star) never gave it the 3D button, even though the
 * viewer draws it fine: the plain knife model with no paint on it.
 * Keep this list in step with the "vanilla knives" block there.
 */
const VANILLA_KNIVES: ReadonlySet<string> = new Set([
  'Bayonet',
  'Classic Knife',
  'Flip Knife',
  'Gut Knife',
  'Karambit',
  'M9 Bayonet',
  'Huntsman Knife',
  'Falchion Knife',
  'Bowie Knife',
  'Butterfly Knife',
  'Shadow Daggers',
  'Paracord Knife',
  'Survival Knife',
  'Ursus Knife',
  'Navaja Knife',
  'Nomad Knife',
  'Stiletto Knife',
  'Talon Knife',
  'Skeleton Knife',
  'Kukri Knife',
]);

/** True for a knife with no finish, with or without the star or StatTrak in front. */
export function isVanillaKnife(name: string): boolean {
  const plain = name
    .replace(/^StatTrak\u2122\s*/, '')
    .replace(/^\u2605\s*/, '')
    .replace(/^StatTrak\u2122\s*/, '')
    .trim();
  return VANILLA_KNIVES.has(plain);
}

/**
 * A sticker item (12 Oct 2026): opened in 3D on its own, as a card to turn
 * over. Rows say so in `collection` ("Stickers") or `itemType` ("Sticker");
 * the name is the fallback for a row that carries neither.
 */
export function isStickerItem(item: { name: string; collection?: string; itemType?: string }): boolean {
  if (item.collection === 'Stickers' || item.itemType === 'Sticker') return true;
  return item.name.startsWith('Sticker | ');
}

/**
 * Which cards get the 3D button: painted skins, knives (vanilla ones too),
 * gloves and stickers. Cases, agents and storage units do not, and the
 * launcher would only answer "no 3D model".
 */
export function canInspectItem(item: InspectableItem): boolean {
  if ((item.storedCount ?? 0) > 0 || item.contents !== undefined) return false;
  return item.isSkin || item.name.startsWith('★') || isVanillaKnife(item.name) || isStickerItem(item);
}

export interface InspectTarget {
  source: ItemPreviewSource;
  title: string;
  subtitle: string;
  dbItemId: number;
  detail?: InspectDetail;
}

export function inspectTargetFor(item: InspectableItem): InspectTarget {
  const title = item.statTrak ? `StatTrak™ ${item.name}` : item.name;
  const parts: string[] = [];
  // A sticker has no float or pattern of its own to show.
  if (!isStickerItem(item)) {
    if (item.wear) parts.push(item.wear);
    // Without padding zeros (8 Oct 2026), the same as the cards.
    if (item.floatValue !== null) parts.push(formatFloat(item.floatValue));
    if (item.pattern !== null && item.pattern !== undefined) parts.push(`#${item.pattern}`);
  }
  return {
    source: {
      name: item.name,
      floatValue: item.floatValue,
      pattern: item.pattern ?? null,
      // With where each one was placed, when the row carries it (free
      // sticker placement, 20 Oct 2026), so the viewer draws it there.
      stickers: item.stickers.map((sticker) => ({
        slot: sticker.slot,
        kit: sticker.kit,
        wear: sticker.wear,
        placement: sticker.placement,
      })),
      // The counter on the model, as the game draws it on a StatTrak item.
      statTrak: item.statTrak,
      statTrakKills: item.statTrakKills ?? 0,
    },
    title,
    subtitle: parts.join('  ·  '),
    dbItemId: item.dbItemId,
    detail: isStickerItem(item) ? undefined : { floatValue: item.floatValue, stickers: item.stickers },
  };
}

export function useItemInspect(): { inspect: (item: InspectableItem) => void; element: ReactNode } {
  const [target, setTarget] = useState<InspectTarget | null>(null);
  const inspect = useCallback((item: InspectableItem) => setTarget(inspectTargetFor(item)), []);
  const element = target ? (
    <ItemPreview3D
      source={target.source}
      title={target.title}
      subtitle={target.subtitle}
      dbItemId={target.dbItemId}
      detail={target.detail}
      onClose={() => setTarget(null)}
    />
  ) : null;
  return { inspect, element };
}
