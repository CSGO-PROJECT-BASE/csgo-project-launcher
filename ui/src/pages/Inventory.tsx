// The inventory and all its tools.

import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import type { PointerEvent as ReactPointerEvent } from 'react';

import { Panel } from '../components/Panel';
import { Button } from '../components/Button';
import { AuctionListDialog } from '../components/AuctionListDialog';
import { QuickSellDialog } from '../components/QuickSellDialog';
import { ClearInventoryDialog } from '../components/ClearInventoryDialog';
import { QuickOpenPanel } from '../components/QuickOpenPanel';
import { QuickOpenResults } from '../components/QuickOpenResults';
import { QuickOpenLive } from '../components/QuickOpenLive';
import {
  InventoryFilterBar,
  NO_FILTERS,
  useInventoryFilterMatches,
} from '../components/InventoryFilterPanel';
import { SortControl } from '../components/SortControl';
import { rarityRank, readSortChoice, sortName, sortRows, storeSortChoice } from '../inventorySort';
import type { SortChoice, SortField, SortKeys } from '../inventorySort';
import type { InventoryFilters } from '../components/InventoryFilterPanel';
import { TradeUpPanel } from '../components/TradeUpPanel';
import type { TradeUpCost } from '../components/TradeUpPanel';
import { TradeUpResultDialog } from '../components/TradeUpResultDialog';
import { ItemCard, cardArtKeys } from '../components/ItemCard';
import { ItemPreview3D } from '../components/ItemPreview3D';
import { StickerStudio, canStudio } from '../components/StickerStudio';
import { isStickerItem, isVanillaKnife } from '../components/itemPreview/useInspect';
import type { InspectDetail } from '../components/itemPreview/InspectFacts';
import { Select } from '../components/Select';
import { Icon } from '../components/Icon';
import { StorageUnitPopover } from '../components/StorageUnitPopover';
import { bridge } from '../bridge/bridge';
import { useBridgeEvent, useCurrencies, useInventory } from '../bridge/useBridge';
import { useI18n } from '../i18n/i18n';
import type { PageId } from '../components/Sidebar';
import { useItemImages } from './inventoryImages';
import { formatFloat } from '../wear';
import type {
  BridgeStatus,
  FloatRankEntry,
  InventoryEntry,
  QuickOpenItem,
  QuickOpenProgress,
  QuickOpenResult,
  TradeUpAutoResult,
} from '../bridge/types';
import './Inventory.css';

interface InventoryProps {
  status: BridgeStatus;
  /** For the way out of an empty inventory (29 Nov 2026). */
  onNavigate?: (page: PageId) => void;
  /** Opens already searching for this, from the Skin Database. */
  initialSearch?: string;
}

/**
 * Ported from GraphicalClient::draw_inventory.
 *
 * The one page where the migration's whole argument shows: the GDI grid pages
 * twenty items at a time because drawing a thousand cards per frame is not
 * possible, and every scroll is a full-window repaint. This one virtualises --
 * only the rows crossing the viewport exist in the DOM -- so the same thousand
 * items scroll continuously at compositor speed, and pagination disappears
 * because it was a workaround, not a feature.
 *
 * Nothing here decides what an item is worth, what tier a pattern is, or how a
 * rarity is spelled. All of that arrives from C++ (see inventory/list), which
 * is the same pricing code the classic page uses.
 */

/**
 * What the grid can be sorted by (16 Dec 2026). The order is picked here and
 * the direction with its own button beside it (see SortControl); both are
 * applied in the page to the launcher's "Most recent" list, and remembered.
 */
const SORT_FIELDS: readonly SortField[] = ['recent', 'value', 'float', 'name', 'rarity', 'stickers', 'collection', 'kills'];
const SORT_KEY = 'cs.inventory.sort';
const DEFAULT_SORT: SortChoice = { by: 'recent', dir: 'desc' };

/**
 * What an item is worth for the sort: its own price, or for a storage unit
 * the box plus everything inside (the same sum the launcher's own value sort
 * used). Null while a price is not known yet, so it sorts last.
 */
function worthCents(item: InventoryEntry): number | null {
  if (item.storedCount > 0) {
    if (item.storedValueCents === null) return null;
    return (item.priceCents ?? 0) + item.storedValueCents;
  }
  return item.priceKnown ? item.priceCents : null;
}

function inventorySortKeys(item: InventoryEntry, index: number, count: number): SortKeys {
  return {
    id: item.id,
    name: sortName(item.name),
    // The launcher sends the list newest first.
    recent: count - index,
    value: worthCents(item),
    float: item.isSkin && item.floatValue !== null ? item.floatValue : null,
    rarity: rarityRank(item.rarity),
    stickers: item.stickers.length,
    collection: item.collection ?? '',
    kills: item.statTrak ? item.statTrakKills : null,
  };
}

/**
 * Items per page.
 *
 * The grid virtualises regardless, so paging is not what makes it fast -- it is
 * what makes a large inventory navigable. 168 items in one scroll has no
 * landmarks; "page 3 of 4" does. The largest option is deliberately bigger than
 * the GDI page of 20, because virtualisation is what removed the reason that
 * number was small.
 */
const PAGE_SIZES = [24, 48, 96, 200];


/**
 * The newest quick open this PC has shown the card for (its finishedAt), so a
 * run that finished while the player was on another page is shown once when
 * they come back, and never again after that.
 */
const QUICK_OPEN_SEEN_KEY = 'cs.quickOpen.lastSeen';
/** How long the live screen fades over the results card: --motion-crossfade, and a frame. */
const LIVE_FADE_MS = 650;

function readQuickOpenSeen(): number {
  try {
    return Number(window.localStorage.getItem(QUICK_OPEN_SEEN_KEY) ?? 0) || 0;
  } catch {
    return 0;
  }
}

function writeQuickOpenSeen(finishedAt: number): void {
  try {
    window.localStorage.setItem(QUICK_OPEN_SEEN_KEY, String(finishedAt));
  } catch {
    // Storage refused: the only cost is that this haul may be shown again.
  }
}

// Kept in step with .card's height in components/ItemCard.css.
const CARD_HEIGHT = 204;
const CARD_GAP = 12;
/** Rows kept above and below the viewport, so a fast scroll never shows a gap. */
const OVERSCAN_ROWS = 2;
const ROW_PITCH = CARD_HEIGHT + CARD_GAP;
/** The narrowest a card may get before the grid drops a column (the game's tile is 192). */
const CARD_MIN_WIDTH = 176;

/**
 * Whether two scroll positions show the same rows.
 *
 * The grid only depends on WHICH rows cross the viewport, and a scroll event
 * arrives for every few pixels. Keeping the old position while the rows are
 * the same means the page (and every card on it) is drawn again once per row
 * scrolled past, not once per scroll event.
 */
function sameRows(a: { top: number; height: number }, b: { top: number; height: number }): boolean {
  return (
    Math.floor(a.top / ROW_PITCH) === Math.floor(b.top / ROW_PITCH) &&
    Math.ceil((a.top + a.height) / ROW_PITCH) === Math.ceil((b.top + b.height) / ROW_PITCH)
  );
}

/**
 * Which cards get the "3D" button: painted skins, knives (vanilla ones too --
 * they are named plainly, "Karambit", so they need their own check), gloves
 * and stickers (shown on their own, as a card to turn over). Anything else
 * -- cases, agents -- has no model, and the launcher would only answer
 * "no 3D model".
 */
function canInspect(item: InventoryEntry): boolean {
  if (item.storedCount > 0) return false;
  return item.isSkin || item.name.startsWith('\u2605') || isVanillaKnife(item.name) || isStickerItem(item);
}

function inspectTarget(item: InventoryEntry & { floatRank?: number; floatRankOf?: number }): {
  id: number;
  dbItemId: number;
  title: string;
  subtitle: string;
  detail?: InspectDetail;
} {
  const title = item.statTrak ? `StatTrak\u2122 ${item.name}` : item.name;
  const parts: string[] = [];
  // A sticker has no float or pattern of its own to show.
  if (!isStickerItem(item)) {
    if (item.wear) parts.push(item.wear);
    if (item.floatValue !== null) parts.push(formatFloat(item.floatValue));
    if (item.pattern !== null) parts.push(`#${item.pattern}`);
  }
  const detail: InspectDetail | undefined = isStickerItem(item)
    ? undefined
    : {
        floatValue: item.floatValue,
        floatRank: item.floatRank,
        floatRankOf: item.floatRankOf,
        stickers: item.stickers,
      };
  return { id: item.id, dbItemId: item.dbItemId, title, subtitle: parts.join('  \u00b7  '), detail };
}

// The Inventory page.
export function Inventory({ status, onNavigate, initialSearch = '' }: InventoryProps) {
  const [sort, setSortState] = useState<SortChoice>(() => readSortChoice(SORT_KEY, SORT_FIELDS, DEFAULT_SORT));
  const setSort = (next: SortChoice) => {
    setSortState(next);
    storeSortChoice(SORT_KEY, next);
  };
  const [filter, setFilter] = useState(initialSearch);
  // THE SHARED SETTING, not a state of this page.
  //
  // This dropdown used to hold a local 'USD' that changed the grid and nothing
  // else -- so the backpack could be showing euros while the wallet two inches
  // above it showed dollars, and neither was wrong. It writes the one stored
  // display currency now, the same one Settings and the header pill write, and
  // every other page follows it through settings.changed.
  const { currency, storedCurrency, setCurrency, t } = useI18n();
  const pageSizeOptions = PAGE_SIZES.map((size) => ({
    value: String(size),
    label: t('itm.inv.perPage').replace('{n}', String(size)),
  }));
  const { inventory, error, loading, refresh } = useInventory(status, 'recent', filter, currency);
  const currencies = useCurrencies(status);
  const { images, request } = useItemImages();

  const [pageSize, setPageSize] = useState(48);
  const [page, setPage] = useState(0);
  // The item open in the 3D preview, if any.
  const [inspecting, setInspecting] = useState<ReturnType<typeof inspectTarget> | null>(null);
  /** The sticker studio, open on one of the player's guns (21 Oct 2026). */
  const [studio, setStudio] = useState<{ id: number; title: string; subtitle: string } | null>(null);
  const [selected, setSelected] = useState<ReadonlySet<number>>(new Set());
  const [confirming, setConfirming] = useState<'delete' | 'open' | null>(null);
  // The one Clear inventory button (9 Oct 2026): a dialog with the filters.
  const [clearing, setClearing] = useState(false);
  // Quick sell by filter (8 Nov 2026): pick by type, rarity, float, price,
  // collection and name, like the auto trade-up, then the Quick sell dialog.
  const [sellingByFilter, setSellingByFilter] = useState(false);
  // 18 Oct 2026: a running quick open's live screen, and whether the player
  // sent it to the background.
  const [liveOpen, setLiveOpen] = useState<QuickOpenProgress | null>(null);
  const [liveHidden, setLiveHidden] = useState(false);
  // 20 Oct 2026: the live screen's last frame, kept for a moment after the
  // run finishes so it can fade out over the results card (see
  // QuickOpenLive's `leaving`), and whether the results card was opened
  // straight from it.
  const [liveLeaving, setLiveLeaving] = useState<QuickOpenProgress | null>(null);
  const [resultsContinued, setResultsContinued] = useState(false);
  const liveShownRef = useRef<QuickOpenProgress | null>(null);
  // The last quick open's haul, shown in its own card until closed.
  const [quickOpened, setQuickOpened] = useState<QuickOpenResult | null>(null);
  // What the live screen is showing right now, read when the run finishes.
  liveShownRef.current = liveOpen && !liveHidden && !quickOpened ? liveOpen : null;
  // Trade-ups (8 Oct 2026): the panel, and the last contract's or auto run's
  // outputs, shown in the same card as a quick open.
  const [tradingUp, setTradingUp] = useState(false);
  const [tradeUpResult, setTradeUpResult] = useState<
    | { kind: 'one'; item: QuickOpenItem; message: string; cost: TradeUpCost }
    | { kind: 'auto'; result: TradeUpAutoResult }
    | null
  >(null);
  const [busy, setBusy] = useState(false);
  /** Ids with a lock round trip in flight -- per card, so one does not disable the grid. */
  const [locking, setLocking] = useState<ReadonlySet<number>>(new Set());
  const [notice, setNotice] = useState<string | null>(null);

  // The not-for-trade set, by HOST item id (the list is the community's, not
  // this launcher's). Read once the launcher is ready and again after every
  // toggle; a host that predates the list simply leaves it empty and the
  // first toggle says why.
  const [noOffers, setNoOffers] = useState<ReadonlySet<number>>(new Set());
  const [noOffersUnsupported, setNoOffersUnsupported] = useState(false);
  // 7 Oct 2026: true once the list of marked items has been read. The whole
  // list is sent back on every change, so a press before the first read had
  // landed sent a list holding only that one item and wiped every other mark.
  const noOffersRead = useRef(false);
  const readNoOffers = useCallback(() => {
    bridge
      .invoke('trade/no-offers')
      .then((result) => {
        noOffersRead.current = true;
        setNoOffers(new Set(result.itemIds));
        setNoOffersUnsupported(false);
      })
      .catch(() => setNoOffersUnsupported(true));
  }, []);
  useEffect(() => {
    if (status !== 'ready') {
      setNoOffers(new Set());
      return;
    }
    readNoOffers();
  }, [status, readNoOffers]);

  const everything = useMemo(() => inventory?.items ?? [], [inventory]);
  // The grid's order (16 Dec 2026): sorted here, from the launcher's newest-first list.
  const sorted = useMemo(
    () => sortRows(everything, sort, (item, index) => inventorySortKeys(item, index, everything.length)),
    [everything, sort],
  );
  // M38: "Equipped only" narrows the grid to the loadout. Client-side: the
  // list already carries each item's equip state.
  const [equippedOnly, setEquippedOnly] = useState(false);
  // 18 Oct 2026: the standing filter panel. The filters stay in force
  // whether the panel is open or folded away -- but only while the page is
  // open (22 Oct 2026): leaving the inventory and coming back starts with no
  // filters, as the search box always has, instead of quietly re-applying
  // the last ones.
  const [filters, setFilters] = useState<InventoryFilters>(NO_FILTERS);
  const { matches: filterMatches, working: filtering } = useInventoryFilterMatches(filters, everything, currency);
  const all = useMemo(
    () =>
      sorted.filter(
        (item) =>
          (!equippedOnly || item.equipped.length > 0) &&
          (filterMatches === null || filterMatches.has(item.id)) &&
          (filters.locked === 'any' || item.locked === (filters.locked === 'locked')),
      ),
    [sorted, equippedOnly, filterMatches, filters.locked],
  );
  // What the selection points at, for the equip buttons and the delete guard.
  const selectedEntries = useMemo(() => all.filter((item) => selected.has(item.id)), [all, selected]);
  const single = selectedEntries.length === 1 ? selectedEntries[0] : null;
  // Storage units from the launcher (9 Oct 2026): the units the player
  // holds (not inside another unit), for "Store in...". A selection that is
  // itself all units has nowhere to go.
  const units = useMemo(() => everything.filter((item) => item.name === 'Storage Unit'), [everything]);
  const [storeUnit, setStoreUnit] = useState<number>(0);
  const storeTargets = units.filter((unit) => !selected.has(unit.id));
  const storeTarget = storeTargets.find((unit) => unit.id === storeUnit) ?? storeTargets[0] ?? null;
  const storable = selectedEntries.filter((item) => item.name !== 'Storage Unit');
  const [retrieving, setRetrieving] = useState(false);
  const [auctioning, setAuctioning] = useState<InventoryEntry | null>(null);
  // Quick sell (10 Oct 2026): the skins in the selection, sold back for wallet
  // money. Stickers too from 12 Oct 2026 (a sticker on its own, not one stuck
  // on a skin); the host still has the final say on every item. Vanilla
  // knives too from 11 Nov 2026: no finish, so not "isSkin", but they have
  // a price and the host takes them.
  const [quickSelling, setQuickSelling] = useState<InventoryEntry[] | null>(null);
  // Cases too from 6 Dec 2026 (the owner's choice, with the inventory limit).
  const quickSellable = selectedEntries.filter(
    (item) =>
      (item.isSkin || isVanillaKnife(item.name) || item.itemType === 'Sticker' || item.itemType === 'Case') &&
      item.name !== 'Storage Unit',
  );
  const equippedSelected = selectedEntries.filter((item) => item.equipped.length > 0);

  // FLOAT MEDALS. Which of these items are the No.1/2/3 lowest float of their
  // exact skin across every player on the host. Asked once when the page is
  // ready and again on every inventory.changed -- NOT on a sort or a search,
  // which change nothing about who holds the lowest float. A medal is
  // decoration: the grid renders without it and gains it when the host
  // answers, and a host that does not answer costs the page nothing.
  const [ranks, setRanks] = useState<ReadonlyMap<number, FloatRankEntry>>(new Map());
  useEffect(() => {
    if (status !== 'ready') {
      setRanks(new Map());
      return;
    }
    let cancelled = false;
    const read = () => {
      bridge
        .invoke('inventory/float-ranks')
        .then((result) => {
          if (cancelled) return;
          setRanks(new Map(result.ranks.map((entry) => [entry.id, entry])));
        })
        .catch(() => {
          /* decoration only; the previous medals stand until the next answer */
        });
    };
    read();
    const stop = bridge.on('inventory.changed', read);
    return () => {
      cancelled = true;
      stop();
    };
  }, [status]);

  const pages = Math.max(1, Math.ceil(all.length / pageSize));
  // Clamped rather than reset: filtering down to fewer pages should land you on
  // the last one, not throw you back to the first.
  const current = Math.min(page, pages - 1);
  const items = useMemo(
    () => all.slice(current * pageSize, current * pageSize + pageSize),
    [all, current, pageSize],
  );

  // A new search is a new list, so it starts at the top -- of the list AND of
  // the scroll container, which would otherwise stay where the last page left
  // it and open on blank space.
  //
  // 22 Oct 2026: a new search, sort or filter only -- not any change in the
  // count. Locking, selling, storing or opening an item changes the count
  // too, and every one of those threw the player back to page 1. A list that
  // shrinks past the page you are on is handled by the clamp above.
  const filtersKey = JSON.stringify(filters);
  useEffect(() => {
    setPage(0);
  }, [filter, sort.by, sort.dir, filtersKey, equippedOnly]);

  // Selected ids that no longer exist -- deleted in game, traded away -- are
  // dropped, so the count and the Delete button stay honest.
  useEffect(() => {
    setSelected((previous) => {
      if (previous.size === 0) return previous;
      const alive = new Set(items.map((item) => item.id));
      const next = new Set([...previous].filter((id) => alive.has(id)));
      return next.size === previous.size ? previous : next;
    });
  }, [items]);

  // -- virtualisation ----------------------------------------------------
  const scrollRef = useRef<HTMLDivElement | null>(null);
  const [columns, setColumns] = useState(5);
  const [viewport, setViewport] = useState({ top: 0, height: 900 });

  useEffect(() => {
    const element = scrollRef.current;
    if (!element) return;
    // Column count follows the measured grid rather than a media query, so it
    // is right on the first frame instead of after a reflow.
    const observer = new ResizeObserver(() => {
      const width = element.clientWidth;
      setColumns(Math.max(1, Math.floor((width + CARD_GAP) / (CARD_MIN_WIDTH + CARD_GAP))));
      // The true scroll position, not the remembered one: onScroll keeps an
      // older position while the same rows are showing.
      setViewport((previous) => {
        const next = { top: element.scrollTop, height: element.clientHeight };
        return sameRows(previous, next) ? previous : next;
      });
    });
    observer.observe(element);
    return () => observer.disconnect();
  }, []);

  useEffect(() => {
    const element = scrollRef.current;
    if (element) {
      element.scrollTop = 0;
      setViewport((previous) => ({ ...previous, top: 0 }));
    }
  }, [current, pageSize]);

  // -- what is inside a storage unit -------------------------------------
  //
  // One popover for the whole grid, anchored to whichever unit card the
  // player is looking at. Two ways in, as decided: HOVER previews (after a
  // short delay, so sweeping the mouse across a row of units does not fire a
  // request per card) and the card's contents button PINS -- pinned survives
  // the mouse leaving, scrolls, and closes on Escape, a click outside, or the
  // button again. The panel itself is a portal (see StorageUnitPopover): the
  // grid is an overflow container and would clip it.
  const [peek, setPeek] = useState<{ id: number; anchor: HTMLElement; pinned: boolean } | null>(
    null,
  );
  const hoverTimer = useRef<number | null>(null);
  const leaveTimer = useRef<number | null>(null);
  const clearPeekTimers = useCallback(() => {
    if (hoverTimer.current !== null) window.clearTimeout(hoverTimer.current);
    if (leaveTimer.current !== null) window.clearTimeout(leaveTimer.current);
    hoverTimer.current = null;
    leaveTimer.current = null;
  }, []);
  useEffect(() => clearPeekTimers, [clearPeekTimers]);

  const previewUnit = useCallback(
    (id: number, anchor: HTMLElement, delayMs: number) => {
      clearPeekTimers();
      hoverTimer.current = window.setTimeout(() => {
        hoverTimer.current = null;
        // A pinned popover is the player's; hovering another unit does not steal it.
        setPeek((previous) => (previous?.pinned ? previous : { id, anchor, pinned: false }));
      }, delayMs);
    },
    [clearPeekTimers],
  );
  const leaveUnit = useCallback(() => {
    clearPeekTimers();
    // A beat of grace, so the mouse can cross the gap from the card into the
    // panel without the panel vanishing under it.
    leaveTimer.current = window.setTimeout(() => {
      leaveTimer.current = null;
      setPeek((previous) => (previous && !previous.pinned ? null : previous));
    }, 160);
  }, [clearPeekTimers]);
  const holdPeek = useCallback(() => {
    if (leaveTimer.current !== null) window.clearTimeout(leaveTimer.current);
    leaveTimer.current = null;
  }, []);
  const pinUnit = useCallback(
    (id: number, anchor: HTMLElement) => {
      clearPeekTimers();
      setPeek((previous) =>
        previous?.pinned && previous.id === id ? null : { id, anchor, pinned: true },
      );
    },
    [clearPeekTimers],
  );
  const closePeek = useCallback(() => {
    clearPeekTimers();
    setPeek(null);
  }, [clearPeekTimers]);

  // A unit that left the grid (deleted, traded, filtered out) takes its
  // popover with it rather than leaving a panel describing nothing.
  useEffect(() => {
    if (peek && !items.some((item) => item.id === peek.id)) setPeek(null);
  }, [items, peek]);

  const onScroll = useCallback(() => {
    const element = scrollRef.current;
    if (element) {
      const next = { top: element.scrollTop, height: element.clientHeight };
      setViewport((previous) => (sameRows(previous, next) ? previous : next));
    }
    // The card under a hover preview just moved; the preview follows the
    // mouse, not the card, so it closes. A pinned panel stays where it was put.
    setPeek((previous) => (previous && !previous.pinned ? null : previous));
  }, []);

  const rows = Math.ceil(items.length / columns);
  const rowPitch = ROW_PITCH;
  const firstRow = Math.max(0, Math.floor(viewport.top / rowPitch) - OVERSCAN_ROWS);
  const lastRow = Math.min(rows, Math.ceil((viewport.top + viewport.height) / rowPitch) + OVERSCAN_ROWS);
  const visible = useMemo(
    () =>
      items.slice(firstRow * columns, lastRow * columns).map((item) => {
        const medal = ranks.get(item.id);
        return medal
          ? { ...item, floatRank: medal.rank, floatRankOf: medal.contenders, floatWorstRank: medal.worstRank ?? 0 }
          : item;
      }),
    [items, firstRow, lastRow, columns, ranks],
  );

  // Artwork only for what is on screen. This is the whole reason the grid can
  // hold a thousand items: nothing off-screen has been resolved, decoded or
  // even asked for.
  useEffect(() => {
    // The card knows what it draws, so it is the card that says which keys a
    // screenful costs -- item art AND one per applied sticker. Asking for the
    // item key alone is exactly how the stickers ended up blank.
    if (visible.length > 0) request(visible.flatMap(cardArtKeys));
  }, [visible, request]);

  // -- actions -----------------------------------------------------------
  const toggle = useCallback((id: number) => {
    setConfirming(null);
    setSelected((previous) => {
      const next = new Set(previous);
      if (!next.delete(id)) next.add(id);
      return next;
    });
  }, []);

  // -- right-drag selection (20 Oct 2026) --------------------------------
  //
  // Hold the right mouse button on the grid and drag: every card the box
  // touches joins the selection (what was already selected stays). The box
  // is worked out from the grid's own geometry -- columns, card width, row
  // pitch -- not from the cards in the DOM, because the grid is virtual and
  // most of the rows a long drag crosses are not rendered. Near the top or
  // bottom edge the list scrolls on its own, so one drag can cover pages of
  // rows. A right click without a drag does nothing.
  const spacerRef = useRef<HTMLDivElement | null>(null);
  const [marquee, setMarquee] = useState<{ x: number; y: number; width: number; height: number } | null>(null);
  const drag = useRef<{
    startX: number;
    startY: number;
    clientX: number;
    clientY: number;
    base: ReadonlySet<number>;
    active: boolean;
    span: string;
    frame: number;
  } | null>(null);

  const dragGeometry = useRef({ items, columns });
  dragGeometry.current = { items, columns };

  // Selects the items inside the box that is being drawn.
  const updateDrag = useCallback(() => {
    const state = drag.current;
    const spacer = spacerRef.current;
    if (!state || !spacer) return;
    const rect = spacer.getBoundingClientRect();
    const x = state.clientX - rect.left;
    const y = state.clientY - rect.top;
    if (!state.active) {
      if (Math.hypot(x - state.startX, y - state.startY) < 6) return;
      state.active = true;
      document.body.classList.add('inv-dragging');
    }
    const x0 = Math.max(0, Math.min(state.startX, x));
    const x1 = Math.min(rect.width, Math.max(state.startX, x));
    const y0 = Math.max(0, Math.min(state.startY, y));
    const y1 = Math.min(rect.height, Math.max(state.startY, y));
    setMarquee({ x: x0, y: y0, width: Math.max(0, x1 - x0), height: Math.max(0, y1 - y0) });

    const { items: list, columns: cols } = dragGeometry.current;
    if (list.length === 0 || x1 <= x0 || y1 <= y0) return;
    const cardWidth = (rect.width - (cols - 1) * CARD_GAP) / cols;
    const colPitch = cardWidth + CARD_GAP;
    // Columns run right to left in Arabic: measure from the start edge.
    const rtl = getComputedStyle(spacer).direction === 'rtl';
    const s0 = rtl ? rect.width - x1 : x0;
    const s1 = rtl ? rect.width - x0 : x1;
    const firstCol = Math.max(0, Math.floor(s0 / colPitch) + (s0 % colPitch > cardWidth ? 1 : 0));
    const lastCol = Math.min(cols - 1, Math.floor(s1 / colPitch));
    const firstHit = Math.max(0, Math.floor(y0 / ROW_PITCH) + (y0 % ROW_PITCH > CARD_HEIGHT ? 1 : 0));
    const lastHit = Math.min(Math.ceil(list.length / cols) - 1, Math.floor(y1 / ROW_PITCH));
    const span = `${firstCol}:${lastCol}:${firstHit}:${lastHit}`;
    if (span === state.span) return;
    state.span = span;
    const next = new Set(state.base);
    for (let row = firstHit; row <= lastHit; row += 1) {
      for (let col = firstCol; col <= lastCol; col += 1) {
        const item = list[row * cols + col];
        if (item) next.add(item.id);
      }
    }
    setConfirming(null);
    setSelected(next);
  }, []);

  const endDrag = useCallback(() => {
    const state = drag.current;
    if (!state) return;
    cancelAnimationFrame(state.frame);
    drag.current = null;
    document.body.classList.remove('inv-dragging');
    setMarquee(null);
  }, []);
  useEffect(() => endDrag, [endDrag]);

  // Starts drawing a box over the items.
  const onGridPointerDown = useCallback(
    (event: ReactPointerEvent<HTMLDivElement>) => {
      if (event.button !== 2 || busy) return;
      const spacer = spacerRef.current;
      const scroller = scrollRef.current;
      if (!spacer || !scroller) return;
      const rect = spacer.getBoundingClientRect();
      // On the scrollbar, not the grid.
      if (event.clientX > scroller.getBoundingClientRect().left + scroller.clientWidth) return;
      event.preventDefault();
      endDrag();
      const state = {
        startX: event.clientX - rect.left,
        startY: event.clientY - rect.top,
        clientX: event.clientX,
        clientY: event.clientY,
        base: selected,
        active: false,
        span: '',
        frame: 0,
      };
      drag.current = state;

      // Edge scrolling: faster the closer the pointer is to the edge.
      const EDGE = 56;
      const tick = () => {
        const current = drag.current;
        const element = scrollRef.current;
        if (!current || !element) return;
        if (current.active) {
          const box = element.getBoundingClientRect();
          let step = 0;
          if (current.clientY < box.top + EDGE) step = -Math.ceil(((box.top + EDGE - current.clientY) / EDGE) * 18);
          else if (current.clientY > box.bottom - EDGE) step = Math.ceil(((current.clientY - (box.bottom - EDGE)) / EDGE) * 18);
          if (step !== 0) {
            element.scrollTop += step;
            updateDrag();
          }
        }
        current.frame = requestAnimationFrame(tick);
      };
      state.frame = requestAnimationFrame(tick);

      const onMove = (move: PointerEvent) => {
        const current = drag.current;
        if (!current) return;
        current.clientX = move.clientX;
        current.clientY = move.clientY;
        updateDrag();
      };
      const onUp = (up: PointerEvent) => {
        if (up.button !== 2 && (up.buttons & 2) !== 0) return;
        window.removeEventListener('pointermove', onMove);
        window.removeEventListener('pointerup', onUp);
        window.removeEventListener('blur', onBlur);
        endDrag();
      };
      const onBlur = () => {
        window.removeEventListener('pointermove', onMove);
        window.removeEventListener('pointerup', onUp);
        window.removeEventListener('blur', onBlur);
        endDrag();
      };
      window.addEventListener('pointermove', onMove);
      window.addEventListener('pointerup', onUp);
      window.addEventListener('blur', onBlur);
    },
    [busy, selected, endDrag, updateDrag],
  );

  const act = useCallback(
    (run: () => Promise<{ message: string }>) => {
      setBusy(true);
      setNotice(null);
      run()
        .then((result) => {
          setNotice(result.message);
          setSelected(new Set());
          setConfirming(null);
          refresh();
        })
        .catch((reason: unknown) => {
          setNotice(reason instanceof Error ? reason.message : String(reason));
        })
        .finally(() => setBusy(false));
    },
    [refresh],
  );

  // A quick open finished: the haul goes in its card, the
  // toolbar gets the one-line summary, and the grid re-reads. Listened for
  // HERE rather than in the row, so closing the row mid-run does not lose
  // the card. The event carries the whole result, so no second trip.
  useBridgeEvent(
    'inventory.quick-open.finished',
    useCallback(
      (payload: unknown) => {
        const result = payload as QuickOpenResult | undefined;
        if (!result || typeof result.message !== 'string') return;
        if (result.finishedAt) writeQuickOpenSeen(result.finishedAt);
        const wasShowing = liveShownRef.current;
        setLiveLeaving(wasShowing);
        setResultsContinued(wasShowing !== null);
        if (wasShowing) window.setTimeout(() => setLiveLeaving(null), LIVE_FADE_MS);
        setLiveOpen(null);
        setLiveHidden(false);
        setQuickOpened(result);
        setNotice(result.message);
        setConfirming(null);
        refresh();
      },
      [refresh],
    ),
  );
  // A quick open's progress: the live screen's board and running totals.
  useBridgeEvent(
    'inventory.quick-open.progress',
    useCallback((payload: unknown) => {
      const progress = payload as QuickOpenProgress | undefined;
      if (!progress || typeof progress.total !== 'number') return;
      setLiveOpen(progress);
    }, []),
  );
  // An auto trade-up finished: its outputs in the card, the grid re-read.
  useBridgeEvent(
    'tradeup.finished',
    useCallback(
      (payload: unknown) => {
        const result = payload as TradeUpAutoResult | undefined;
        if (!result || typeof result.message !== 'string') return;
        setTradeUpResult({ kind: 'auto', result });
        setNotice(result.message);
        refresh();
      },
      [refresh],
    ),
  );
  // ...and a run that finished while this page was not open: shown once.
  useEffect(() => {
    if (status !== 'ready') return;
    let cancelled = false;
    bridge
      .invoke('inventory/quick-open', { status: true })
      .then((result) => {
        if (cancelled) return;
        const last = result.last;
        if (last && last.finishedAt && last.finishedAt > readQuickOpenSeen()) {
          writeQuickOpenSeen(last.finishedAt);
          setQuickOpened(last);
        }
      })
      .catch(() => {
        /* an older launcher */
      });
    return () => {
      cancelled = true;
    };
  }, [status]);

  // Locking is a toggle on ONE card, not a page-level action, so it does not go
  // through `act`. Pushing a notice into the bar, dropping the selection and
  // flipping the page-wide `busy` all resize the header above the grid, and the
  // whole page visibly jumps under the cursor every time a padlock is pressed.
  // The card itself says what happened; only a failure is worth a line of text.
  const lock = useCallback(
    (itemId: number) => {
      setLocking((previous) => new Set(previous).add(itemId));
      bridge
        .invoke('inventory/lock', { itemId })
        .catch((reason: unknown) => {
          setNotice(reason instanceof Error ? reason.message : String(reason));
        })
        .finally(() => {
          setLocking((previous) => {
            const next = new Set(previous);
            next.delete(itemId);
            return next;
          });
          refresh();
        });
    },
    [refresh],
  );

  // 18 Oct 2026: the padlock for the whole selection, one launcher persist.
  // Keeps the selection (unlike `act`), so it can be stored or sold next.
  const lockSelection = useCallback(
    (itemIds: number[], locked: boolean) => {
      setBusy(true);
      bridge
        .invoke('inventory/lock-many', { itemIds, locked })
        .then((result) => setNotice(result.message))
        .catch((reason: unknown) => setNotice(reason instanceof Error ? reason.message : String(reason)))
        .finally(() => {
          setBusy(false);
          refresh();
        });
    },
    [refresh],
  );

  // The not-for-trade toggle, per card, like the padlock: the card says what
  // happened and only a refusal is worth a line. The whole set is sent back
  // (the host replaces it), so a stale id in it costs nothing.
  const toggleNoOffers = useCallback(
    (dbItemId: number) => {
      if (dbItemId <= 0) {
        setNotice(t('itm.inv.notInDb'));
        return;
      }
      if (!noOffersRead.current) return;
      const next = new Set(noOffers);
      if (!next.delete(dbItemId)) next.add(dbItemId);
      setNoOffers(next);
      bridge
        .invoke('trade/no-offers-set', { itemIds: [...next] })
        .catch((reason: unknown) => {
          setNotice(reason instanceof Error ? reason.message : String(reason));
        })
        .finally(readNoOffers);
    },
    [noOffers, readNoOffers, t],
  );

  if (status !== 'ready') {
    return (
      <Panel title={t('nav.inventory')}>
        <div className="empty-state">
          <p className="overline empty-state__title">{t('itm.common.notConnected')}</p>
          <p className="empty-state__detail">{t('itm.inv.notConnectedDetail')}</p>
        </div>
      </Panel>
    );
  }

  if (inventory !== null && !inventory.signedIn) {
    return (
      <Panel title={t('nav.inventory')}>
        <div className="empty-state">
          <p className="overline empty-state__title">{t('itm.common.notSignedIn')}</p>
          <p className="empty-state__detail">{t('itm.inv.notSignedInDetail')}</p>
        </div>
      </Panel>
    );
  }

  return (
    <div className="inventory">
      <header className="inv-bar">
        <div className="inv-bar__row">
          <input
            className="field inv-bar__search"
            type="text"
            value={filter}
            placeholder={t('itm.inv.search')}
            spellCheck={false}
            autoComplete="off"
            onChange={(event) => setFilter(event.target.value)}
          />
          <SortControl value={sort} fields={SORT_FIELDS} onChange={setSort} />
          <Select
            className="inv-bar__select inv-bar__select--page"
            value={String(pageSize)}
            options={pageSizeOptions}
            onChange={(next) => setPageSize(Number(next))}
            aria-label={t('itm.inv.perPageAria')}
          />
          <Select
            className="inv-bar__select inv-bar__select--currency"
            value={storedCurrency}
            onChange={setCurrency}
            aria-label={t('itm.inv.currency')}
            align="end"
            options={[
              // Empty is "follow my system", the same real state the header
              // pill and the Settings panel offer.
              { value: '', label: t('itm.inv.auto').replace('{currency}', currency) },
              ...(currencies.length > 0
                ? currencies
                : [{ code: 'USD', name: 'US Dollar', symbol: '$' }]
              ).map((option) => ({
                value: option.code,
                label: option.code,
                hint: option.name !== option.code ? option.name : undefined,
              })),
            ]}
          />
        </div>

        {/* 16 Dec 2026: the filters are one row of pills, always in view,
            each opening its own small pop-out -- no fold-down panel. */}
        <div className="inv-bar__row inv-bar__row--filters">
          <InventoryFilterBar
            filters={filters}
            onChange={setFilters}
            items={everything}
            currency={currency}
            symbol={currencies.find((option) => option.code === currency)?.symbol ?? ''}
            working={filtering}
            equippedOnly={equippedOnly}
            onEquippedOnly={setEquippedOnly}
          />
        </div>

        {/* Counts on the left, the inventory-wide tools on the right. Anything
            that acts on the selection lives in the selection bar under it,
            which only appears while something is selected. */}
        <div className="inv-bar__row inv-bar__row--tools">
          <span className="inv-bar__summary">
            <span className="inv-bar__count">
              {inventory && inventory.ownedTotal !== all.length
                ? t('itm.inv.countOf')
                    .replace('{n}', String(all.length))
                    .replace('{total}', String(inventory.ownedTotal))
                : t('itm.inv.count').replace('{n}', String(all.length))}
              {/* Said plainly rather than hidden: the total is real but partial
                  while lookups are still landing, and it climbs as they settle. */}
              {(inventory?.pendingPrices ?? 0) > 0 && (
                <span className="inv-bar__pending">
                  {' '}
                  {t('itm.inv.stillPricing').replace('{n}', String(inventory?.pendingPrices ?? 0))}
                </span>
              )}
            </span>
            <span className="inv-bar__total">
              {t('itm.inv.total')} <strong>{inventory?.total ?? '…'}</strong>
            </span>
          </span>
          <span className="inv-bar__hint" title={t('itm.sel.dragHint')}>
            <Icon name="mouse" />
            {t('itm.sel.dragHint')}
          </span>
          <div className="inv-bar__actions">
            {liveOpen && liveHidden && (
              <Button onClick={() => setLiveHidden(false)}>{t('itm.qo.live.show')}</Button>
            )}
            {/* Trade-up contracts (8 Oct 2026): the in-game contract from
                here, with an outcome preview, plus the auto trade-up. */}
            <Button disabled={busy} onClick={() => setTradingUp(true)}>
              {t('tu.button')}
            </Button>
            {/* Quick sell in bulk (8 Nov 2026), picked by filter. */}
            <Button disabled={busy} onClick={() => setSellingByFilter(true)}>
              {t('itm.qsb.button')}
            </Button>
            {/* Every player (admin only 5 to 10 Oct 2026): opens every case
                through the host without the game. */}
            <Button
              disabled={busy}
              onClick={() => setConfirming(confirming === 'open' ? null : 'open')}
            >
              {t('itm.qo.button')}
            </Button>
            {/* The one clear (9 Oct 2026): a dialog that picks what goes by
                type, rarity, float, price, collection and name, with a live
                count and an armed press. Replaces Clear and Clear under.
                Last in the row since 29 Nov 2026, after the everyday buttons. */}
            <Button variant="danger" disabled={busy} onClick={() => setClearing(true)}>
              {t('itm.clr.button')}
            </Button>
          </div>
        </div>

        {selected.size > 0 && (
          <div className="inv-selbar" role="toolbar" aria-label={t('itm.sel.countN').replace('{n}', String(selected.size))}>
            <div className="inv-selbar__group inv-selbar__group--count">
              <span className="inv-selbar__count">
                {t('itm.sel.countN').replace('{n}', selected.size.toLocaleString())}
              </span>
              <Button disabled={busy} onClick={() => setSelected(new Set())}>
                {t('itm.sel.deselect')}
              </Button>
            </div>

            {/* The padlock. */}
            <div className="inv-selbar__group">
              {selectedEntries.some((item) => !item.locked) && (
                <Button
                  disabled={busy}
                  onClick={() =>
                    lockSelection(selectedEntries.filter((item) => !item.locked).map((item) => item.id), true)
                  }
                >
                  {t('itm.sel.lockN').replace('{n}', String(selectedEntries.filter((item) => !item.locked).length))}
                </Button>
              )}
              {selectedEntries.some((item) => item.locked) && (
                <Button
                  disabled={busy}
                  onClick={() =>
                    lockSelection(selectedEntries.filter((item) => item.locked).map((item) => item.id), false)
                  }
                >
                  {t('itm.sel.unlockN').replace('{n}', String(selectedEntries.filter((item) => item.locked).length))}
                </Button>
              )}
            </div>

            {/* Storage: the unit and the button as one control. */}
            {storable.length > 0 && storeTargets.length > 0 && storeTarget && (
              <div className="inv-selbar__group inv-selbar__group--store">
                <Select
                  className="inv-bar__select"
                  value={String(storeTarget.id)}
                  options={storeTargets.map((unit) => ({
                    value: String(unit.id),
                    label: `${unit.nameTag || t('trd.unit.name')} (${unit.storedCount})`,
                  }))}
                  onChange={(next) => setStoreUnit(Number(next))}
                  aria-label={t('itm.inv.storeIn')}
                />
                <Button
                  disabled={busy}
                  onClick={() =>
                    act(() =>
                      bridge.invoke('inventory/store', {
                        itemIds: storable.map((item) => item.id),
                        unitId: storeTarget.id,
                      }),
                    )
                  }
                >
                  {t('itm.inv.storeN').replace('{n}', String(storable.length))}
                </Button>
              </div>
            )}

            {/* Money: quick sell (10 Oct 2026) and the auction house. */}
            {(quickSellable.length > 0 || (single && single.name !== 'Storage Unit' && single.dbItemId > 0)) && (
              <div className="inv-selbar__group">
                {quickSellable.length > 0 && (
                  <Button
                    disabled={busy || equippedSelected.length > 0}
                    title={
                      equippedSelected[0]
                        ? t('qs.equipped').replace('{name}', equippedSelected[0].name)
                        : undefined
                    }
                    onClick={() => setQuickSelling(quickSellable)}
                  >
                    {t('qs.button').replace('{n}', String(quickSellable.length))}
                  </Button>
                )}
                {single && single.name !== 'Storage Unit' && single.dbItemId > 0 && (
                  <Button disabled={busy} onClick={() => setAuctioning(single)}>
                    {t('auc.list.button')}
                  </Button>
                )}
              </div>
            )}

            {/* Delete, on its own at the far end. */}
            <div className="inv-selbar__group inv-selbar__group--danger">
              <Button
                variant="danger"
                disabled={busy || equippedSelected.length > 0}
                title={
                  equippedSelected[0]
                    ? t('itm.inv.equippedCantDelete').replace('{name}', equippedSelected[0].name)
                    : undefined
                }
                onClick={() =>
                  confirming === 'delete'
                    ? act(() => bridge.invoke('inventory/delete', { itemIds: [...selected] }))
                    : setConfirming('delete')
                }
              >
                {confirming === 'delete'
                  ? t('itm.inv.confirmDelete')
                  : t('itm.inv.deleteSelected').replace('{n}', String(selected.size))}
              </Button>
            </div>
          </div>
        )}

        {confirming === 'open' && (
          <QuickOpenPanel
            busy={busy}
            onError={(message) => setNotice(message)}
            onClose={() => setConfirming(null)}
            currency={currency}
            symbol={currencies.find((option) => option.code === currency)?.symbol ?? ''}
          />
        )}

        {confirming === 'delete' && (
          <p className="notice notice--warning">{t('itm.inv.deleteWarning')}</p>
        )}
        {notice && <p className="notice">{notice}</p>}
        {error && <p className="notice notice--warning">{error}</p>}
      </header>

      <div
        className="inv-scroll"
        ref={scrollRef}
        onScroll={onScroll}
        onPointerDown={onGridPointerDown}
        // The right button belongs to the drag-select on this grid.
        onContextMenu={(event) => event.preventDefault()}
      >
        {items.length === 0 ? (
          <div className="empty-state inv-empty">
            <p className="overline empty-state__title">
              {loading && inventory === null
                ? t('common.loading')
                : (inventory?.ownedTotal ?? 0) === 0
                  ? t('itm.inv.empty')
                  : t('itm.inv.noMatches')}
            </p>
            <p className="empty-state__detail">
              {loading && inventory === null
                ? t('itm.inv.reading')
                : (inventory?.ownedTotal ?? 0) === 0
                  ? t('itm.inv.emptyDetail')
                  : t('itm.inv.noMatchesDetail')}
            </p>
            {inventory !== null && inventory.ownedTotal === 0 && onNavigate && (
              <div className="empty-state__actions">
                <Button onClick={() => onNavigate('shop')}>{t('empty.toShop')}</Button>
              </div>
            )}
          </div>
        ) : (
          // One spacer sized to the full list, with only the visible rows
          // inside it. The scrollbar is therefore the real one for a thousand
          // items while the DOM holds a screenful.
          <div className="inv-spacer" ref={spacerRef} style={{ height: `${rows * rowPitch - CARD_GAP}px` }}>
            {marquee && (
              <div
                className="inv-marquee"
                aria-hidden="true"
                style={{ left: marquee.x, top: marquee.y, width: marquee.width, height: marquee.height }}
              />
            )}
            <div
              className="inv-grid"
              style={{
                transform: `translateY(${firstRow * rowPitch}px)`,
                gridTemplateColumns: `repeat(${columns}, minmax(0, 1fr))`,
              }}
            >
              {visible.map((item) =>
                item.storedCount > 0 ? (
                  // A unit with something in it: the card in a hover/focus
                  // trigger. Focus-visible counts as hover (Tab onto the card
                  // opens the preview), so the popover is not mouse-only.
                  <div
                    key={item.id}
                    className="inv-unit"
                    data-unit={item.id}
                    onPointerEnter={(event) => previewUnit(item.id, event.currentTarget, 250)}
                    onPointerLeave={leaveUnit}
                    onFocus={(event) => {
                      if ((event.target as HTMLElement).matches(':focus-visible')) {
                        previewUnit(item.id, event.currentTarget, 0);
                      }
                    }}
                    onBlur={(event) => {
                      if (!event.currentTarget.contains(event.relatedTarget as Node | null)) {
                        leaveUnit();
                      }
                    }}
                  >
                    <ItemCard
                      item={{ ...item, noOffers: noOffers.has(item.dbItemId) }}
                      images={images}
                      selected={selected.has(item.id)}
                      busy={busy || locking.has(item.id)}
                      onToggle={() => toggle(item.id)}
                      onLock={() => lock(item.id)}
                      onNoOffers={noOffersUnsupported ? undefined : () => toggleNoOffers(item.dbItemId)}
                      onContents={() => {
                        const anchor = document.querySelector<HTMLElement>(
                          `.inv-unit[data-unit="${item.id}"]`,
                        );
                        if (anchor) pinUnit(item.id, anchor);
                      }}
                      contentsOpen={peek?.pinned === true && peek.id === item.id}
                    />
                  </div>
                ) : (
                  <ItemCard
                    key={item.id}
                    item={{ ...item, noOffers: noOffers.has(item.dbItemId) }}
                    images={images}
                    selected={selected.has(item.id)}
                    busy={busy || locking.has(item.id)}
                    onToggle={() => toggle(item.id)}
                    onLock={() => lock(item.id)}
                    onNoOffers={noOffersUnsupported ? undefined : () => toggleNoOffers(item.dbItemId)}
                    onInspect={canInspect(item) ? () => setInspecting(inspectTarget(item)) : undefined}
                  />
                ),
              )}
            </div>
          </div>
        )}
        {/* The pager sits at the END of the list, inside the scroll, since
            8 Oct 2026. As a fixed strip under the grid it took a row's
            worth of height on every screen, and at the smaller window
            sizes that left room for one row of cards. */}
        {pages > 1 && (
          <nav className="pager" aria-label={t('itm.inv.pagesAria')}>
            <Button className="pager__button" disabled={current === 0} onClick={() => setPage(current - 1)}>
              &lt; {t('itm.common.previous')}
            </Button>
            <span className="pager__label">
              {t('itm.inv.pageOf')
                .replace('{page}', String(current + 1))
                .replace('{pages}', String(pages))}
            </span>
            <Button
              className="pager__button"
              variant="primary"
              disabled={current + 1 >= pages}
              onClick={() => setPage(current + 1)}
            >
              {t('itm.common.next')} &gt;
            </Button>
          </nav>
        )}
      </div>

      {quickOpened && (
        <QuickOpenResults
          result={quickOpened}
          onClose={() => {
            setQuickOpened(null);
            setResultsContinued(false);
          }}
          inventoryItems={everything}
          onLock={lock}
          locking={locking}
          continued={resultsContinued}
          quiet
        />
      )}

      {/* After the results card, so that while the run's live screen fades
          out it is drawn over the card fading in. One element in one place,
          so the same screen carries on into its fade rather than remounting. */}
      {(liveLeaving || (liveOpen && !liveHidden && !quickOpened)) && (
        <QuickOpenLive
          progress={(liveLeaving ?? liveOpen) as QuickOpenProgress}
          onHide={() => setLiveHidden(true)}
          leaving={liveLeaving !== null}
        />
      )}

      {auctioning && (
        <AuctionListDialog
          item={auctioning}
          busy={busy}
          onListed={(message) => {
            setNotice(message);
            setSelected(new Set());
          }}
          onError={(message) => setNotice(message)}
          onClose={() => setAuctioning(null)}
        />
      )}

      {quickSelling && (
        <QuickSellDialog
          items={quickSelling}
          busy={busy}
          onSold={(message) => {
            setNotice(message);
            setSelected(new Set());
          }}
          onError={(message) => setNotice(message)}
          onClose={() => setQuickSelling(null)}
        />
      )}

      {clearing && (
        <ClearInventoryDialog
          items={everything}
          currency={currency}
          symbol={currencies.find((option) => option.code === currency)?.symbol ?? ''}
          busy={busy}
          onRun={(run) =>
            act(() =>
              run().then((result) => {
                setClearing(false);
                return result;
              }),
            )
          }
          onClose={() => setClearing(false)}
        />
      )}

      {sellingByFilter && (
        <ClearInventoryDialog
          mode="quicksell"
          items={everything}
          currency={currency}
          symbol={currencies.find((option) => option.code === currency)?.symbol ?? ''}
          busy={busy}
          onQuickSell={(picked) => {
            setSellingByFilter(false);
            setQuickSelling(picked);
          }}
          onClose={() => setSellingByFilter(false)}
        />
      )}

      {tradingUp && (
        <TradeUpPanel
          status={status}
          facetItems={everything}
          symbol={currencies.find((option) => option.code === currency)?.symbol ?? ''}
          onClose={() => setTradingUp(false)}
          onContractDone={(item, message, cost) => {
            setTradeUpResult({ kind: 'one', item, message, cost });
            setNotice(message);
            refresh();
          }}
          onError={(message) => setNotice(message)}
        />
      )}
      {tradeUpResult && tradeUpResult.kind === 'one' && (
        <TradeUpResultDialog
          item={tradeUpResult.item}
          cost={tradeUpResult.cost}
          entry={everything.find((entry) => entry.dbItemId > 0 && entry.dbItemId === tradeUpResult.item.id) ?? null}
          locking={locking.size > 0}
          onLock={lock}
          onClose={() => setTradeUpResult(null)}
        />
      )}
      {tradeUpResult && tradeUpResult.kind === 'auto' && (
        <QuickOpenResults
          result={{
            items: tradeUpResult.result.results ?? [],
            opened: tradeUpResult.result.opened ?? 0,
            failures: tradeUpResult.result.failures ?? [],
            total: tradeUpResult.result.total ?? null,
            message: tradeUpResult.result.message,
          }}
          eyebrow={t('tu.result.eyebrow')}
          title={t('tu.result.title').replace('{n}', String(tradeUpResult.result.opened ?? 0))}
          sectionTitle={t('tu.result.section')}
          onClose={() => setTradeUpResult(null)}
        />
      )}

      {inspecting && (
        <ItemPreview3D
          source={{ itemId: inspecting.id }}
          title={inspecting.title}
          subtitle={inspecting.subtitle}
          dbItemId={inspecting.dbItemId}
          detail={inspecting.detail}
          onClose={() => setInspecting(null)}
          onStudio={
            everything.some((item) => item.id === inspecting.id && canStudio(item))
              ? () => {
                  setStudio({ id: inspecting.id, title: inspecting.title, subtitle: inspecting.subtitle });
                  setInspecting(null);
                }
              : undefined
          }
        />
      )}

      {studio && (
        <StickerStudio
          itemId={studio.id}
          title={studio.title}
          subtitle={studio.subtitle}
          images={images}
          requestImages={request}
          onClose={() => setStudio(null)}
          onCrafted={(message) => {
            setNotice(message);
            refresh();
          }}
        />
      )}

      <StorageUnitPopover
        anchor={peek?.anchor ?? null}
        pinned={peek?.pinned ?? false}
        source={{ kind: 'live', unitId: peek?.id ?? 0 }}
        unitName={peek ? (items.find((item) => item.id === peek.id)?.nameTag || undefined) : undefined}
        images={images}
        requestImages={request}
        onClose={closePeek}
        onPointerEnter={holdPeek}
        onPointerLeave={leaveUnit}
        retrieving={retrieving}
        onRetrieve={(dbItemIds) => {
          if (!peek) return;
          setRetrieving(true);
          setNotice(null);
          bridge
            .invoke('inventory/retrieve', { unitId: peek.id, dbItemIds })
            .then((result) => {
              setNotice(result.message);
              refresh();
            })
            .catch((reason: unknown) => setNotice(reason instanceof Error ? reason.message : String(reason)))
            .finally(() => setRetrieving(false));
        }}
      />
    </div>
  );
}
