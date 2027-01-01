// The studio: stickers, charms, moving, prices, Make craft.

import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import type { DragEvent } from 'react';
import { createPortal } from 'react-dom';

import { bridge } from '../bridge/bridge';
import type {
  AppliedSticker,
  CharmPlacement,
  CharmPatternQuote,
  CraftStickerPick,
  InventoryEntry,
  ItemPreview,
  ItemPreviewSticker,
  StickerPlacement,
  MoneyFormat,
  StudioStickerMatch,
  WeaponCharm,
  WeaponCharmsView,
} from '../bridge/types';
import { useI18n } from '../i18n/i18n';
import { formatMoney } from '../money';
import { formatFloat } from '../wear';
import { Button } from './Button';
import { ConfirmButton } from './ConfirmButton';
import { Icon } from './Icon';
import { isStickerItem, isVanillaKnife } from './itemPreview/useInspect';
import { forgetCharmMarks } from '../charmMarks';
import type { PreviewHandle, StudioCharm, StudioHandle } from './itemPreview/scene';
import { StudioPicker } from './StudioPicker';
import type { StickerSource } from './StudioPicker';
import { StudioStrip, shortName } from './StudioStrip';
import type { StudioPlace } from './StudioStrip';
import { kindsOf, pilesOf, shopQuery, sortStickers } from './stickerKinds';
import type { StickerKind, StickerSort } from './stickerKinds';
import { craftSums, record, redo, sameSticker, startHistory, undo } from './studioHistory';
import type { History } from './studioHistory';
import './ItemPreview3D.css';
import './StickerStudio.css';

/**
 * The sticker studio (21 Oct 2026): a craft composed on the 3D inspect.
 *
 * The gun stands in the same viewer the inspect uses (scene.ts, with its
 * studio handle). The player picks stickers out of the tray, each lands in
 * the next free slot at that slot's own spot, and is then dragged about the
 * gun, turned and sized -- the viewer moves it exactly as csgo_gc moves a
 * placed sticker, so what is shown here is what the game and the inspect
 * will show. Nothing touches the inventory until Make craft, which sends
 * every placement at once (`inventory/craft`): the host puts them all on in
 * one transaction and uses the sticker items up, or refuses the lot. No
 * sticker is applied one at a time, so none is wasted on a craft that stops
 * half way. The game has to be closed for it (the GC does not adopt a
 * launcher change to an item it already knows mid-session).
 *
 * Any sticker (6 Nov 2026): the tray's search covers every sticker in the
 * catalog, not only the backpack. The player's own stickers come first,
 * grouped by sticker with a count, then the shop's matches with a price
 * tag. Placing a sticker the player does not own puts it on the gun like
 * any other; Make craft buys those from the Wallet at the sheet price
 * (`studio/sticker-search` quotes it, the host charges it) and then makes
 * the craft. Should the craft be refused after the purchase, the stickers
 * are the player's -- the studio keeps them on the gun as owned ones and a
 * second Make craft buys nothing twice.
 *
 * Exact (22 Oct 2026): while a sticker is dragged it is projected, as above,
 * which is close but not the game's shape; as soon as it is let go the
 * launcher makes the model the game will make for that spot, with the game's
 * own code (items/sticker-model), and the studio draws that instead. Where
 * the game would find no part of the gun under the sticker, it would show
 * nothing at all: the sticker is outlined in red and Make craft waits until
 * it is moved back onto the gun.
 *
 * Standard spots (11 Dec 2026): a switch between Standard spots and Free
 * place. In Standard spots every new sticker sits on one of the gun's normal
 * sticker spots, the way CS:GO puts stickers on (slot 0 to the gun's last own
 * slot; csgo_gc's added slots share slot 0's spot, so they are left out). It is
 * moved by dragging it to another spot or picking a spot number, swapping with
 * a new sticker already there; it cannot be turned or sized. Each goes on as a
 * plain apply. Switching to Standard spots puts every new sticker back on a
 * spot; switching to Free place leaves them where they are, free to move from
 * their own spot. The choice is remembered on this PC.
 *
 * Seeing what you are doing (20 Dec 2026, from the staff meeting): every
 * sticker on the gun carries its spot's number, the one being placed has a bar
 * of its own under the gun (picture, name, spot, turn, size, wear, what it
 * costs), Before shows the gun as it is now, every change can be undone, the
 * lines over Make craft say what pressing it does, and leaving with something
 * placed asks first. The charm has its own tab, as it is its own purchase.
 *
 * Each side one job (20 Dec 2026, "everything on the right is cluttered and u
 * cant easily navigate it"): the right is only for picking a sticker
 * (StudioPicker), what is on the gun is a strip of its ten places under it
 * (StudioStrip) with the chosen one's bar, and Make craft with what it does is
 * one line along the bottom. The gun fills its space, a place picked in the
 * strip brings the view close to it, and stickers lying on one spot say so.
 */

/**
 * Which items the sticker studio opens on (21 Oct 2026): the player's own
 * guns. Knives and gloves take no stickers, a sticker is not a gun, a storage
 * unit is a box, and an item the host has no row for yet cannot be crafted
 * on -- the craft is a host transaction.
 *
 * Knives and gloves are told apart three ways, any one of which is enough:
 * the star the game puts in their names (anywhere: a StatTrak knife's name
 * starts "StatTrak\u2122 \u2605", which a check for a leading star let
 * through), the Extraordinary rarity both carry (what the loadout sorts them
 * by, loadoutSlots.ts), and their names -- a vanilla knife has neither.
 */
export function canStudio(item: InventoryEntry): boolean {
  if (item.storedCount > 0 || item.dbItemId <= 0 || !item.isSkin) return false;
  if (isStickerItem(item)) return false;
  if (item.name.includes('\u2605') || isVanillaKnife(item.name)) return false;
  if (item.rarity === 'Gold' || item.rarity === 'Extraordinary') return false;
  // The Zeus has no sticker places in the game (21 Nov 2026): the launcher
  // refused the craft, so the studio no longer opens on one.
  if (/^(StatTrak\u2122 |Souvenir )?Zeus x27( \||$)/.test(item.name)) return false;
  return !/Gloves|Hand Wraps|Knife|Bayonet|Karambit|Daggers/.test(item.name);
}

/** The studio's heading for a gun: its name, and its wear, float and pattern under it. */
export function studioTarget(item: InventoryEntry): { id: number; title: string; subtitle: string } {
  const title = item.statTrak ? `StatTrak\u2122 ${item.name}` : item.name;
  const parts: string[] = [];
  if (item.wear) parts.push(item.wear);
  if (item.floatValue !== null) parts.push(formatFloat(item.floatValue));
  if (item.pattern !== null) parts.push(`#${item.pattern}`);
  return { id: item.id, title, subtitle: parts.join('  \u00b7  ') };
}

interface StickerStudioProps {
  /** The gun, by its local inventory id. */
  itemId: number;
  title: string;
  subtitle?: string;
  /**
   * The player's own sticker items, and the stickers already on the gun,
   * until the studio has read the backpack itself (see `backpack` below);
   * both may be left out.
   */
  stickers?: InventoryEntry[];
  applied?: AppliedSticker[];
  images: Map<string, string>;
  requestImages: (keys: string[]) => void;
  onClose: () => void;
  /** The craft was made: the message to show, and the page reloads its list. */
  onCrafted: (message: string) => void;
}

/** One sticker the player has put on the gun in the studio. */
interface Layer {
  slot: number;
  /** The sticker item's local inventory id; 0 for one to be bought. */
  itemId: number;
  kit: number;
  name: string;
  artKey: string;
  placement: StickerPlacement;
  /** A sticker the player does not own: bought when the craft is made. */
  buy?: { priceCents: number; price: string };
  /** Placed from its own slot's spot (standard spots) rather than slot 0's. */
  onSlot: boolean;
  /** Its art, kept so it can be moved to another slot. */
  material: ItemPreviewSticker;
}

/** One tile in the tray: a sticker, with the player's loose copies of it and the shop's price for another. */
interface TrayTile {
  name: string;
  kit: number;
  rarity: string;
  artKey: string;
  /** The player's unplaced copies, unlocked ones first. */
  owned: InventoryEntry[];
  /** The sheet price; 0 when the sheet cannot value it (not for sale), -1 while unknown. */
  priceCents: number;
  price: string;
  /** From the shop's search rather than the backpack. */
  fromShop: boolean;
}

/** What the tray hands `add`: one of the player's own items, or a sticker to buy. */
type Source = { kind: 'owned'; item: InventoryEntry } | { kind: 'buy'; tile: TrayTile };

/** The purchase's key for one composition (see inventory/craft's requestKey). */
function newRequestKey(): string {
  const bytes = new Uint8Array(16);
  crypto.getRandomValues(bytes);
  return Array.from(bytes, (b) => b.toString(16).padStart(2, '0')).join('');
}

/** How long typing is left alone before the shop is searched. */
const SHOP_SEARCH_DELAY_MS = 220;
const SHOP_SEARCH_LIMIT = 48;

type Phase =
  | { kind: 'loading' }
  | { kind: 'ready' }
  | { kind: 'error'; message: string };

/** What csgo_gc stores for a placement; the studio's size stops at 1.1, a sticker larger than that reads as a decal. */
const ACROSS_MAX = 32;
const UP_MAX = 16;
const SIZE_MIN = 0.5;
const SIZE_MAX = 1.1;
const HOME: StickerPlacement = { across: 0, up: 0, rotate: 0, size: 1 };
/** Whether every placed sticker is outlined, remembered on this PC. */
const OUTLINES_KEY = 'cs.studio.outlines';
/** Standard spots or Free place (11 Dec 2026), remembered on this PC. */
const PLACING_KEY = 'cs.studio.placing';

function clampPlacement(p: StickerPlacement): StickerPlacement {
  const rotate = ((p.rotate % 360) + 360) % 360;
  return {
    across: Math.min(ACROSS_MAX, Math.max(-ACROSS_MAX, p.across)),
    up: Math.min(UP_MAX, Math.max(-UP_MAX, p.up)),
    rotate: Math.round(rotate * 100) / 100,
    size: Math.min(SIZE_MAX, Math.max(SIZE_MIN, p.size)),
  };
}

/**
 * Charms (6 Dec 2026): one charm or sticker slab per gun, hung anywhere on
 * it. Placed from slot 0's frame like a sticker, turned about the vertical,
 * and stood off the gun by `out`. The steps match what the item keeps
 * (charm_placement.hpp): eighths of a unit, 2.8125 degree turns, tenths out.
 */
const CHARM_DOG_TAG = 1;
const CHARM_SLAB = 2;
const CHARM_OUT_MIN = 0.2;
const CHARM_TURN_STEP = 2.8125;
const CHARM_HOME: CharmPlacement = { anchor: 0, across: 0, up: -1, rotate: 0, out: CHARM_OUT_MIN };

function clampCharm(p: CharmPlacement): CharmPlacement {
  const rotate = ((p.rotate % 360) + 360) % 360;
  return {
    anchor: 0,
    across: Math.round(Math.min(ACROSS_MAX - 0.125, Math.max(-ACROSS_MAX, p.across)) * 8) / 8,
    up: Math.round(Math.min(UP_MAX - 0.125, Math.max(-UP_MAX, p.up)) * 8) / 8,
    rotate: (Math.round(rotate / CHARM_TURN_STEP) % 128) * CHARM_TURN_STEP,
    // (7 Dec 2026) a charm always sits on the gun: its distance is no longer the player's to set
    out: CHARM_OUT_MIN,
  };
}

function sameCharmSpot(a: CharmPlacement, b: CharmPlacement): boolean {
  return Math.abs(a.across - b.across) < 0.01 && Math.abs(a.up - b.up) < 0.01
    && Math.abs(a.rotate - b.rotate) < 0.01 && Math.abs(a.out - b.out) < 0.01;
}

/** The charm the studio shows: the one on the gun, or one the player is trying. */
interface CharmDraft {
  charmId: number;
  /** A new slab's sticker item (local id); 0 for the slab already on the gun. */
  stickerItemId: number;
  stickerName: string;
  stickerArtKey: string;
  placement: CharmPlacement;
  /** The charm already on the gun, being moved. */
  saved: boolean;
  /** A CS2 charm's pattern, 0 to 100000 (8 Dec 2026). */
  pattern: number;
}

function draftOf(charm: WeaponCharm): CharmDraft {
  return {
    charmId: charm.charmId,
    stickerItemId: 0,
    stickerName: charm.stickerName,
    stickerArtKey: charm.stickerArtKey,
    placement: clampCharm(charm.placement),
    saved: true,
    pattern: charm.pattern ?? 0,
  };
}

/** CS2's charm patterns run 0 to 100000 (8 Dec 2026). */
const CHARM_PATTERN_MAX = 100000;
function clampPattern(value: number): number {
  return Number.isFinite(value) ? Math.min(CHARM_PATTERN_MAX, Math.max(0, Math.round(value))) : 0;
}
function randomPattern(): number {
  return Math.floor(Math.random() * (CHARM_PATTERN_MAX + 1));
}

function isHome(p: StickerPlacement): boolean {
  return Math.abs(p.across) < 1e-4 && Math.abs(p.up) < 1e-4 && Math.abs(p.rotate) < 1e-4 && Math.abs(p.size - 1) < 1e-4;
}

export function StickerStudio({
  itemId,
  title,
  subtitle,
  stickers: givenStickers,
  applied: givenApplied,
  images,
  requestImages,
  onClose,
  onCrafted,
}: StickerStudioProps) {
  const { t, number } = useI18n();
  // The whole backpack, read here rather than taken from the page that opened
  // the studio: the inventory page's list is its search's, so with a search
  // typed the tray held only the stickers that matched it -- none, for "AK"
  // (21 Oct 2026). Read again whenever the inventory changes.
  const [backpack, setBackpack] = useState<InventoryEntry[] | null>(null);
  useEffect(() => {
    let cancelled = false;
    const read = () => {
      bridge
        .invoke('inventory/list', { sort: 'recent', filter: '' })
        .then((result) => {
          if (!cancelled) setBackpack(result.items ?? []);
        })
        .catch(() => {
          /* the page's lists stand in until the next read */
        });
    };
    read();
    const stop = bridge.on('inventory.changed', read);
    return () => {
      cancelled = true;
      stop();
    };
  }, []);
  const stickers = useMemo(
    () =>
      backpack
        ? backpack.filter((item) => isStickerItem(item) && item.storedCount === 0 && item.dbItemId > 0)
        : givenStickers ?? [],
    [backpack, givenStickers],
  );
  const applied = useMemo(
    () => (backpack ? backpack.find((item) => item.id === itemId)?.stickers ?? [] : givenApplied ?? []),
    [backpack, givenApplied, itemId],
  );
  const hostRef = useRef<HTMLDivElement>(null);
  const handleRef = useRef<PreviewHandle | null>(null);
  const studioRef = useRef<StudioHandle | null>(null);
  const [phase, setPhase] = useState<Phase>({ kind: 'loading' });
  /** The slots the gun already has stickers in (the inspect data), which the studio leaves alone. */
  const [taken, setTaken] = useState<{ slot: number; kit: number }[]>([]);
  const [slots, setSlots] = useState<number[]>([]);
  /** The gun's own sticker spots in slot order: what standard placing uses (no borrowed slots). */
  const [standardSlots, setStandardSlots] = useState<number[]>([]);
  /** Standard spots (true) or Free place (false), remembered on this PC. */
  const [standard, setStandard] = useState<boolean>(() => {
    try {
      return window.localStorage.getItem(PLACING_KEY) === 'standard';
    } catch {
      return false;
    }
  });
  const standardRef = useRef(standard);
  standardRef.current = standard;
  const [layers, setLayers] = useState<Layer[]>([]);
  const layersRef = useRef<Layer[]>([]);
  layersRef.current = layers;
  /**
   * Stickers already on the gun that the player marked to come off: scraped,
   * as the game scrapes them (destroyed, not handed back), when Make craft
   * runs. Their slots are free for new stickers in the same craft.
   */
  const [scraping, setScraping] = useState<ReadonlySet<number>>(new Set());
  const scrapingRef = useRef<ReadonlySet<number>>(scraping);
  scrapingRef.current = scraping;
  const [selected, setSelected] = useState<number | null>(null);
  const selectedRef = useRef<number | null>(null);
  selectedRef.current = selected;
  /** The view is close to a sticker, not on the whole gun. */
  const [close, setClose] = useState(false);
  const closeRef = useRef(false);
  closeRef.current = close;
  /** The view is on the gun's other side. */
  const [fromBack, setFromBack] = useState(false);
  const [keysOpen, setKeysOpen] = useState(false);
  const [source, setSource] = useState<StickerSource>('all');
  const [kind, setKind] = useState<StickerKind | null>(null);
  const [sort, setSort] = useState<StickerSort>('recent');
  const [grid, setGrid] = useState(false);
  // Every sticker's box on the gun, not just the selected one's: on unless
  // the player turned it off, which the studio remembers.
  const [outlines, setOutlines] = useState<boolean>(() => {
    try {
      return window.localStorage.getItem(OUTLINES_KEY) !== '0';
    } catch {
      return true;
    }
  });
  const [busy, setBusy] = useState(false);
  /** What the player typed into the tray's search (1 Nov 2026). */
  const [traySearch, setTraySearch] = useState('');
  const traySearchRef = useRef<HTMLInputElement>(null);
  const [adding, setAdding] = useState<ReadonlySet<string>>(new Set());
  const [notice, setNoticeState] = useState<{ text: string; tone: 'bad' | 'info' } | null>(null);
  const setNotice = useCallback(
    (text: string | null, tone: 'bad' | 'info' = 'bad') => setNoticeState(text === null ? null : { text, tone }),
    [],
  );
  /** The panel's tab: the stickers, or the charm. */
  const [tab, setTab] = useState<'stickers' | 'charm'>('stickers');
  /** The gun shown as it is now, without anything placed here. */
  const [before, setBefore] = useState(false);
  const beforeRef = useRef(false);
  beforeRef.current = before;
  /** Leaving was asked for with something placed: the question is on screen. */
  const [asking, setAsking] = useState(false);
  const askingRef = useRef(false);
  askingRef.current = asking;
  const [history, setHistory] = useState<History<Layer>>(() => startHistory<Layer>({ layers: [], scraping: [], standard }));
  const historyRef = useRef(history);
  historyRef.current = history;
  /** Closes, or asks first; set further down, where what is unsaved is known. */
  const leaveRef = useRef<() => void>(onClose);
  /** An undo is putting stickers back, or one is being dragged: no other undo meanwhile. */
  const [restoring, setRestoring] = useState(false);
  const restoringRef = useRef(false);
  const draggingRef = useRef(false);
  // What the game will make of each new sticker where it sits now
  // (items/sticker-model), by slot; a slot is left out while it is moving.
  const [exact, setExact] = useState<ReadonlyMap<number, { offGun: boolean; why: string }>>(new Map());
  const exactTimers = useRef<Map<number, number>>(new Map());
  const exactTokens = useRef<Map<number, number>>(new Map());
  // The sticker materials, one `items/preview` per sticker, kept for the
  // session: a sticker taken off and put back is not extracted twice. Keyed
  // by the item for the player's own, by name for one from the shop.
  const materials = useRef<Map<string, Promise<ItemPreviewSticker | null>>>(new Map());
  // The shop (6 Nov 2026): what the search found, the sheet price of every
  // sticker in the tray, and the Wallet the purchase comes out of.
  const [shopResults, setShopResults] = useState<StudioStickerMatch[]>([]);
  const [shopTruncated, setShopTruncated] = useState(false);
  const [shopSearching, setShopSearching] = useState(false);
  const [priced, setPriced] = useState<ReadonlyMap<string, { priceCents: number; price: string; kit: number; rarity: string }>>(new Map());
  const [wallet, setWallet] = useState<{ cents: number; text: string } | null>(null);
  // The display currency, from the shop's answer, for the one sum the page
  // draws (what the stickers to buy come to); every other figure arrives
  // formatted. With no answer yet the sum is drawn as the host's US cents.
  const [money, setMoney] = useState<MoneyFormat | null>(null);
  const formatCents = useCallback(
    (cents: number) => (money ? formatMoney(cents, money) : `$${(cents / 100).toFixed(2)}`),
    [money],
  );
  // The charm (6 Dec 2026): what the host has on the gun, what the studio is
  // showing (the same, or one being tried), and whether a click on the gun
  // hangs it there.
  const [charmView, setCharmView] = useState<WeaponCharmsView | null>(null);
  const [charmDraft, setCharmDraft] = useState<CharmDraft | null>(null);
  const charmDraftRef = useRef<CharmDraft | null>(null);
  charmDraftRef.current = charmDraft;
  const [charmPlacing, setCharmPlacing] = useState(false);
  const charmPlacingRef = useRef(false);
  charmPlacingRef.current = charmPlacing;
  const [charmPicking, setCharmPicking] = useState(false);
  /** The CS2 charms' list is open, and what is typed to narrow it. */
  const [cs2Open, setCs2Open] = useState(true);
  const [cs2Search, setCs2Search] = useState('');
  const [charmBusy, setCharmBusy] = useState(false);
  /** The slab's sticker as the viewer draws it, for redrawing while it is dragged. */
  const charmStickerRef = useRef<ItemPreviewSticker | undefined>(undefined);
  /** The charm purchase's key: one per charm tried, so a repeat press after a lost answer buys nothing twice. */
  const charmKeyRef = useRef(newRequestKey());

  // -- the viewer --
  useEffect(() => {
    let cancelled = false;
    setPhase({ kind: 'loading' });
    (async () => {
      const scene = await import('./itemPreview/scene');
      if (!scene.webglSupported()) {
        throw new scene.PreviewUnsupportedError('no WebGL 2 / S3TC');
      }
      const data: ItemPreview = await bridge.invoke('items/preview', { itemId });
      if (cancelled || !hostRef.current) return;
      const handle = await scene.mountPreview(hostRef.current, data, () => cancelled);
      if (cancelled) {
        handle.dispose();
        return;
      }
      handleRef.current = handle;
      if (!handle.studio) {
        throw new Error(t('studio.noSlots'));
      }
      studioRef.current = handle.studio;
      handle.studio.setOrbit(true);
      handle.studio.setOutlines(outlinesRef.current);
      handle.studio.wholeGun(false);
      const occupied = data.stickers.filter((s) => s.slot >= 0).map((s) => ({ slot: s.slot, kit: s.kit }));
      setTaken(occupied);
      // The order new stickers take free slots in: slot 0 and the slots that
      // share its frame first (their placement needs no conversion at all),
      // then the slots with frames of their own.
      setSlots(
        [...handle.studio.frames]
          .sort((a, b) => Number(!(a.slot === 0 || a.borrowed)) - Number(!(b.slot === 0 || b.borrowed)) || a.slot - b.slot)
          .map((frame) => frame.slot),
      );
      // A slot with the very same spot as a lower one is no spot of its own:
      // the added slots of the AK and others sat on top of spot 1 (20 Dec 2026).
      const own = handle.studio.frames.filter((frame) => !frame.borrowed).sort((a, b) => a.slot - b.slot);
      setStandardSlots(
        own
          .filter((frame, at) => !own.slice(0, at).some((lower) => lower.centre.every((v, axis) => Math.abs(v - frame.centre[axis]!) < 0.01)))
          .map((frame) => frame.slot),
      );
      setPhase({ kind: 'ready' });
    })().catch(async (error: unknown) => {
      if (cancelled) return;
      const scene = await import('./itemPreview/scene').catch(() => null);
      if (scene && error instanceof scene.PreviewUnsupportedError) {
        setPhase({ kind: 'error', message: t('itm.preview.noWebgl') });
        return;
      }
      setPhase({ kind: 'error', message: error instanceof Error ? error.message : String(error) });
    });
    return () => {
      cancelled = true;
      handleRef.current?.dispose();
      handleRef.current = null;
      studioRef.current = null;
    };
    // t is stable per language; a language change mid-session needs no reload.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [itemId]);

  // The tray's pictures, and those of the stickers already on the gun.
  useEffect(() => {
    const keys = [...stickers, ...applied].map((s) => s.artKey).filter((key) => key !== '');
    if (keys.length > 0) requestImages(keys);
  }, [stickers, applied, requestImages]);

  /** Slots holding a sticker once the craft is made: the ones kept, and the new ones. */
  const usedSlots = useCallback((scraped: ReadonlySet<number>, placed: Layer[]) => new Set<number>([
    ...taken.map((s) => s.slot).filter((slot) => !scraped.has(slot)),
    ...placed.map((l) => l.slot),
  ]), [taken]);
  const freeSlots = useMemo(() => {
    const used = usedSlots(scraping, layers);
    return (standard ? standardSlots : slots).filter((slot) => !used.has(slot));
  }, [standard, standardSlots, slots, scraping, layers, usedSlots]);
  /** Slots with a sticker that stays on the gun (not marked to be scraped): no new sticker can go there. */
  const keptSlots = useCallback(
    (scraped: ReadonlySet<number>) => new Set(taken.map((s) => s.slot).filter((slot) => !scraped.has(slot))),
    [taken],
  );
  /** The standard spots a sticker can move to: every one not held by a sticker that stays. */
  const openSpots = useMemo(() => {
    const kept = keptSlots(scraping);
    return standardSlots.filter((slot) => !kept.has(slot));
  }, [standardSlots, scraping, keptSlots]);
  const openSpotsRef = useRef<number[]>(openSpots);
  openSpotsRef.current = openSpots;
  const placedItems = useMemo(() => new Set(layers.map((l) => l.itemId)), [layers]);

  const materialFor = useCallback((source: Source): Promise<ItemPreviewSticker | null> => {
    const key = source.kind === 'owned' ? `item:${source.item.id}` : `name:${source.tile.name}`;
    let pending = materials.current.get(key);
    if (!pending) {
      // A sticker not in the inventory is asked for by name, the way a
      // trade partner's item is; the preview is the sticker on its own.
      const params = source.kind === 'owned' ? { itemId: source.item.id } : { name: source.tile.name };
      pending = bridge
        .invoke('items/preview', params)
        .then((preview) => preview.stickers[0] ?? null)
        .catch(() => null);
      materials.current.set(key, pending);
    }
    return pending;
  }, []);

  // The sheet price of every sticker the player owns, and the Wallet, read
  // when the backpack is and again whenever the inventory changes (a
  // purchase moves the Wallet). One request for the whole tray.
  const ownedNames = useMemo(() => [...new Set(stickers.map((item) => item.name))].sort(), [stickers]);
  const ownedNamesKey = ownedNames.join('\n');
  useEffect(() => {
    if (backpack === null) return undefined;
    let cancelled = false;
    bridge
      .invoke('studio/sticker-search', { names: ownedNames })
      .then((result) => {
        if (cancelled) return;
        setWallet({ cents: result.walletCents, text: result.wallet });
        setMoney(result.money);
        setPriced((previous) => {
          const next = new Map(previous);
          for (const match of result.items) {
            next.set(match.name, { priceCents: match.priceCents, price: match.price, kit: match.kit, rarity: match.rarity });
          }
          return next;
        });
      })
      .catch(() => {
        // An older launcher: the tray sells nothing and says nothing about it.
      });
    return () => {
      cancelled = true;
    };
    // ownedNames is derived from ownedNamesKey; backpack identity marks a re-read.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [ownedNamesKey, backpack]);

  // The shop's search: the typed words, once typing has paused, against
  // every sticker in the catalog. Two characters at least -- one matches
  // half the catalog -- and only the latest answer is shown.
  const shopToken = useRef(0);
  useEffect(() => {
    const query = shopQuery(traySearch, kind);
    const token = ++shopToken.current;
    if (query.length < 2 || source === 'mine') {
      setShopResults([]);
      setShopTruncated(false);
      setShopSearching(false);
      return undefined;
    }
    setShopSearching(true);
    const timer = window.setTimeout(() => {
      bridge
        .invoke('studio/sticker-search', { query, limit: SHOP_SEARCH_LIMIT })
        .then((result) => {
          if (shopToken.current !== token) return;
          setShopResults(result.items);
          setShopTruncated(result.truncated);
          setWallet({ cents: result.walletCents, text: result.wallet });
          setMoney(result.money);
          setPriced((previous) => {
            const next = new Map(previous);
            for (const match of result.items) {
              next.set(match.name, { priceCents: match.priceCents, price: match.price, kit: match.kit, rarity: match.rarity });
            }
            return next;
          });
        })
        .catch(() => {
          if (shopToken.current !== token) return;
          setShopResults([]);
          setShopTruncated(false);
        })
        .finally(() => {
          if (shopToken.current === token) setShopSearching(false);
        });
    }, SHOP_SEARCH_DELAY_MS);
    return () => window.clearTimeout(timer);
  }, [traySearch, kind, source]);

  /**
   * Asks for the game's model of `slot`'s sticker where it now sits, once it
   * has stayed there `delay` ms (key nudges and sliders come in runs), and
   * shows it. Whatever was shown for the slot before is forgotten at once.
   * A sticker on its slot's own spot goes on as a plain apply, which the
   * game draws with the slot's own decal model: nothing is made for it.
   */
  const requestExact = useCallback((slot: number, delay = 250) => {
    const timers = exactTimers.current;
    const waiting = timers.get(slot);
    if (waiting !== undefined) window.clearTimeout(waiting);
    timers.delete(slot);
    const token = (exactTokens.current.get(slot) ?? 0) + 1;
    exactTokens.current.set(slot, token);
    setExact((previous) => {
      if (!previous.has(slot)) return previous;
      const next = new Map(previous);
      next.delete(slot);
      return next;
    });
    if (delay < 0) return; // only forget (the sticker is gone)
    timers.set(slot, window.setTimeout(() => {
      timers.delete(slot);
      const studio = studioRef.current;
      const placement = studio?.slotPlacement(slot);
      if (!studio || !placement || isHome(placement)) return;
      bridge
        .invoke('items/sticker-model', { itemId, slot, placement })
        .then(async (result) => {
          if (exactTokens.current.get(slot) !== token || studioRef.current !== studio) return;
          const shown = result.offGun
            ? { offGun: true as const }
            : result.built && result.url
              ? { offGun: false as const, url: result.url, vertexCount: result.vertexCount, indexCount: result.indexCount, ao: result.ao }
              : null;
          await studio.setExact(slot, shown);
          if (exactTokens.current.get(slot) !== token) return;
          setExact((previous) => new Map(previous).set(slot, { offGun: result.offGun, why: result.why }));
        })
        .catch(() => {
          // An older launcher, or the model could not be made: the projection stands.
        });
    }, Math.max(0, delay)));
  }, [itemId]);
  useEffect(() => () => {
    for (const waiting of exactTimers.current.values()) window.clearTimeout(waiting);
    exactTimers.current.clear();
  }, []);

  const applyPlacement = useCallback((slot: number, placement: StickerPlacement) => {
    const next = clampPlacement(placement);
    studioRef.current?.setPlacement(slot, next);
    setLayers((previous) => previous.map((layer) => (layer.slot === slot ? { ...layer, placement: next } : layer)));
    requestExact(slot);
  }, [requestExact]);

  const select = useCallback((slot: number | null) => {
    setSelected(slot);
    studioRef.current?.setSelected(slot);
  }, []);

  // -- the view (20 Dec 2026) --
  const goClose = useCallback((slot: number) => {
    const what = layersRef.current.some((layer) => layer.slot === slot) ? 'new' : 'fixed';
    if (studioRef.current?.lookAt(slot, what)) setClose(true);
  }, []);
  const goWhole = useCallback((back?: boolean) => {
    studioRef.current?.wholeGun(back);
    setClose(false);
  }, []);
  const pickPlace = useCallback((slot: number) => {
    select(slot);
    goClose(slot);
  }, [select, goClose]);

  // -- adding a sticker from the tray --
  // One of the player's own items, or a sticker to buy when the craft is
  // made. A bought sticker may go on more than once (two of the same on a
  // gun is a craft like any other); an owned item only once.
  const add = useCallback(async (source: Source, drop?: { clientX: number; clientY: number }) => {
    const studio = studioRef.current;
    if (!studio || busy) return;
    const onSlot = standardRef.current;
    const used = usedSlots(scrapingRef.current, layersRef.current);
    let slot: number | undefined;
    let at: { across: number; up: number } | null = null;
    let ownSpot = onSlot;
    if (onSlot) {
      // Standard spots: the free spot nearest where it was dropped, else the first free one.
      const free = standardSlots.filter((candidate) => !used.has(candidate));
      slot = (drop ? studio.slotNear(drop.clientX, drop.clientY, free) : null) ?? free[0];
    } else {
      slot = slots.find((candidate) => !used.has(candidate));
      if (slot !== undefined && drop) {
        at = studio.placementAt(slot, drop.clientX, drop.clientY);
      } else {
        // Clicked, not dropped: beside the stickers already there, never on
        // top of one (20 Dec 2026).
        const start = studio.freeStart(
          slots.filter((candidate) => !used.has(candidate)),
          [...keptSlots(scrapingRef.current)],
        );
        if (start) {
          slot = start.slot;
          ownSpot = start.onSlot;
          at = start;
        }
      }
    }
    if (slot === undefined) {
      setNotice(onSlot ? t('studio.spotsFull') : t('studio.allFull').replace('{n}', String(slots.length)));
      return;
    }
    const name = source.kind === 'owned' ? source.item.name : source.tile.name;
    const artKey = source.kind === 'owned' ? source.item.artKey : source.tile.artKey;
    const addingKey = source.kind === 'owned' ? `item:${source.item.id}` : `name:${name}`;
    if (source.kind === 'owned' && layersRef.current.some((layer) => layer.itemId === source.item.id)) return;
    if (source.kind === 'buy' && source.tile.priceCents <= 0) return;
    setNotice(null);
    setAdding((previous) => new Set(previous).add(addingKey));
    try {
      const material = await materialFor(source);
      if (!material || !studioRef.current) {
        setNotice(t('studio.noArt').replace('{name}', name));
        return;
      }
      const placement = ownSpot ? HOME : clampPlacement(at ? { ...HOME, across: at.across, up: at.up } : HOME);
      const drawn = await studioRef.current.setSticker(slot, material, placement, ownSpot);
      if (!drawn || !studioRef.current) {
        setNotice(t('studio.noArt').replace('{name}', name));
        return;
      }
      const layer: Layer = {
        slot,
        itemId: source.kind === 'owned' ? source.item.id : 0,
        kit: material.kit,
        name,
        artKey,
        placement,
        ...(source.kind === 'buy' ? { buy: { priceCents: source.tile.priceCents, price: source.tile.price } } : {}),
        onSlot: ownSpot,
        material,
      };
      setLayers((previous) => [...previous.filter((l) => l.slot !== slot), layer].sort((a, b) => a.slot - b.slot));
      select(slot);
      // Seen where it lands: close to it when the view is close already, and
      // never out of sight round the other side.
      if (closeRef.current) studioRef.current.lookAt(slot, 'new');
      else if (studioRef.current.fromBack()) studioRef.current.wholeGun(false);
      requestExact(slot, 0);
    } finally {
      setAdding((previous) => {
        const next = new Set(previous);
        next.delete(addingKey);
        return next;
      });
    }
  }, [busy, usedSlots, keptSlots, slots, standardSlots, materialFor, select, requestExact, setNotice, t]);

  const remove = useCallback((slot: number) => {
    requestExact(slot, -1);
    studioRef.current?.removeSticker(slot);
    setLayers((previous) => previous.filter((layer) => layer.slot !== slot));
    if (selectedRef.current === slot) select(null);
  }, [select, requestExact]);

  // -- standard spots (11 Dec 2026) --
  // A new sticker moved to another standard spot; a new sticker already
  // there swaps over to the spot it left. A spot held by a sticker that
  // stays on the gun is refused.
  const moveToSpot = useCallback(async (from: number, to: number) => {
    const studio = studioRef.current;
    if (!studio || from === to) return;
    const current = layersRef.current;
    const layer = current.find((l) => l.slot === from);
    if (!layer) return;
    if (keptSlots(scrapingRef.current).has(to)) {
      setNotice(t('studio.spotTaken'));
      return;
    }
    const other = current.find((l) => l.slot === to);
    requestExact(from, -1);
    if (other) requestExact(to, -1);
    if (!other) studio.removeSticker(from);
    await studio.setSticker(to, layer.material, HOME, true);
    if (other) await studio.setSticker(from, other.material, HOME, true);
    if (studioRef.current !== studio) return;
    setLayers((previous) =>
      previous
        .map((l) => {
          if (l.slot === from && l.kit === layer.kit && l.itemId === layer.itemId) return { ...l, slot: to, placement: HOME, onSlot: true };
          if (other && l.slot === to && l.kit === other.kit && l.itemId === other.itemId) return { ...l, slot: from, placement: HOME, onSlot: true };
          return l;
        })
        .sort((a, b) => a.slot - b.slot),
    );
    setNotice(null);
    select(to);
  }, [keptSlots, requestExact, select, t]);
  const moveToSpotRef = useRef(moveToSpot);
  moveToSpotRef.current = moveToSpot;

  // Switching between Standard spots and Free place. Into standard spots,
  // every new sticker not already sitting on a spot is put back on one: its
  // own slot when that is a standard spot that is free, else the next free
  // one. Refused, with nothing changed, when there are not enough spots.
  const choosePlacing = useCallback(async (toStandard: boolean) => {
    if (toStandard === standardRef.current) return;
    const studio = studioRef.current;
    if (!toStandard || !studio) {
      setStandard(toStandard);
      setNotice(null);
      try {
        window.localStorage.setItem(PLACING_KEY, toStandard ? 'standard' : 'free');
      } catch {
        // Storage refused: the choice lasts this session only.
      }
      return;
    }
    const kept = keptSlots(scrapingRef.current);
    const spots = standardSlots.filter((slot) => !kept.has(slot));
    const current = layersRef.current;
    const settled = (l: Layer) => l.onSlot && isHome(l.placement) && spots.includes(l.slot);
    const stay = current.filter(settled);
    const movers = current.filter((l) => !settled(l));
    const filled = new Set(stay.map((l) => l.slot));
    const target = new Map<Layer, number>();
    // first those whose own slot is a free standard spot, then the rest in order
    for (const l of movers) {
      if (spots.includes(l.slot) && !filled.has(l.slot)) {
        target.set(l, l.slot);
        filled.add(l.slot);
      }
    }
    for (const l of movers) {
      if (target.has(l)) continue;
      const spot = spots.find((slot) => !filled.has(slot));
      if (spot === undefined) {
        setNotice(t('studio.tooManyForSpots'));
        return;
      }
      target.set(l, spot);
      filled.add(spot);
    }
    for (const l of movers) {
      requestExact(l.slot, -1);
      studio.removeSticker(l.slot);
    }
    for (const l of movers) await studio.setSticker(target.get(l)!, l.material, HOME, true);
    if (studioRef.current !== studio) return;
    const was = selectedRef.current;
    const moved = new Map(movers.map((l) => [l.slot, target.get(l)!]));
    setLayers([
      ...stay,
      ...movers.map((l) => ({ ...l, slot: target.get(l)!, placement: HOME, onSlot: true })),
    ].sort((a, b) => a.slot - b.slot));
    if (was !== null && moved.has(was)) select(moved.get(was)!);
    setStandard(true);
    setNotice(movers.length > 0 ? t('studio.snapped') : null, 'info');
    try {
      window.localStorage.setItem(PLACING_KEY, 'standard');
    } catch {
      // Storage refused: the choice lasts this session only.
    }
  }, [keptSlots, standardSlots, requestExact, select, t]);

  // The free standard spots marked on the gun while placing on spots.
  useEffect(() => {
    if (phase.kind !== 'ready') return;
    const studio = studioRef.current;
    if (!studio) return;
    const used = new Set(layers.map((l) => l.slot));
    studio.setSpotMarkers(standard ? openSpots.filter((slot) => !used.has(slot)) : []);
  }, [phase.kind, standard, openSpots, layers]);

  // -- scraping off a sticker already on the gun --
  // Marked here, hidden in the view, and only scraped when Make craft runs.
  // Kept again only while no new sticker has taken its slot.
  const toggleScrape = useCallback((slot: number) => {
    const marked = scrapingRef.current.has(slot);
    if (marked && layersRef.current.some((layer) => layer.slot === slot)) return;
    const next = new Set(scrapingRef.current);
    if (marked) next.delete(slot); else next.add(slot);
    setScraping(next);
    studioRef.current?.setExistingVisible(slot, marked);
  }, []);

  // -- undo and redo (20 Dec 2026) --
  // Every change to the new stickers and to what is scraped is a step, however
  // it was made; a drag or a slider pulled along is one. Nothing here reaches
  // the inventory, so a step back is only a step back on this screen.
  useEffect(() => {
    if (restoringRef.current) return;
    setHistory((previous) =>
      record(previous, { layers, scraping: [...scraping].sort((a, b) => a - b), standard }, Date.now()));
  }, [layers, scraping, standard]);

  // Goes back or forward to an earlier design.
  const goTo = useCallback(async (next: History<Layer>) => {
    const studio = studioRef.current;
    if (!studio || next === historyRef.current || restoringRef.current || draggingRef.current) return;
    restoringRef.current = true;
    setRestoring(true);
    setNotice(null);
    try {
      const target = next.now;
      const current = layersRef.current;
      for (const layer of current) {
        if (target.layers.some((wanted) => sameSticker(wanted, layer))) continue;
        requestExact(layer.slot, -1);
        studio.removeSticker(layer.slot);
      }
      let touched: number | null = null;
      for (const wanted of target.layers) {
        const now = current.find((layer) => sameSticker(layer, wanted));
        if (now?.placement === wanted.placement) continue;
        if (now) studio.setPlacement(wanted.slot, wanted.placement);
        else await studio.setSticker(wanted.slot, wanted.material, wanted.placement, wanted.onSlot);
        if (studioRef.current !== studio) return;
        touched = wanted.slot;
        requestExact(wanted.slot, 0);
      }
      for (const { slot } of taken) studio.setExistingVisible(slot, !target.scraping.includes(slot));
      const was = selectedRef.current;
      setLayers([...target.layers]);
      setScraping(new Set(target.scraping));
      setStandard(target.standard);
      setHistory(next);
      select(touched ?? (target.layers.some((layer) => layer.slot === was) || taken.some(({ slot }) => slot === was) ? was : null));
    } finally {
      restoringRef.current = false;
      setRestoring(false);
    }
  }, [requestExact, select, setNotice, taken]);
  const canUndo = history.past.length > 0 && !busy && !restoring && adding.size === 0;
  const canRedo = history.future.length > 0 && !busy && !restoring && adding.size === 0;
  const stepBack = useCallback(() => {
    if (canUndo) void goTo(undo(historyRef.current));
  }, [canUndo, goTo]);
  const stepOn = useCallback(() => {
    if (canRedo) void goTo(redo(historyRef.current));
  }, [canRedo, goTo]);

  // -- before and after --
  const showBefore = useCallback((on: boolean) => {
    setBefore(on);
    studioRef.current?.setBefore(on);
  }, []);
  // Anything changed is shown changed: back to After by itself.
  useEffect(() => {
    if (beforeRef.current) showBefore(false);
  }, [layers, scraping, charmDraft, showBefore]);

  // Where every sticker sits: which ones lie on the very same spot, and which
  // are on the gun's other side. On the old studio all ten started on one spot
  // and only the top one could be seen, with nothing to say so.
  const sits = useMemo(() => {
    const studio = phase.kind === 'ready' ? studioRef.current : null;
    const shown = [
      ...taken.filter(({ slot }) => before || !scraping.has(slot)).map(({ slot }) => ({ slot, what: 'fixed' as const })),
      ...(before ? [] : layers.map(({ slot }) => ({ slot, what: 'new' as const }))),
    ];
    const found = shown.flatMap(({ slot, what }) => {
      const where = studio?.where(slot, what);
      return where ? [{ slot, ...where }] : [];
    });
    return { piles: pilesOf(found), back: new Set(found.filter((one) => one.back).map((one) => one.slot)) };
  }, [phase.kind, taken, scraping, layers, before]);

  // -- the spot numbers over the gun --
  const labels = useMemo((): { slot: number; what: 'new' | 'fixed' | 'spot'; pile: number }[] => {
    if (phase.kind !== 'ready') return [];
    // Stickers on one spot share one label, the chosen one's or the top one's.
    const leads = (slot: number) => {
      const pile = sits.piles.get(slot);
      if (!pile) return true;
      return slot === (selected !== null && pile.includes(selected) ? selected : pile[pile.length - 1]);
    };
    const labelled = (slot: number, what: 'new' | 'fixed') => ({ slot, what, pile: sits.piles.get(slot)?.length ?? 1 });
    const fixed = taken
      .filter(({ slot }) => (before || !scraping.has(slot)) && leads(slot))
      .map(({ slot }) => labelled(slot, 'fixed'));
    if (before) return fixed;
    const used = new Set(layers.map((layer) => layer.slot));
    return [
      ...fixed,
      ...(standard ? openSpots.filter((slot) => !used.has(slot)).map((slot) => ({ slot, what: 'spot' as const, pile: 1 })) : []),
      ...layers.filter(({ slot }) => leads(slot)).map(({ slot }) => labelled(slot, 'new')),
    ];
  }, [phase.kind, taken, scraping, layers, standard, openSpots, before, sits, selected]);
  const labelNodes = useRef<Map<string, HTMLSpanElement>>(new Map());
  useEffect(() => {
    const studio = studioRef.current;
    if (phase.kind !== 'ready' || !studio) return undefined;
    studio.onDrawn(() => {
      setFromBack(studio.fromBack());
      for (const { slot, what } of labels) {
        const node = labelNodes.current.get(`${what}-${slot}`);
        if (!node) continue;
        const at = studio.labelAt(slot, what);
        node.style.visibility = at ? 'visible' : 'hidden';
        if (at) node.style.transform = `translate(${at.x.toFixed(1)}px, ${at.y.toFixed(1)}px) translate(-50%, -50%)`;
      }
    });
    return () => studio.onDrawn(null);
  }, [phase.kind, labels]);

  // -- dragging on the gun --
  // The press is taken in the capture phase on the canvas, before the orbit
  // controls see it: on a studio sticker it becomes a drag of that sticker
  // (orbit off until the release); anywhere else it orbits as usual.
  useEffect(() => {
    if (phase.kind !== 'ready') return;
    const studio = studioRef.current;
    if (!studio) return;
    const canvas = studio.canvas;
    let drag: { slot: number; grab: { across: number; up: number }; pointerId: number; placement: StickerPlacement } | null = null;
    // Standard spots (11 Dec 2026): a sticker dragged to the spot nearest the
    // pointer, every spot it could go to marked, that one the brightest.
    let spotDrag: { slot: number; pointerId: number; target: number | null } | null = null;
    const showSpots = (target: number | null) => {
      const used = new Set(layersRef.current.map((l) => l.slot));
      const free = openSpotsRef.current.filter((slot) => !used.has(slot));
      studio.setSpotMarkers(target === null ? free : openSpotsRef.current, target);
    };
    const onSpotMove = (event: PointerEvent) => {
      if (!spotDrag || event.pointerId !== spotDrag.pointerId) return;
      const near = studio.slotNear(event.clientX, event.clientY, openSpotsRef.current);
      if (near === spotDrag.target) return;
      spotDrag.target = near;
      showSpots(near ?? spotDrag.slot);
    };
    const onSpotUp = (event: PointerEvent) => {
      if (!spotDrag || event.pointerId !== spotDrag.pointerId) return;
      const done = spotDrag;
      spotDrag = null;
      draggingRef.current = false;
      studio.setOrbit(true);
      window.removeEventListener('pointermove', onSpotMove);
      window.removeEventListener('pointerup', onSpotUp);
      window.removeEventListener('pointercancel', onSpotUp);
      showSpots(null);
      if (event.type === 'pointerup' && done.target !== null && done.target !== done.slot) {
        void moveToSpotRef.current(done.slot, done.target);
      }
    };
    // The charm is dragged over the flat of slot 0's frame, so it never
    // drops out of the drag when the pointer slips off the gun's edge.
    let charmDrag: { grab: { across: number; up: number }; pointerId: number; placement: CharmPlacement } | null = null;
    const drawCharmAt = (placement: CharmPlacement) => {
      const draft = charmDraftRef.current;
      if (!draft) return;
      const shown: StudioCharm = {
        kind: draft.charmId,
        ...placement,
        sticker: charmStickerRef.current,
        pattern: draft.charmId >= 100 ? draft.pattern : undefined,
      };
      void studio.setCharm(shown);
    };
    // (7 Dec 2026) "the charm should have to go on the model": its loop only ever goes onto the gun's
    // surface under the pointer. Off the gun it stays where it last was.
    const onCharmMove = (event: PointerEvent) => {
      if (!charmDrag || event.pointerId !== charmDrag.pointerId) return;
      const at = studio.placementAt(0, event.clientX, event.clientY);
      if (!at) return;
      const placement = clampCharm({ ...charmDrag.placement, across: at.across, up: at.up });
      if (sameCharmSpot(placement, charmDrag.placement)) return;
      charmDrag.placement = placement;
      drawCharmAt(placement);
    };
    const onCharmUp = (event: PointerEvent) => {
      if (!charmDrag || event.pointerId !== charmDrag.pointerId) return;
      const done = charmDrag;
      charmDrag = null;
      studio.setOrbit(true);
      window.removeEventListener('pointermove', onCharmMove);
      window.removeEventListener('pointerup', onCharmUp);
      window.removeEventListener('pointercancel', onCharmUp);
      setCharmPlacing(false);
      setCharmDraft((previous) => (previous ? { ...previous, placement: done.placement } : previous));
    };
    const startCharmDrag = (event: PointerEvent): boolean => {
      const draft = charmDraftRef.current;
      if (!draft) return false;
      const placing = charmPlacingRef.current;
      if (!placing && !studio.charmAt(event.clientX, event.clientY)) return false;
      let placement = draft.placement;
      const grab = { across: 0, up: 0 };
      if (placing) {
        // Hung where the gun was clicked, on its surface. A click off the gun does nothing.
        const onGun = studio.placementAt(0, event.clientX, event.clientY);
        if (!onGun) return false;
        placement = clampCharm({ ...draft.placement, across: onGun.across, up: onGun.up });
        drawCharmAt(placement);
      }
      event.stopImmediatePropagation();
      event.preventDefault();
      studio.setOrbit(false);
      charmDrag = { grab, pointerId: event.pointerId, placement };
      window.addEventListener('pointermove', onCharmMove);
      window.addEventListener('pointerup', onCharmUp);
      window.addEventListener('pointercancel', onCharmUp);
      return true;
    };

    const onMove = (event: PointerEvent) => {
      if (!drag || event.pointerId !== drag.pointerId) return;
      const at = studio.placementAt(drag.slot, event.clientX, event.clientY);
      if (!at) return;
      const layer = layersRef.current.find((l) => l.slot === drag!.slot);
      if (!layer) return;
      const placement = clampPlacement({ ...layer.placement, across: at.across + drag.grab.across, up: at.up + drag.grab.up });
      drag.placement = placement;
      studio.setPlacement(drag.slot, placement);
    };
    const onUp = (event: PointerEvent) => {
      if (!drag || event.pointerId !== drag.pointerId) return;
      const done = drag;
      drag = null;
      draggingRef.current = false;
      studio.setOrbit(true);
      window.removeEventListener('pointermove', onMove);
      window.removeEventListener('pointerup', onUp);
      window.removeEventListener('pointercancel', onUp);
      setLayers((previous) => previous.map((layer) => (layer.slot === done.slot ? { ...layer, placement: done.placement } : layer)));
      requestExact(done.slot, 0);
    };
    const onDown = (event: PointerEvent) => {
      if (event.button !== 0 || drag || charmDrag || spotDrag) return;
      // Before shows the gun as it is: there is nothing on it to drag.
      if (beforeRef.current || restoringRef.current) return;
      if (charmPlacingRef.current && startCharmDrag(event)) return;
      const slot = studio.stickerAt(event.clientX, event.clientY);
      if (slot === null && startCharmDrag(event)) return;
      if (slot === null) return;
      const layer = layersRef.current.find((l) => l.slot === slot);
      if (!layer) return;
      if (standardRef.current) {
        event.stopImmediatePropagation();
        event.preventDefault();
        select(slot);
        studio.setOrbit(false);
        draggingRef.current = true;
        spotDrag = { slot, pointerId: event.pointerId, target: slot };
        showSpots(slot);
        window.addEventListener('pointermove', onSpotMove);
        window.addEventListener('pointerup', onSpotUp);
        window.addEventListener('pointercancel', onSpotUp);
        return;
      }
      const at = studio.placementAt(slot, event.clientX, event.clientY);
      if (!at) return;
      event.stopImmediatePropagation();
      event.preventDefault();
      select(slot);
      studio.setOrbit(false);
      draggingRef.current = true;
      drag = {
        slot,
        pointerId: event.pointerId,
        grab: { across: layer.placement.across - at.across, up: layer.placement.up - at.up },
        placement: layer.placement,
      };
      window.addEventListener('pointermove', onMove);
      window.addEventListener('pointerup', onUp);
      window.addEventListener('pointercancel', onUp);
    };
    canvas.addEventListener('pointerdown', onDown, true);
    return () => {
      canvas.removeEventListener('pointerdown', onDown, true);
      window.removeEventListener('pointermove', onMove);
      window.removeEventListener('pointerup', onUp);
      window.removeEventListener('pointercancel', onUp);
      window.removeEventListener('pointermove', onCharmMove);
      window.removeEventListener('pointerup', onCharmUp);
      window.removeEventListener('pointercancel', onCharmUp);
      window.removeEventListener('pointermove', onSpotMove);
      window.removeEventListener('pointerup', onSpotUp);
      window.removeEventListener('pointercancel', onSpotUp);
    };
  }, [phase.kind, select, requestExact]);

  // -- keys: nudge, turn, size, remove; Escape closes --
  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent) => {
      const target = event.target as HTMLElement | null;
      if (event.key === 'Escape') {
        event.stopPropagation();
        // Escape in the tray's search empties it first; a second one closes.
        if (target === traySearchRef.current && traySearchRef.current && traySearchRef.current.value !== '') {
          event.preventDefault();
          setTraySearch('');
          return;
        }
        if (askingRef.current) setAsking(false);
        else leaveRef.current();
        return;
      }
      if (askingRef.current) return;
      if (target && (target.tagName === 'INPUT' || target.tagName === 'TEXTAREA' || target.isContentEditable)) return;
      if ((event.ctrlKey || event.metaKey) && !event.altKey) {
        const key = event.key.toLowerCase();
        if (key === 'z' || key === 'y') {
          event.preventDefault();
          if (key === 'y' || event.shiftKey) stepOn();
          else stepBack();
          return;
        }
      }
      if (restoringRef.current) return;
      const slot = selectedRef.current;
      if (slot === null) return;
      const layer = layersRef.current.find((l) => l.slot === slot);
      if (!layer) return;
      if (standardRef.current) {
        // Standard spots: the arrows step to the previous or next open spot.
        if (event.key === 'Delete' || event.key === 'Backspace') {
          remove(slot);
          event.preventDefault();
          return;
        }
        const back = event.key === 'ArrowLeft' || event.key === 'ArrowUp';
        const forward = event.key === 'ArrowRight' || event.key === 'ArrowDown';
        if (!back && !forward) return;
        event.preventDefault();
        const spots = openSpotsRef.current;
        const index = spots.indexOf(slot);
        if (spots.length < 2 || index < 0) return;
        const next = spots[(index + (forward ? 1 : spots.length - 1)) % spots.length]!;
        void moveToSpotRef.current(slot, next);
        return;
      }
      const fine = event.ctrlKey || event.metaKey;
      const step = fine ? 0.05 : 0.25;
      const turn = fine ? 1 : 5;
      const p = layer.placement;
      let next: StickerPlacement | null = null;
      switch (event.key) {
        case 'ArrowLeft': next = { ...p, across: p.across - step }; break;
        case 'ArrowRight': next = { ...p, across: p.across + step }; break;
        case 'ArrowUp': next = { ...p, up: p.up + step }; break;
        case 'ArrowDown': next = { ...p, up: p.up - step }; break;
        case '[': next = { ...p, rotate: p.rotate - turn }; break;
        case ']': next = { ...p, rotate: p.rotate + turn }; break;
        case '-': case '_': next = { ...p, size: p.size - (fine ? 0.01 : 0.05) }; break;
        case '=': case '+': next = { ...p, size: p.size + (fine ? 0.01 : 0.05) }; break;
        case 'Delete': case 'Backspace': remove(slot); event.preventDefault(); return;
        default: return;
      }
      event.preventDefault();
      applyPlacement(slot, next);
    };
    document.addEventListener('keydown', onKeyDown, true);
    return () => document.removeEventListener('keydown', onKeyDown, true);
  }, [applyPlacement, remove, stepBack, stepOn]);

  // -- dropping a tray sticker onto the gun --
  // The tray's tiles are kept in a ref so a drop can find the tile it came
  // from without the drag carrying more than a name.
  const tilesRef = useRef<TrayTile[]>([]);
  const onDrop = useCallback((event: DragEvent<HTMLDivElement>) => {
    event.preventDefault();
    const name = event.dataTransfer.getData('text/x-cs-sticker');
    const tile = tilesRef.current.find((candidate) => candidate.name === name);
    if (!tile) return;
    const source = sourceFor(tile);
    if (!source) return;
    void add(source, { clientX: event.clientX, clientY: event.clientY });
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [add]);

  const toggleGrid = useCallback((on: boolean) => {
    setGrid(on);
    studioRef.current?.setGrid(on);
  }, []);

  const outlinesRef = useRef(outlines);
  outlinesRef.current = outlines;
  const toggleOutlines = useCallback((on: boolean) => {
    setOutlines(on);
    studioRef.current?.setOutlines(on);
    try {
      window.localStorage.setItem(OUTLINES_KEY, on ? '1' : '0');
    } catch {
      // Storage refused: the choice lasts this session only.
    }
  }, []);

  // The new stickers the game would show nowhere, by slot.
  const offGun = useMemo(
    () => layers.filter((layer) => exact.get(layer.slot)?.offGun).map((layer) => layer.slot),
    [layers, exact],
  );

  // -- what the craft buys --
  const buying = useMemo(() => layers.filter((layer) => layer.buy !== undefined), [layers]);
  const sums = useMemo(() => craftSums(layers, scraping.size, wallet?.cents ?? null), [layers, scraping, wallet]);
  const buyTotalCents = sums.cost;
  const short = wallet !== null && buyTotalCents > wallet.cents;
  // The purchase's key: one per set of stickers to buy, so pressing Make
  // craft again after a lost answer is the same purchase to the host, and a
  // changed set is a new one. Moving a sticker about does not change it.
  const buySignature = buying.map((layer) => `${layer.slot}:${layer.name}`).join('|');
  const requestKeyRef = useRef('');
  const buySignatureRef = useRef('');
  if (buySignature !== buySignatureRef.current) {
    buySignatureRef.current = buySignature;
    requestKeyRef.current = buySignature === '' ? '' : newRequestKey();
  }

  // -- Make craft --
  /** Undo never goes back past a purchase: the step before it would buy the same stickers again. */
  const forgetSteps = useCallback((placed: Layer[]) => {
    setHistory(startHistory<Layer>({
      layers: placed,
      scraping: [...scrapingRef.current].sort((a, b) => a - b),
      standard: standardRef.current,
    }));
  }, []);
  // Buys what is missing and puts the design on the gun.
  const craft = useCallback(async () => {
    if ((layers.length === 0 && scraping.size === 0) || busy || restoring || offGun.length > 0 || short) return;
    setBusy(true);
    setNotice(null);
    try {
      const result = await bridge.invoke('inventory/craft', {
        itemId,
        stickers: layers.map((layer): CraftStickerPick => {
          // Shown from slot 0's frame; the game keeps it relative to its own
          // slot's (StudioHandle.slotPlacement converts).
          const placement = studioRef.current?.slotPlacement(layer.slot) ?? layer.placement;
          // A sticker left on its slot's own spot goes on as a plain apply:
          // the game draws its own decal model for it.
          const where = isHome(placement) ? {} : { placement };
          return layer.buy !== undefined
            ? { slot: layer.slot, kit: layer.kit, buy: { name: layer.name, priceCents: layer.buy.priceCents }, ...where }
            : { slot: layer.slot, kit: layer.kit, stickerItemId: layer.itemId, ...where };
        }),
        scrape: [...scraping].sort((a, b) => a - b),
        ...(requestKeyRef.current === '' ? {} : { requestKey: requestKeyRef.current }),
      });
      if (result.crafted === false) {
        // Bought and held, not applied: the bought stickers are the
        // player's now, so they stay on the gun as owned ones and the next
        // Make craft buys nothing. The host's reason is shown here.
        const bydSlot = new Map((result.bought ?? []).map((row) => [row.slot, row.stickerItemId]));
        const held = layersRef.current.map((layer) => {
          const localId = bydSlot.get(layer.slot);
          if (layer.buy === undefined || localId === undefined || localId <= 0) return layer;
          const { buy: _bought, ...rest } = layer;
          return { ...rest, itemId: localId };
        });
        setLayers(held);
        forgetSteps(held);
        setNotice(result.message);
        return;
      }
      onCrafted(result.message);
      onClose();
    } catch (reason: unknown) {
      setNotice(reason instanceof Error ? reason.message : String(reason));
      // The stickers may have been bought although the answer was lost.
      if (buying.length > 0) forgetSteps(layersRef.current);
    } finally {
      setBusy(false);
    }
  }, [layers, scraping, busy, restoring, buying, offGun, short, itemId, onCrafted, onClose, setNotice, forgetSteps]);

  const selectedLayer = selected !== null ? layers.find((layer) => layer.slot === selected) ?? null : null;
  /** The gun's places for the strip, in number order. */
  const places = useMemo(() => [...slots].sort((a, b) => a - b).map((slot): StudioPlace => {
    const rest = { slot, back: sits.back.has(slot), pile: sits.piles.get(slot)?.length ?? 1, offGun: false };
    const layer = layers.find((one) => one.slot === slot);
    if (layer) {
      return {
        ...rest, state: 'new', name: layer.name, artKey: layer.artKey, offGun: offGun.includes(slot),
        ...(layer.buy ? { price: layer.buy.price } : {}),
      };
    }
    const fixed = taken.find((one) => one.slot === slot);
    if (fixed) {
      const known = applied.find((sticker) => sticker.slot === slot);
      return {
        ...rest,
        state: scraping.has(slot) ? 'scraped' : 'kept',
        name: known?.name || t('itm.card.stickerKit').replace('{kit}', String(fixed.kit)),
        artKey: known?.artKey ?? '',
      };
    }
    return { ...rest, state: standard && !standardSlots.includes(slot) ? 'closed' : 'empty', name: '', artKey: '' };
  }), [slots, sits, layers, offGun, taken, applied, scraping, standard, standardSlots, t]);
  const chosen = places.find((place) => place.slot === selected && (place.state === 'new' || place.state === 'kept' || place.state === 'scraped')) ?? null;
  const chosenWear = chosen && !selectedLayer ? applied.find((sticker) => sticker.slot === chosen.slot)?.wear ?? 0 : 0;

  /**
   * The tray's tiles: the player's own stickers first, one tile per sticker
   * with the loose copies behind it (unlocked ones first, so a locked copy
   * is the last to be used), then what the shop's search found that the
   * player does not own. A tile whose copies are all on the gun offers
   * another one at the shop's price.
   */
  const ownedTiles = useMemo(() => {
    const byName = new Map<string, TrayTile>();
    for (const item of stickers) {
      let tile = byName.get(item.name);
      if (!tile) {
        const known = priced.get(item.name);
        tile = {
          name: item.name,
          kit: known?.kit ?? 0,
          rarity: item.rarity,
          artKey: item.artKey,
          owned: [],
          priceCents: known?.priceCents ?? -1,
          price: known?.price ?? '',
          fromShop: false,
        };
        byName.set(item.name, tile);
      }
      if (!placedItems.has(item.id)) {
        tile.owned.push(item);
      }
    }
    for (const tile of byName.values()) {
      tile.owned.sort((a, b) => Number(a.locked) - Number(b.locked));
    }
    return [...byName.values()];
  }, [stickers, priced, placedItems]);

  /**
   * The tray, narrowed by its search (1 Nov 2026): every word typed has to
   * be somewhere in the sticker's name, capsule or rarity, in any order, so
   * "holo kato" finds "Sticker | Titan (Holo) | Katowice 2014". Only what is
   * shown changes: a sticker already put on the gun stays on it, whatever is
   * typed.
   */
  const trayOwned = useMemo(() => {
    const words = traySearch.trim().toLowerCase().split(/\s+/).filter(Boolean);
    const found = ownedTiles.filter((tile) => {
      if (kind && !kindsOf(tile.name).includes(kind)) return false;
      if (words.length === 0) return true;
      const first = tile.owned[0] ?? stickers.find((item) => item.name === tile.name);
      const text = `${tile.name} ${first?.collection ?? ''} ${tile.rarity}`.toLowerCase();
      return words.every((word) => text.includes(word));
    });
    return sortStickers(found, sort);
  }, [ownedTiles, stickers, traySearch, kind, sort]);

  /** The shop's matches the player does not own at all. */
  const trayShop = useMemo(() => {
    const owned = new Set(ownedTiles.map((tile) => tile.name));
    return sortStickers(shopResults, sort)
      .filter((match) => !owned.has(match.name) && (!kind || kindsOf(match.name).includes(kind)))
      .map((match): TrayTile => ({
        name: match.name,
        kit: match.kit,
        rarity: match.rarity,
        artKey: match.artKey,
        owned: [],
        priceCents: match.priceCents,
        price: match.price,
        fromShop: true,
      }));
  }, [shopResults, ownedTiles, kind, sort]);
  tilesRef.current = useMemo(() => [...trayOwned, ...trayShop], [trayOwned, trayShop]);

  // The shop tiles' pictures.
  useEffect(() => {
    const keys = trayShop.map((tile) => tile.artKey).filter((key) => key !== '');
    if (keys.length > 0) requestImages(keys);
  }, [trayShop, requestImages]);

  // -- the charm (6 Dec 2026) --
  // Read from the host when the gun is ready, drawn whenever it changes, and
  // only put on (bought, made, moved or taken off) by the charm's own button:
  // it is its own purchase, not part of Make craft.
  const savedCharm = useMemo(
    () => charmView?.charms.find((charm) => charm.itemId === itemId) ?? null,
    [charmView, itemId],
  );
  const loadCharms = useCallback(
    () =>
      bridge
        .invoke('inventory/charms')
        .then((view) => {
          setCharmView(view);
          return view;
        })
        .catch(() => null),
    [],
  );
  useEffect(() => {
    if (phase.kind !== 'ready') return undefined;
    let cancelled = false;
    void loadCharms().then((view) => {
      if (cancelled || !view) return;
      const on = view.charms.find((charm) => charm.itemId === itemId);
      setCharmDraft(on ? draftOf(on) : null);
      if (on?.stickerArtKey) requestImages([on.stickerArtKey]);
    });
    return () => {
      cancelled = true;
    };
  }, [phase.kind, itemId, loadCharms, requestImages]);

  /** A sticker's art for a slab: one of the player's items, or by name for the slab already made. */
  const slabSticker = useCallback((draft: CharmDraft): Promise<ItemPreviewSticker | null> => {
    const key = draft.stickerItemId > 0 ? `item:${draft.stickerItemId}` : `name:${draft.stickerName}`;
    let pending = materials.current.get(key);
    if (!pending) {
      const params = draft.stickerItemId > 0 ? { itemId: draft.stickerItemId } : { name: draft.stickerName };
      pending = bridge
        .invoke('items/preview', params)
        .then((preview) => preview.stickers[0] ?? null)
        .catch(() => null);
      materials.current.set(key, pending);
    }
    return pending;
  }, []);

  const charmDrawToken = useRef(0);
  useEffect(() => {
    if (phase.kind !== 'ready') return;
    const studio = studioRef.current;
    if (!studio) return;
    const token = ++charmDrawToken.current;
    // Before shows the charm that is on the gun now, not the one being tried.
    const draft = before ? (savedCharm ? draftOf(savedCharm) : null) : charmDraft;
    (async () => {
      if (!draft) {
        charmStickerRef.current = undefined;
        await studio.setCharm(null);
        return;
      }
      let sticker: ItemPreviewSticker | undefined;
      if (draft.charmId === CHARM_SLAB && (draft.stickerItemId > 0 || draft.stickerName !== '')) {
        sticker = (await slabSticker(draft)) ?? undefined;
        if (token !== charmDrawToken.current) return;
        if (!sticker) setNotice(t('studio.noArt').replace('{name}', draft.stickerName));
      }
      charmStickerRef.current = sticker;
      await studio.setCharm({ kind: draft.charmId, ...draft.placement, sticker, pattern: draft.charmId >= 100 ? draft.pattern : undefined });
    })();
    // t is stable per language.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [phase.kind, charmDraft, slabSticker, before, savedCharm]);


  // Only one of the player's own unlocked stickers can be made into a slab.
  // While the host has no charms yet (an older host), any sticker can be
  // tried on, to see it; nothing can be made until the host is updated.
  const charmPreviewOnly = charmView !== null && !charmView.available;
  const tryCs2Charm = useCallback((charmId: number, name: string) => {
    setCharmPicking(false);
    setNotice(null);
    if (savedCharm?.charmId === charmId) {
      setCharmDraft(draftOf(savedCharm));
      return;
    }
    charmKeyRef.current = newRequestKey();
    setCharmDraft((previous) => ({
      charmId,
      stickerItemId: 0,
      stickerName: name,
      stickerArtKey: '',
      placement: previous?.placement ?? savedCharm?.placement ?? CHARM_HOME,
      saved: false,
      // a new charm starts on a pattern picked at random; the player can change it (8 Dec 2026)
      pattern: previous?.charmId === charmId ? previous.pattern : randomPattern(),
    }));
  }, [savedCharm]);

  // The pattern of the CS2 charm being tried (8 Dec 2026). The charm already
  // on the gun keeps its pattern: picking another one buys a new charm.
  const setCharmPattern = useCallback((value: number) => {
    const pattern = clampPattern(value);
    setCharmDraft((previous) => {
      if (!previous || previous.charmId < 100) return previous;
      const onGun = savedCharm !== null && savedCharm.charmId === previous.charmId;
      const saved = onGun && pattern === (savedCharm?.pattern ?? 0);
      if (previous.saved && !saved) charmKeyRef.current = newRequestKey();
      return { ...previous, pattern, saved, stickerName: previous.stickerName };
    });
  }, [savedCharm]);
  /** What the number box shows while it is being typed in. */
  const [patternText, setPatternText] = useState<string | null>(null);

  // The price of the pattern being tried, from the host (CSFloat listings
  // near it), asked a moment after the slider stops.
  const [patternQuote, setPatternQuote] = useState<CharmPatternQuote | null>(null);
  const [patternQuoteError, setPatternQuoteError] = useState<string | null>(null);
  useEffect(() => {
    const draft = charmDraft;
    if (!draft || draft.charmId < 100 || draft.saved) {
      setPatternQuoteError(null);
      return;
    }
    if (patternQuote && patternQuote.charmId === draft.charmId && patternQuote.pattern === draft.pattern) return;
    let live = true;
    const timer = window.setTimeout(() => {
      bridge
        .invoke('inventory/charm-price', { charmId: draft.charmId, pattern: draft.pattern })
        .then((quote) => {
          if (!live) return;
          setPatternQuote(quote);
          setPatternQuoteError(null);
        })
        .catch((reason: unknown) => {
          if (!live) return;
          setPatternQuoteError(reason instanceof Error ? reason.message : String(reason));
        });
    }, 350);
    return () => {
      live = false;
      window.clearTimeout(timer);
    };
  }, [charmDraft, patternQuote]);
  const quoteFits = (draft: CharmDraft | null): boolean =>
    !!draft && !!patternQuote && patternQuote.charmId === draft.charmId && patternQuote.pattern === draft.pattern;

  const pickSlabSticker = useCallback((tile: TrayTile) => {
    const item = tile.owned.find((copy) => !copy.locked);
    if (!item || tile.fromShop) return;
    setCharmPicking(false);
    setNotice(null);
    charmKeyRef.current = newRequestKey();
    setCharmDraft((previous) => ({
      charmId: CHARM_SLAB,
      stickerItemId: item ? item.id : 0,
      stickerName: tile.name,
      stickerArtKey: item ? item.artKey : tile.artKey,
      placement: previous?.placement ?? savedCharm?.placement ?? CHARM_HOME,
      saved: false,
      pattern: 0,
    }));
  }, [savedCharm, charmPreviewOnly]);

  const setCharmSpot = useCallback((change: Partial<CharmPlacement>) => {
    setCharmDraft((previous) => (previous ? { ...previous, placement: clampCharm({ ...previous.placement, ...change }) } : previous));
  }, []);

  const cancelCharm = useCallback(() => {
    setCharmPicking(false);
    setCharmPlacing(false);
    setCharmDraft(savedCharm ? draftOf(savedCharm) : null);
  }, [savedCharm]);

  // What pressing the charm's button would do, and what it costs.
  const charmCost = useMemo((): { cents: number; text: string } => {
    if (!charmDraft || !charmView || charmDraft.saved) return { cents: 0, text: '' };
    if (charmDraft.charmId === CHARM_SLAB) return { cents: charmView.slabFeeCents, text: charmView.slabFee };
    if (charmDraft.charmId === CHARM_DOG_TAG) return { cents: charmView.dogTagCents, text: charmView.dogTagPrice };
    // a CS2 charm: the host's price for its pattern (8 Dec 2026); nothing until it is in
    if (patternQuote && patternQuote.charmId === charmDraft.charmId && patternQuote.pattern === charmDraft.pattern) {
      return { cents: patternQuote.cents, text: patternQuote.price };
    }
    return { cents: 0, text: '\u2026' };
  }, [charmDraft, charmView, patternQuote]);
  const charmChanged = charmDraft !== null && (!charmDraft.saved || !savedCharm || !sameCharmSpot(charmDraft.placement, draftOf(savedCharm).placement));
  /** A CS2 charm being bought whose price is not in yet (or could not be had). */
  const charmPriceMissing = charmDraft !== null && charmDraft.charmId >= 100 && !charmDraft.saved && !quoteFits(charmDraft);
  const charmShort = wallet !== null && charmCost.cents > wallet.cents;

  // Puts a charm on the gun.
  const putCharm = useCallback(async (charmId: number) => {
    const draft = charmDraftRef.current;
    if (charmBusy || busy) return;
    if (charmId !== 0 && !draft) return;
    setCharmBusy(true);
    setNotice(null);
    try {
      const result = await bridge.invoke('inventory/charm', {
        itemId,
        charmId,
        ...(charmId === CHARM_SLAB && draft && !draft.saved ? { stickerItemId: draft.stickerItemId } : {}),
        ...(charmId !== 0 && draft ? { placement: draft.placement } : {}),
        ...(charmId >= 100 && draft ? { pattern: draft.pattern } : {}),
        ...(charmId >= 100 && draft && !draft.saved && patternQuote && patternQuote.charmId === charmId && patternQuote.pattern === draft.pattern
          ? { expectedCents: patternQuote.cents }
          : {}),
        requestKey: charmKeyRef.current,
      });
      charmKeyRef.current = newRequestKey();
      setNotice(result.message, 'info');
      // the item cards' charm marks are read again (charmMarks.ts)
      forgetCharmMarks();
      setCharmPicking(false);
      setCharmPlacing(false);
      const view = await loadCharms();
      const on = view ? view.charms.find((charm) => charm.itemId === itemId) ?? null : result.charm;
      setCharmDraft(on ? draftOf(on) : null);
    } catch (reason: unknown) {
      setNotice(reason instanceof Error ? reason.message : String(reason));
      // the price may have moved: ask again (8 Dec 2026)
      setPatternQuote(null);
    } finally {
      setCharmBusy(false);
    }
  }, [charmBusy, busy, itemId, loadCharms, patternQuote]);

  // -- leaving --
  const unsaved = layers.length > 0 || scraping.size > 0 || charmChanged;
  const leave = useCallback(() => {
    if (unsaved) setAsking(true);
    else onClose();
  }, [unsaved, onClose]);
  leaveRef.current = leave;

  /** What a click on a tile places: the next loose copy, or one to buy. */
  function sourceFor(tile: TrayTile): Source | null {
    const next = tile.owned[0];
    if (next) return { kind: 'owned', item: next };
    if (tile.priceCents > 0) return { kind: 'buy', tile };
    return null;
  }

  /** One tile: the picture, the name, and whether it is the player's (how many) or the shop's (the price). */
  const renderTile = (tile: TrayTile) => {
    const art = tile.artKey ? images.get(tile.artKey) : undefined;
    const from = sourceFor(tile);
    const buys = from?.kind === 'buy';
    /** The player's, with every copy on the gun already: another one is bought. */
    const used = !tile.fromShop && tile.owned.length === 0;
    const pending = adding.has(from?.kind === 'owned' ? `item:${from.item.id}` : `name:${tile.name}`);
    // a slab is made from one of the player's own stickers (opened or traded for), never one from the shop
    const slabPick = charmPicking ? !tile.fromShop && tile.owned.some((copy) => !copy.locked) : false;
    const disabled = charmPicking
      ? !slabPick || charmBusy
      : from === null || pending || busy || phase.kind !== 'ready';
    const title = charmPicking
      ? (slabPick ? t('studio.charmSlabOf').replace('{name}', tile.name) : t('studio.locked'))
      : from === null
      ? t('studio.placed').replace('{name}', tile.name)
      : buys
        ? t('studio.buyTitle').replace('{name}', tile.name).replace('{price}', tile.price)
        : tile.name;
    const says = used
      ? (buys ? t('studio.buyAnother').replace('{price}', tile.price) : t('studio.onGun'))
      : buys
        ? t('studio.buyTag').replace('{price}', tile.price)
        : t('studio.yoursTag');
    return (
      <li key={tile.name}>
        <button
          type="button"
          className={`studio__tray-item studio__tray-item--${tile.fromShop ? 'shop' : used ? 'used' : 'mine'}`}
          disabled={disabled}
          title={title}
          draggable={!disabled}
          onDragStart={(event) => {
            event.dataTransfer.setData('text/x-cs-sticker', tile.name);
            event.dataTransfer.effectAllowed = 'copy';
          }}
          onClick={() => {
            if (charmPicking) pickSlabSticker(tile);
            else if (from) void add(from);
          }}
        >
          <span className="studio__tray-art">{art && <img src={art} alt="" loading="lazy" />}</span>
          <span className="studio__tray-name">{shortName(tile.name)}</span>
          <span className="studio__tray-says">{says}</span>
          {tile.owned.length > 1 && <span className="studio__tray-count">&times;{number(tile.owned.length)}</span>}
          {tile.owned[0]?.locked && <Icon name="lock" size={12} className="studio__tray-lock" label={t('studio.locked')} />}
          {pending && <span className="preview3d__spinner studio__tray-spinner" aria-hidden="true" />}
        </button>
      </li>
    );
  };

  const picker = (mineOnly: boolean) => (
    <StudioPicker
      search={traySearch}
      onSearch={setTraySearch}
      searchRef={traySearchRef}
      source={source}
      onSource={setSource}
      mineOnly={mineOnly}
      kind={kind}
      onKind={setKind}
      sort={sort}
      onSort={setSort}
      mine={trayOwned.map(renderTile)}
      shop={mineOnly ? [] : trayShop.map(renderTile)}
      shopAsked={shopQuery(traySearch, kind).length >= 2}
      shopSearching={shopSearching}
      shopMore={shopTruncated ? t('studio.shopMore').replace('{n}', number(SHOP_SEARCH_LIMIT)) : null}
      none={stickers.length === 0}
      note={
        mineOnly
          ? charmPreviewOnly ? t('studio.charmPickAny') : stickers.length === 0 ? t('studio.charmNoStickers') : t('studio.charmPickSticker')
          : phase.kind === 'ready' && freeSlots.length === 0
            ? t('studio.allFull').replace('{n}', number((standard ? standardSlots : slots).length))
            : null
      }
    />
  );
  const onGunNow = taken.length - scraping.size + layers.length;

  return createPortal(
    <div
      className="preview3d preview3d--studio"
      role="dialog"
      aria-modal="true"
      aria-label={t('studio.title')}
      onMouseDown={(event) => {
        if (event.target === event.currentTarget) leave();
      }}
    >
      <div className="preview3d__card preview3d__card--studio">
        <header className="preview3d__head studio__head">
          <div className="preview3d__titles">
            <h2 className="preview3d__title">
              {t('studio.title')} <span className="studio__of">· {title}</span>
            </h2>
            {subtitle && <p className="preview3d__subtitle">{subtitle}</p>}
          </div>
          <div className="preview3d__actions">
            {charmView !== null && (
              <div className="studio__tabs" role="tablist">
                {(['stickers', 'charm'] as const).map((id) => (
                  <button
                    key={id}
                    type="button"
                    role="tab"
                    aria-selected={tab === id}
                    className={`studio__tab${tab === id ? ' studio__tab--on' : ''}`}
                    onClick={() => {
                      setTab(id);
                      // The tray goes back to putting stickers on the gun.
                      if (id === 'stickers') {
                        setCharmPicking(false);
                        setCharmPlacing(false);
                      } else {
                        goWhole(false);
                      }
                    }}
                  >
                    {id === 'stickers' ? t('studio.tabStickers') : t('studio.charm')}
                  </button>
                ))}
              </div>
            )}
            <button
              type="button"
              className="preview3d__close"
              onClick={leave}
              aria-label={t('itm.preview.close')}
              title={t('itm.preview.close')}
            >
              &#x2715;
            </button>
          </div>
        </header>

        <div className="studio__body">
          <div className="studio__left">
            <div
              className="preview3d__stage studio__stage"
              onDragOver={(event) => {
                if (phase.kind !== 'ready') return;
                event.preventDefault();
                event.dataTransfer.dropEffect = 'copy';
              }}
              onDrop={onDrop}
            >
              <div className="preview3d__canvas" ref={hostRef} />
              {phase.kind === 'loading' && (
                <div className="preview3d__overlay">
                  <span className="preview3d__spinner" aria-hidden="true" />
                  {t('itm.preview.loading')}
                </div>
              )}
              {phase.kind === 'error' && (
                <div className="preview3d__overlay preview3d__overlay--error">
                  <strong>{t('itm.preview.failed')}</strong>
                  <span>{phase.message}</span>
                </div>
              )}
              {phase.kind === 'ready' && (
                <>
                  <div className="studio__labels" aria-hidden="true">
                    {labels.map(({ slot, what, pile }) => (
                      <span
                        key={`${what}-${slot}`}
                        ref={(node) => {
                          if (node) labelNodes.current.set(`${what}-${slot}`, node);
                          else labelNodes.current.delete(`${what}-${slot}`);
                        }}
                        className={`studio__label studio__label--${what}${what !== 'spot' && selected === slot ? ' studio__label--on' : ''}${pile > 1 ? ' studio__label--pile' : ''}`}
                      >
                        {pile > 1 ? t('studio.pileHere').replace('{n}', number(pile)) : slot + 1}
                      </span>
                    ))}
                  </div>
                  <div className="studio__topbar">
                    <div className="studio__tools">
                      <button type="button" className="preview3d__button" disabled={!canUndo} title="Ctrl+Z" onClick={stepBack}>
                        {t('studio.undo')}
                      </button>
                      <button type="button" className="preview3d__button" disabled={!canRedo} title="Ctrl+Y" onClick={stepOn}>
                        {t('studio.redo')}
                      </button>
                      <div className="studio__placing studio__compare" role="group" aria-label={`${t('studio.before')} / ${t('studio.after')}`}>
                        {[true, false].map((on) => (
                          <button
                            key={String(on)}
                            type="button"
                            className={`studio__placing-option${before === on ? ' studio__placing-option--on' : ''}`}
                            aria-pressed={before === on}
                            title={on ? t('studio.beforeTitle') : t('studio.afterTitle')}
                            onClick={() => showBefore(on)}
                          >
                            {on ? t('studio.before') : t('studio.after')}
                          </button>
                        ))}
                      </div>
                    </div>
                    <div className="studio__tools studio__tools--view">
                      {close ? (
                        <button type="button" className="preview3d__button preview3d__button--accent" onClick={() => goWhole()}>
                          {t('studio.wholeGun')}
                        </button>
                      ) : (
                        <>
                          {chosen && (
                            <button type="button" className="preview3d__button" onClick={() => goClose(chosen.slot)}>
                              {t('studio.goClose')}
                            </button>
                          )}
                          <button type="button" className="preview3d__button" onClick={() => goWhole()}>
                            {t('studio.wholeGun')}
                          </button>
                        </>
                      )}
                      <button type="button" className="preview3d__button" onClick={() => goWhole(!fromBack)}>
                        {t('studio.turnRound')}
                        {sits.back.size > 0 && !fromBack && <span className="studio__tool-count">{number(sits.back.size)}</span>}
                      </button>
                    </div>
                  </div>
                  <div className="studio__extras">
                    <label className="studio__toggle" title={t('studio.outlinesHint')}>
                      <input type="checkbox" checked={outlines} onChange={(event) => toggleOutlines(event.target.checked)} />
                      {t('studio.outlines')}
                    </label>
                    <label className="studio__toggle">
                      <input type="checkbox" checked={grid} onChange={(event) => toggleGrid(event.target.checked)} />
                      {t('studio.grid')}
                    </label>
                    <button
                      type="button"
                      className="studio__toggle"
                      aria-expanded={keysOpen}
                      onClick={() => setKeysOpen((open) => !open)}
                    >
                      {t('studio.keysTitle')}
                    </button>
                  </div>
                  {keysOpen && (
                    <div className="studio__keys">
                      <p>{t('studio.hint')}</p>
                      <p>{t('studio.keys')}</p>
                      <p>{t('studio.keysUndo')}</p>
                    </div>
                  )}
                  {before && <div className="studio__empty">{t('studio.beforeNote')}</div>}
                </>
              )}
            </div>

            {tab === 'stickers' && (
              <section className="studio__on-gun" aria-label={t('studio.onGun')}>
                <div className="studio__on-gun-head">
                  <h3 className="studio__heading">
                    {t('studio.onGun')}
                    <span className="studio__count">{number(onGunNow)} / {number((standard ? standardSlots.length : slots.length) || 10)}</span>
                  </h3>
                  <div className="studio__placing" role="group" aria-label={t('studio.placing')}>
                    <button
                      type="button"
                      className={`studio__placing-option${standard ? ' studio__placing-option--on' : ''}`}
                      aria-pressed={standard}
                      disabled={busy || phase.kind !== 'ready'}
                      title={t('studio.placingStandardHint')}
                      onClick={() => void choosePlacing(true)}
                    >
                      {t('studio.placingStandard')}
                    </button>
                    <button
                      type="button"
                      className={`studio__placing-option${!standard ? ' studio__placing-option--on' : ''}`}
                      aria-pressed={!standard}
                      disabled={busy || phase.kind !== 'ready'}
                      title={t('studio.placingFreeHint')}
                      onClick={() => void choosePlacing(false)}
                    >
                      {t('studio.placingFree')}
                    </button>
                  </div>
                </div>
                <StudioStrip places={places} selected={selected} images={images} onPick={pickPlace} />

                {/* The chosen sticker: what it is, how it sits, what it costs, and the way off. */}
                <div className={`studio__now${chosen?.state === 'scraped' ? ' studio__now--scraped' : ''}`}>
                  {chosen === null ? (
                    <p className="studio__now-start">{onGunNow === 0 ? t('studio.empty') : freeSlots.length === 0 ? t('studio.startFull') : t('studio.start')}</p>
                  ) : (
                    <>
                      <span className="studio__now-text">
                        <span className="studio__now-name">
                          <span className="studio__now-number">{chosen.slot + 1}</span>
                          {shortName(chosen.name)}
                        </span>
                        <span className="studio__now-meta">
                          {selectedLayer
                            ? `${selectedLayer.buy ? t('studio.buysThis').replace('{price}', selectedLayer.buy.price) : t('studio.usesOwn')} \u00b7 ${t('studio.wearNew')}`
                            : chosen.state === 'scraped'
                              ? t('studio.scrapeMarked')
                              : `${t('studio.fixed')} \u00b7 ${chosenWear > 0 ? t('studio.wearOf').replace('{n}', String(Math.max(1, Math.round(chosenWear * 100)))) : t('studio.wearNew')}`}
                        </span>
                        {chosen.state === 'new' && scraping.has(chosen.slot) && (
                          <span className="studio__now-loses">{t('studio.replaces')}</span>
                        )}
                        {chosen.pile > 1 && <span className="studio__now-warn">{t('studio.pileNote').replace('{n}', number(chosen.pile))}</span>}
                      </span>
                      {selectedLayer && !standard && (
                        <div className="studio__controls">
                          <label className="studio__control">
                            <span>{t('studio.rotate')}</span>
                            <input
                              type="range"
                              min={0}
                              max={360}
                              step={1}
                              value={Math.round(selectedLayer.placement.rotate)}
                              onChange={(event) => applyPlacement(selectedLayer.slot, { ...selectedLayer.placement, rotate: Number(event.target.value) })}
                            />
                            <output>{Math.round(selectedLayer.placement.rotate)}&deg;</output>
                          </label>
                          <label className="studio__control">
                            <span>{t('studio.size')}</span>
                            <input
                              type="range"
                              min={SIZE_MIN}
                              max={SIZE_MAX}
                              step={0.01}
                              value={selectedLayer.placement.size}
                              onChange={(event) => applyPlacement(selectedLayer.slot, { ...selectedLayer.placement, size: Number(event.target.value) })}
                            />
                            <output>{Math.round(selectedLayer.placement.size * 100)}%</output>
                          </label>
                        </div>
                      )}
                      {selectedLayer && standard && (
                        <div className="studio__spots" role="group" aria-label={t('studio.spot')} title={t('studio.spotHint')}>
                          <span className="studio__spots-label">{t('studio.spot')}</span>
                          {standardSlots.map((slot) => {
                            const blocked = !openSpots.includes(slot);
                            const here = selectedLayer.slot === slot;
                            return (
                              <button
                                key={slot}
                                type="button"
                                className={`studio__spot${here ? ' studio__spot--on' : ''}`}
                                aria-pressed={here}
                                disabled={blocked || busy}
                                title={blocked ? t('studio.spotTaken') : t('studio.spotN').replace('{n}', String(slot + 1))}
                                onClick={() => void moveToSpot(selectedLayer.slot, slot)}
                              >
                                {slot + 1}
                              </button>
                            );
                          })}
                        </div>
                      )}
                      <div className="studio__now-do">
                        {selectedLayer ? (
                          <>
                            {!standard && (
                              <button
                                type="button"
                                className="studio__link"
                                disabled={isHome(selectedLayer.placement)}
                                onClick={() => applyPlacement(selectedLayer.slot, HOME)}
                              >
                                {t('studio.home')}
                              </button>
                            )}
                            <Button disabled={busy || restoring} onClick={() => remove(selectedLayer.slot)}>
                              {t('studio.remove')}
                            </Button>
                          </>
                        ) : chosen.state === 'scraped' ? (
                          <Button disabled={busy || restoring} onClick={() => toggleScrape(chosen.slot)}>{t('studio.keep')}</Button>
                        ) : (
                          <>
                            <span className="studio__now-gone">{t('studio.goneForGood')}</span>
                            <Button variant="danger" disabled={busy || restoring} onClick={() => toggleScrape(chosen.slot)}>
                              {t('studio.scrape')}
                            </Button>
                          </>
                        )}
                      </div>
                    </>
                  )}
                </div>
              </section>
            )}
          </div>

          <aside className="studio__panel">
            {tab === 'stickers' || charmView === null ? (
              picker(false)
            ) : charmPicking ? (
              <>
                <button type="button" className="studio__back" onClick={() => setCharmPicking(false)}>
                  &larr; {t('studio.charm')}
                </button>
                {picker(true)}
              </>
            ) : (
              <div className="studio__scroll">
            <section className="studio__section studio__section--charm">
              <h3 className="studio__heading">{t('studio.charm')}</h3>
              <p className="studio__hint">{t('studio.charmAtOnce')}</p>
              <p className="studio__hint">
                {savedCharm
                  ? t('studio.charmOn').replace(
                      '{name}',
                      savedCharm.charmId === CHARM_SLAB && savedCharm.stickerName
                        ? `${savedCharm.name} \u00b7 ${savedCharm.stickerName}`
                        : savedCharm.hasPattern
                          ? `${savedCharm.name} \u00b7 ${t('studio.charmPatternOf').replace('{n}', number(savedCharm.pattern ?? 0))}`
                          : savedCharm.name,
                    )
                  : t('studio.charmNone')}
              </p>
              {charmPreviewOnly && <p className="studio__notice">{charmView.error || t('studio.charmHostOld')}</p>}
              <div className="studio__charm-picks">
                <button
                  type="button"
                  className={`preview3d__button${charmPicking || charmDraft?.charmId === CHARM_SLAB ? ' studio__charm-pick--on' : ''}`}
                  disabled={charmBusy || phase.kind !== 'ready'}
                  onClick={() => setCharmPicking((on) => !on)}
                  title={t('studio.charmSlabTitle').replace('{price}', charmView.slabFee)}
                >
                  {t('studio.charmSlab')}
                  <span className="studio__charm-price">{charmView.slabFee}</span>
                </button>
              </div>
              {(charmView.catalog?.length ?? 0) > 0 && (
                <div className="studio__cs2">
                  <button
                    type="button"
                    className={`preview3d__button studio__cs2-toggle${cs2Open || (charmDraft?.charmId ?? 0) >= 100 ? ' studio__charm-pick--on' : ''}`}
                    disabled={charmBusy || phase.kind !== 'ready'}
                    onClick={() => setCs2Open((open) => !open)}
                  >
                    {t('studio.charmCs2').replace('{n}', number(charmView.catalog?.length ?? 0))}
                  </button>
                  {cs2Open && (
                    <>
                      <input
                        className="field studio__search-input"
                        type="text"
                        value={cs2Search}
                        placeholder={t('studio.charmCs2Search')}
                        aria-label={t('studio.charmCs2Search')}
                        spellCheck={false}
                        autoComplete="off"
                        onChange={(event) => setCs2Search(event.target.value)}
                      />
                      <ul className="studio__cs2-list">
                        {(charmView.catalog ?? [])
                          .filter((entry) => {
                            const words = cs2Search.trim().toLowerCase().split(/\s+/).filter(Boolean);
                            const text = `${entry.name} ${entry.grade}`.toLowerCase();
                            return words.every((word) => text.includes(word));
                          })
                          .map((entry) => (
                            <li key={entry.id}>
                              <button
                                type="button"
                                className={`studio__cs2-item studio__cs2-item--${entry.grade.toLowerCase().replace(/\s+/g, '-')}${charmDraft?.charmId === entry.id ? ' studio__cs2-item--on' : ''}`}
                                disabled={charmBusy}
                                title={`${entry.name} \u00b7 ${entry.grade} \u00b7 ${entry.price}`}
                                onClick={() => tryCs2Charm(entry.id, entry.name)}
                              >
                                <img src={entry.icon} alt={entry.name} loading="lazy" />
                                <span className="studio__cs2-name">{entry.name}</span>
                                <span className="studio__cs2-price">{entry.price}</span>
                              </button>
                            </li>
                          ))}
                      </ul>
                    </>
                  )}
                </div>
              )}
              {charmDraft && (
                <div className="studio__controls">
                  {charmDraft.charmId >= 100 && (() => {
                    const cs2 = charmView.catalog?.find((entry) => entry.id === charmDraft.charmId);
                    return cs2 ? (
                      <div className="studio__charm-sticker">
                        <img src={cs2.icon} alt="" />
                        <span>{`${cs2.name} \u00b7 ${cs2.grade}`}</span>
                      </div>
                    ) : null;
                  })()}
                  {charmDraft.charmId >= 100 && (
                    <div className="studio__pattern">
                      <label className="studio__control">
                        <span>{t('studio.charmPattern')}</span>
                        <input
                          type="range"
                          min={0}
                          max={CHARM_PATTERN_MAX}
                          step={1}
                          value={charmDraft.pattern}
                          disabled={charmBusy}
                          onChange={(event) => {
                            setPatternText(null);
                            setCharmPattern(Number(event.target.value));
                          }}
                        />
                        <input
                          className="field studio__pattern-box"
                          type="text"
                          inputMode="numeric"
                          aria-label={t('studio.charmPattern')}
                          value={patternText ?? String(charmDraft.pattern)}
                          disabled={charmBusy}
                          onChange={(event) => {
                            const text = event.target.value.replace(/[^0-9]/g, '').slice(0, 6);
                            setPatternText(text);
                            if (text !== '') setCharmPattern(Number(text));
                          }}
                          onBlur={() => setPatternText(null)}
                          onKeyDown={(event) => {
                            if (event.key === 'Enter') setPatternText(null);
                          }}
                        />
                      </label>
                      <div className="studio__readout">
                        <span>{t('studio.charmPatternHint')}</span>
                        <button
                          type="button"
                          className="studio__link"
                          disabled={charmBusy}
                          onClick={() => {
                            setPatternText(null);
                            setCharmPattern(randomPattern());
                          }}
                        >
                          {t('studio.charmPatternRandom')}
                        </button>
                      </div>
                      {!charmDraft.saved && (
                        <p className="studio__fine">
                          {quoteFits(charmDraft) && patternQuote
                            ? patternQuote.fromMarket
                              ? t('studio.charmPriceMarket')
                                  .replace('{low}', number(patternQuote.low))
                                  .replace('{high}', number(patternQuote.high))
                                  .replace('{n}', number(patternQuote.listings))
                              : t('studio.charmPriceList')
                            : patternQuoteError ?? t('studio.charmPriceLoading')}
                        </p>
                      )}
                      {!charmDraft.saved && savedCharm !== null && savedCharm.charmId === charmDraft.charmId && (
                        <p className="studio__fine">{t('studio.charmPatternNote')}</p>
                      )}
                    </div>
                  )}
                  {charmDraft.charmId === CHARM_SLAB && charmDraft.stickerName !== '' && (
                    <div className="studio__charm-sticker">
                      {charmDraft.stickerArtKey && images.get(charmDraft.stickerArtKey)
                        ? <img src={images.get(charmDraft.stickerArtKey)} alt="" />
                        : <span className="studio__layer-blank" />}
                      <span>{charmDraft.stickerName}</span>
                    </div>
                  )}
                  <label className="studio__toggle">
                    <input type="checkbox" checked={charmPlacing} onChange={(event) => setCharmPlacing(event.target.checked)} />
                    {t('studio.charmPlace')}
                  </label>
                  <label className="studio__control">
                    <span>{t('studio.charmTurn')}</span>
                    <input
                      type="range"
                      min={0}
                      max={360 - CHARM_TURN_STEP}
                      step={CHARM_TURN_STEP}
                      value={charmDraft.placement.rotate}
                      onChange={(event) => setCharmSpot({ rotate: Number(event.target.value) })}
                    />
                    <output>{Math.round(charmDraft.placement.rotate)}&deg;</output>
                  </label>
                  <div className="studio__readout">
                    <span>{t('studio.offset').replace('{x}', charmDraft.placement.across.toFixed(2)).replace('{y}', charmDraft.placement.up.toFixed(2))}</span>
                    <button type="button" className="studio__link" onClick={() => setCharmSpot(CHARM_HOME)}>
                      {t('studio.home')}
                    </button>
                  </div>
                  {charmChanged && (
                    <div className="studio__charm-actions">
                      <Button
                        variant="primary"
                        disabled={charmBusy || busy || charmShort || charmPreviewOnly || charmPriceMissing || (charmDraft.charmId === CHARM_SLAB && !charmDraft.saved && charmDraft.stickerItemId <= 0)}
                        onClick={() => void putCharm(charmDraft.charmId)}
                      >
                        {charmBusy
                          ? t('studio.making')
                          : charmDraft.saved
                            ? t('studio.charmMove')
                            : charmDraft.charmId === CHARM_SLAB
                              ? t('studio.charmMakeSlab').replace('{price}', charmCost.text)
                              : t('studio.charmBuy').replace('{price}', charmCost.text)}
                      </Button>
                      <button type="button" className="studio__link" disabled={charmBusy} onClick={cancelCharm}>
                        {t('studio.charmCancel')}
                      </button>
                    </div>
                  )}
                  {charmShort && wallet !== null && (
                    <p className="studio__notice">{t('studio.cantAfford').replace('{wallet}', wallet.text)}</p>
                  )}
                  {!charmDraft.saved && (
                    <p className="studio__fine">
                      {charmDraft.charmId === CHARM_SLAB ? t('studio.charmSlabNote') : ''}
                      {savedCharm ? ` ${t('studio.charmReplaceNote')}` : ''}
                    </p>
                  )}
                </div>
              )}
              {savedCharm && (
                <ConfirmButton
                  variant="secondary"
                  disabled={charmBusy || busy}
                  armedLabel={t('studio.charmRemoveConfirm')}
                  onConfirm={() => void putCharm(0)}
                >
                  {t('studio.charmRemove')}
                </ConfirmButton>
              )}
            </section>
              </div>
            )}
          </aside>
        </div>

        {/* Make craft and what it does: one line along the bottom, always in sight. */}
        <footer className="studio__make">
          <div className="studio__make-says">
            {notice && (
              <p className={`studio__notice${notice.tone === 'info' ? ' studio__notice--info' : ''}`} role="status">{notice.text}</p>
            )}
            {offGun.length > 0 && (
              <p className="studio__notice">
                {t('studio.offGun').replace('{slots}', offGun.map((slot) => String(slot + 1)).join(', '))}
              </p>
            )}
            {tab === 'charm' ? (
              <p className="studio__hint">{t('studio.charmAtOnce')}</p>
            ) : sums.nothing ? (
              <p className="studio__hint">{t('studio.sumNone')}</p>
            ) : (
              <>
                <ul className="studio__sum-list" aria-label={t('studio.sumTitle')}>
                  {sums.own > 0 && <li>{t('studio.sumOwn').replace('{n}', number(sums.own))}</li>}
                  {sums.bought > 0 && (
                    <li>{t('studio.sumBuy').replace('{n}', number(sums.bought)).replace('{total}', formatCents(sums.cost))}</li>
                  )}
                  {sums.scraped > 0 && <li className="studio__sum-gone">{t('studio.sumScrape').replace('{n}', number(sums.scraped))}</li>}
                </ul>
                <p className={short ? 'studio__notice' : 'studio__fine'}>
                  {short && wallet !== null
                    ? t('studio.cantAfford').replace('{wallet}', wallet.text)
                    : `${t('studio.notSaved')} ${t('studio.gameClosed')}${
                      sums.bought > 0 && wallet !== null
                        ? ` ${t('studio.sumWallet').replace('{wallet}', wallet.text).replace('{after}', formatCents(sums.walletAfter ?? 0))}.`
                        : ''}`}
                </p>
              </>
            )}
          </div>
          {tab === 'charm' ? (
            <Button onClick={() => {
              setTab('stickers');
              setCharmPicking(false);
              setCharmPlacing(false);
            }}>{t('studio.backToStickers')}</Button>
          ) : (
            <ConfirmButton
              variant="primary"
              disabled={busy || restoring || adding.size > 0 || (layers.length === 0 && scraping.size === 0) || phase.kind !== 'ready' || offGun.length > 0 || short}
              armedLabel={
                (layers.length > 0 && scraping.size > 0
                  ? t('studio.makeConfirmBoth').replace('{n}', String(layers.length)).replace('{m}', String(scraping.size))
                  : layers.length > 0
                    ? t('studio.makeConfirm').replace('{n}', String(layers.length))
                    : t('studio.makeConfirmScrape').replace('{m}', String(scraping.size))) +
                (buying.length > 0
                  ? ` · ${t('studio.paying').replace('{total}', formatCents(buyTotalCents)).replace('{n}', number(buying.length))}`
                  : '')
              }
              onConfirm={() => void craft()}
            >
              {busy ? t('studio.making') : t('studio.make')}
            </ConfirmButton>
          )}
        </footer>

        {asking && (
          <div className="studio__ask" role="alertdialog" aria-modal="true" aria-labelledby="studio-ask-title">
            <div className="studio__ask-card">
              <h3 className="studio__ask-title" id="studio-ask-title">{t('studio.leaveTitle')}</h3>
              <p className="studio__ask-body">{t('studio.leaveBody')}</p>
              <div className="studio__ask-actions">
                <Button onClick={onClose}>{t('studio.leaveGo')}</Button>
                <Button variant="primary" autoFocus onClick={() => setAsking(false)}>{t('studio.leaveStay')}</Button>
              </div>
            </div>
          </div>
        )}
      </div>
    </div>,
    document.body,
  );
}

