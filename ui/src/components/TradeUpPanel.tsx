// Trade-up contracts.

import { memo, useCallback, useEffect, useMemo, useRef, useState } from 'react';

import { Button } from './Button';
import { MoneyRead, unitsFormat } from './MoneyRead';
import { Select } from './Select';
import { ItemCard, cardArtKeys } from './ItemCard';
import type { CardItem } from './ItemCard';
import {
  InventoryFilterBar,
  readStoredFilters,
  storeFilters,
  useInventoryFilterMatches,
} from './InventoryFilterPanel';
import type { FacetItem, InventoryFilters } from './InventoryFilterPanel';
import { SortControl } from './SortControl';
import { readSortChoice, sortName, sortRows, storeSortChoice } from '../inventorySort';
import type { SortChoice, SortField, SortKeys } from '../inventorySort';
import { bridge } from '../bridge/bridge';
import { useBridgeEvent } from '../bridge/useBridge';
import { contractTypeSound, playGameSound, revealSound } from '../gameSounds';
import { useItemImages } from '../pages/inventoryImages';
import { rarityLabelKey } from '../pages/itemFilters';
import { useI18n } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import { typedUnitsOrNaN } from '../typedMoney';
import type {
  AppliedSticker,
  BridgeStatus,
  FloatNote,
  FloatRankEntry,
  QuickOpenItem,
  TradeUpAutoResult,
  TradeUpCandidate,
  TradeUpGrouping,
  TradeUpMode,
  TradeUpOutcome,
  TradeUpPreview,
  TradeUpReason,
} from '../bridge/types';
import './AfterMatch.css';
import './TradeUpPanel.css';

/**
 * A candidate or an outcome as the inventory's own card draws it (10 Oct 2026).
 *
 * 12 Oct 2026: a candidate also brings what the backpack card shows -- where
 * it is equipped, its pattern and blue-gem tier, stickers, StatTrak kills,
 * name tag, the launcher's "good float" mark -- and the page adds the float
 * medal, so a skin worth keeping looks like one before it goes in.
 */
function cardOf(
  item: {
    dbItemId?: number;
    artKey: string; name: string; rarity: string; statTrak: boolean; souvenir?: boolean;
    wear: string; floatValue: number; priceCents: number | null; price: string | null; collectionName: string;
    equipped?: ('T' | 'CT')[]; pattern?: number; patternTier?: number; patternLabel?: string; stickers?: AppliedSticker[];
    statTrakKills?: number; nameTag?: string; floatNote?: FloatNote;
  },
  medal?: FloatRankEntry,
): CardItem {
  return {
    equipped: item.equipped,
    pattern: item.pattern ?? null,
    patternTier: item.patternTier,
    patternLabel: item.patternLabel,
    statTrakKills: item.statTrak ? item.statTrakKills : undefined,
    nameTag: item.nameTag || undefined,
    // (floatNote -- the green "good float" mark -- left off the trade-up's
    // cards since 18 Oct 2026, with the rest of the keep guard.)
    floatRank: medal?.rank,
    floatRankOf: medal?.contenders,
    floatWorstRank: medal?.worstRank,
    dbItemId: item.dbItemId,
    artKey: item.artKey,
    name: item.name,
    rarity: item.rarity,
    statTrak: item.statTrak,
    souvenir: item.souvenir ?? false,
    isSkin: true,
    wear: item.wear || null,
    floatValue: item.floatValue,
    stickers: item.stickers ?? [],
    priceKnown: true,
    priceCents: item.priceCents,
    price: item.price,
    collection: item.collectionName,
  };
}

/**
 * Trade-up contracts from the launcher (8 Oct 2026).
 *
 * Two tabs in one card. CONTRACT is the in-game screen's job done here: pick
 * ten skins of one rarity (or five Coverts for the red contract), watch the
 * outcome table update as you pick -- every possible output, its chance,
 * the float it would land with, its price, and the expected value against
 * what goes in -- and run it. AUTO fills contracts for you from a whole
 * rarity, grouped the way you choose, and runs them one after another.
 *
 * The launcher decides what is legal and what can come out
 * (tradeup/eligible, tradeup/preview), from the same items_game.txt the
 * host rolls against; the host runs every contract (tradeup/run,
 * tradeup/auto). An auto run reports on `tradeup.progress` and finishes on
 * `tradeup.finished`, which the Inventory page listens for so the results
 * card appears even when this panel has been closed.
 */

const PAGE_SIZE = 48;
const REASON_KEYS: Record<Exclude<TradeUpReason, ''>, MessageKey> = {
  knife: 'tu.reason.knife',
  souvenir: 'tu.reason.souvenir',
  unknown: 'tu.reason.unknown',
  covert: 'tu.reason.covert',
  notCovert: 'tu.reason.notCovert',
  noCollection: 'tu.reason.noCollection',
  stored: 'tu.reason.stored',
  locked: 'tu.reason.locked',
  tradeLocked: 'tu.reason.tradeLocked',
  unbacked: 'tu.reason.unbacked',
  noOutcome: 'tu.reason.noOutcome',
};
const RARITY_VALUES: { value: number; label: string }[] = [
  { value: 1, label: 'Consumer' },
  { value: 2, label: 'Industrial' },
  { value: 3, label: 'Mil-Spec' },
  { value: 4, label: 'Restricted' },
  { value: 5, label: 'Classified' },
];

function rarityText(rarity: string, t: (key: MessageKey) => string): string {
  const key = rarityLabelKey(rarity);
  return key ? t(key) : rarity;
}

/** What a contract's inputs were worth, for the result card. */
export interface TradeUpCost {
  cents: number | null;
  text: string | null;
}

function pct(chance: number): string {
  const value = chance * 100;
  return value >= 10 ? value.toFixed(1) : value >= 1 ? value.toFixed(2) : value.toFixed(3);
}

/** The trade-up picker's own filters, kept apart from the inventory grid's. */
const TRADEUP_FILTERS_KEY = 'cs.tradeup.filters';
const NO_CANDIDATES: TradeUpCandidate[] = [];

/**
 * The picker's order (19 Oct 2026; 16 Dec 2026: what to sort by and which
 * way are two separate controls, with more to sort by). Cheapest first is
 * still where it starts -- cheap at the top is what a contract wants.
 */
const TRADEUP_SORT_FIELDS: readonly SortField[] = ['value', 'float', 'name', 'rarity', 'stickers', 'collection'];
const TRADEUP_SORT_KEY = 'cs.tradeup.sortBy';
const TRADEUP_OLD_SORT_KEY = 'cs.tradeup.sort';
const TRADEUP_SORT_DEFAULT: SortChoice = { by: 'value', dir: 'asc' };
const TRADEUP_SORT_DIRS: Partial<Record<SortField, 'asc' | 'desc'>> = { value: 'asc' };
function readTradeUpSort(): SortChoice {
  // The order picked before 16 Dec 2026 carries over.
  try {
    if (localStorage.getItem(TRADEUP_SORT_KEY) === null) {
      const old = localStorage.getItem(TRADEUP_OLD_SORT_KEY);
      const carried: Record<string, SortChoice> = {
        priceAsc: { by: 'value', dir: 'asc' },
        priceDesc: { by: 'value', dir: 'desc' },
        floatAsc: { by: 'float', dir: 'asc' },
        floatDesc: { by: 'float', dir: 'desc' },
        name: { by: 'name', dir: 'asc' },
      };
      if (old && carried[old]) return carried[old] as SortChoice;
    }
  } catch {
    /* storage blocked */
  }
  return readSortChoice(TRADEUP_SORT_KEY, TRADEUP_SORT_FIELDS, TRADEUP_SORT_DEFAULT);
}

function candidateSortKeys(item: TradeUpCandidate, index: number, count: number): SortKeys {
  return {
    id: item.id,
    name: sortName(item.name),
    recent: count - index,
    value: item.priceCents,
    float: Number.isFinite(item.floatValue) ? item.floatValue : null,
    rarity: item.rarityValue,
    stickers: item.stickers?.length ?? 0,
    collection: item.collectionName ?? '',
    kills: item.statTrak ? (item.statTrakKills ?? 0) : null,
  };
}

/** A name as both sides spell it: no StatTrak or Souvenir prefix, lower case. */
function bareName(name: string): string {
  return name
    .replace(/^StatTrak™\s*/i, '')
    .replace(/^Souvenir\s+/i, '')
    .trim()
    .toLowerCase();
}

export function TradeUpPanel({
  status,
  onClose,
  onContractDone,
  onError,
  facetItems,
  symbol = '',
}: {
  status: BridgeStatus;
  onClose: () => void;
  /** One contract from the composer finished: its output, for the results card. */
  /** `cost` is what the ten inputs were worth, when every one was priced. */
  onContractDone: (item: QuickOpenItem, message: string, cost: TradeUpCost) => void;
  onError: (message: string) => void;
  /**
   * 18 Oct 2026: the inventory's rows, for the filter panel's collection list
   * (the launcher's own collection names, which its matcher compares against).
   */
  facetItems?: readonly FacetItem[];
  /** The display currency's symbol, for the price range. */
  symbol?: string;
}) {
  const { t, currency: currencyCode } = useI18n();
  const [tab, setTab] = useState<'contract' | 'auto'>('contract');
  const [mode, setMode] = useState<TradeUpMode>('standard');
  const max = mode === 'red' ? 5 : 10;

  // ---- eligible items -------------------------------------------------------
  const [eligible, setEligible] = useState<{ mode: TradeUpMode; items: TradeUpCandidate[]; gameRunning: boolean } | null>(null);
  const [loadError, setLoadError] = useState<string | null>(null);
  const load = useCallback(() => {
    bridge
      .invoke('tradeup/eligible', { mode })
      .then((result) => {
        setEligible({ mode: result.mode, items: result.items, gameRunning: result.gameRunning });
        setLoadError(null);
      })
      .catch((reason: unknown) => setLoadError(reason instanceof Error ? reason.message : String(reason)));
  }, [mode]);
  useEffect(() => {
    if (status !== 'ready') return undefined;
    load();
    const stop = bridge.on('inventory.changed', load);
    return stop;
  }, [status, load]);

  // ---- float medals (12 Oct 2026) -------------------------------------------
  // The same host answer the backpack wears: which of these skins are the
  // No.1/2/3 lowest float of their kind on the host. Decoration, and a reason
  // to keep a skin -- the picker renders without it.
  const [ranks, setRanks] = useState<ReadonlyMap<number, FloatRankEntry>>(new Map());
  useEffect(() => {
    if (status !== 'ready') return undefined;
    let cancelled = false;
    const read = () => {
      bridge
        .invoke('inventory/float-ranks')
        .then((result) => {
          if (!cancelled) setRanks(new Map(result.ranks.map((entry) => [entry.id, entry])));
        })
        .catch(() => {
          /* decoration only */
        });
    };
    read();
    const stop = bridge.on('inventory.changed', read);
    return () => {
      cancelled = true;
      stop();
    };
  }, [status]);

  // (18 Oct 2026: the "worth keeping" guard -- equipped, good float, rare
  // pattern, float medal -- was taken out of the trade-up at the owner's
  // request. Fill cheapest and the auto run take any eligible skin; the
  // padlock is how to keep one out.)

  // ---- the picks ------------------------------------------------------------
  const [picked, setPicked] = useState<number[]>([]);
  useEffect(() => setPicked([]), [mode]);
  // The contract types as it fills, one line per input, as in game.
  const pickedCount = useRef(0);
  useEffect(() => {
    if (picked.length > pickedCount.current) playGameSound(contractTypeSound(picked.length));
    pickedCount.current = picked.length;
  }, [picked.length]);
  const byId = useMemo(() => new Map((eligible?.items ?? []).map((item) => [item.id, item])), [eligible]);
  // Picks that vanished (traded up, locked meanwhile) drop out silently.
  useEffect(() => {
    setPicked((current) => current.filter((id) => byId.has(id)));
  }, [byId]);
  const pickedItems = picked.map((id) => byId.get(id)).filter((item): item is TradeUpCandidate => item !== undefined);
  const first = pickedItems[0] ?? null;

  const [query, setQuery] = useState('');
  // 19 Oct 2026: how the picker orders what it shows (pickable cards still
  // lead whatever the order), remembered between visits.
  const [sortBy, setSortBy] = useState<SortChoice>(readTradeUpSort);
  useEffect(() => storeSortChoice(TRADEUP_SORT_KEY, sortBy), [sortBy]);
  const [rarityFilter, setRarityFilter] = useState('any');
  const [statTrakFilter, setStatTrakFilter] = useState<'any' | 'no' | 'yes'>('any');
  const [page, setPage] = useState(0);
  // 18 Oct 2026: the inventory's filter panel (float, price, collections) for
  // the picker -- the same launcher matcher, so "under £1 from these three
  // collections" means what it means on the Inventory page.
  const [filters, setFilters] = useState<InventoryFilters>(() => readStoredFilters(TRADEUP_FILTERS_KEY));
  useEffect(() => storeFilters(filters, TRADEUP_FILTERS_KEY), [filters]);
  const { matches: filterMatches, working: filtering } = useInventoryFilterMatches(
    filters,
    eligible?.items ?? NO_CANDIDATES,
    currencyCode,
  );
  useEffect(() => setPage(0), [filterMatches]);

  // A card is pickable when it is eligible AND matches the first pick's
  // rarity and StatTrak-ness: the contract's own rule, applied before the
  // click rather than as a refusal after it.
  const pickable = useCallback(
    (item: TradeUpCandidate) =>
      item.eligible && (first === null || (item.rarityValue === first.rarityValue && item.statTrak === first.statTrak)),
    [first],
  );
  const shownCandidates = useMemo(() => {
    const needle = query.trim().toLowerCase();
    const list = (eligible?.items ?? []).filter((item) => {
      if (filterMatches !== null && !filterMatches.has(item.id)) return false;
      if (rarityFilter !== 'any' && item.rarityValue !== Number(rarityFilter)) return false;
      if (statTrakFilter === 'no' && item.statTrak) return false;
      if (statTrakFilter === 'yes' && !item.statTrak) return false;
      if (
        needle &&
        !item.name.toLowerCase().includes(needle) &&
        !(item.collectionName ?? '').toLowerCase().includes(needle)
      ) {
        return false;
      }
      return true;
    });
    // Pickable first, then the chosen order. Unpriced and float-less cards
    // go last in either direction.
    return sortRows(
      list,
      sortBy,
      (item, index) => candidateSortKeys(item, index, list.length),
      (item) => (pickable(item) ? 0 : 1),
    );
  }, [eligible, query, rarityFilter, statTrakFilter, pickable, filterMatches, sortBy]);
  const pages = Math.max(1, Math.ceil(shownCandidates.length / PAGE_SIZE));
  const current = Math.min(page, pages - 1);
  const pageItems = shownCandidates.slice(current * PAGE_SIZE, current * PAGE_SIZE + PAGE_SIZE);

  const { images, request } = useItemImages();
  const artKeys = useMemo(() => {
    // cardArtKeys: the skin's own art AND one per applied sticker.
    const keys = pageItems.flatMap((item) => cardArtKeys(cardOf(item)));
    for (const item of pickedItems) keys.push(...cardArtKeys(cardOf(item)));
    return keys.filter((key) => key !== '');
    // pickedItems is derived from picked + byId; those are the real deps.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [pageItems, picked, byId]);
  useEffect(() => {
    if (artKeys.length > 0) request(artKeys);
  }, [artKeys, request]);

  const toggle = (item: TradeUpCandidate) => {
    setPicked((current) => {
      if (current.includes(item.id)) return current.filter((id) => id !== item.id);
      if (current.length >= max || !pickable(item)) return current;
      return [...current, item.id];
    });
  };
  // Fills the contract with the cheapest items that fit.
  const fillCheapest = (fromCollection: string | null) => {
    setPicked((current) => {
      const next = [...current];
      const firstPick = next.length > 0 ? (byId.get(next[0] as number) ?? null) : null;
      const pool = (eligible?.items ?? [])
        .filter(
          (item) =>
            item.eligible &&
            !next.includes(item.id) &&
            !item.noOutcome &&
            (filterMatches === null || filterMatches.has(item.id)) &&
            (fromCollection === null || item.collection === fromCollection) &&
            (firstPick === null || (item.rarityValue === firstPick.rarityValue && item.statTrak === firstPick.statTrak)) &&
            (firstPick !== null || rarityFilter === 'any' || item.rarityValue === Number(rarityFilter)) &&
            (firstPick !== null || statTrakFilter === 'any' || item.statTrak === (statTrakFilter === 'yes')),
        )
        .sort((a, b) => (a.priceCents ?? Number.MAX_SAFE_INTEGER) - (b.priceCents ?? Number.MAX_SAFE_INTEGER));
      // (18 Oct 2026: the filter panel narrows the pool too.)
      // With nothing picked yet, the cheapest pool has to be ONE rarity and
      // one StatTrak-ness: take the first candidate's.
      let anchor = firstPick;
      for (const item of pool) {
        if (next.length >= max) break;
        if (anchor === null) anchor = item;
        if (item.rarityValue !== anchor.rarityValue || item.statTrak !== anchor.statTrak) continue;
        next.push(item.id);
      }
      return next;
    });
  };

  // ---- the preview ----------------------------------------------------------
  const [preview, setPreview] = useState<TradeUpPreview | null>(null);
  useEffect(() => {
    if (picked.length !== max) {
      setPreview(null);
      return undefined;
    }
    let cancelled = false;
    const timer = window.setTimeout(() => {
      bridge
        .invoke('tradeup/preview', { itemIds: picked })
        .then((result) => {
          if (!cancelled) setPreview(result);
        })
        .catch((reason: unknown) => {
          if (!cancelled) setPreview({ valid: false, problem: reason instanceof Error ? reason.message : String(reason), red: mode === 'red', count: picked.length, inputRarity: '', outputRarity: '', statTrak: false, averageWear: 0, inputsCents: null, inputs: null, collections: [], outcomes: [], unnamedChance: 0, expectedCents: null, expected: null });
        });
    }, 200);
    return () => {
      cancelled = true;
      window.clearTimeout(timer);
    };
  }, [picked, max, mode]);
  const outcomeArtKeys = useMemo(() => (preview?.outcomes ?? []).map((o) => o.artKey).filter((k) => k !== ''), [preview]);
  useEffect(() => {
    if (outcomeArtKeys.length > 0) request(outcomeArtKeys);
  }, [outcomeArtKeys, request]);

  // ---- running one contract -------------------------------------------------
  //
  // 18 Oct 2026, the roll: a white box jumps between the outcome cards while
  // the host runs the contract and lands on the card that came out. The roll
  // itself lives in OutcomeRoll (below), so each hop redraws that row and
  // nothing else; this only starts it, hands it the winner, and opens the
  // result when it has landed. The outcomes on screen are frozen for the roll
  // (the inputs leave the inventory the moment the host answers, which would
  // otherwise empty the preview under the animation).
  const [armed, setArmed] = useState(false);
  const [running, setRunning] = useState(false);
  const [frozen, setFrozen] = useState<TradeUpPreview | null>(null);
  const [landOn, setLandOn] = useState<number | null>(null);
  const resultRef = useRef<{ item: QuickOpenItem; message: string } | null>(null);
  const costRef = useRef<TradeUpCost>({ cents: null, text: null });
  useEffect(() => setArmed(false), [picked]);
  const shownPreview = frozen ?? preview;
  const finish = useCallback(() => {
    const result = resultRef.current;
    resultRef.current = null;
    setPicked([]);
    setFrozen(null);
    setLandOn(null);
    setRunning(false);
    setArmed(false);
    if (result) onContractDone(result.item, result.message, costRef.current);
  }, [onContractDone]);
  // Signs the contract.
  const run = () => {
    const outcomes = !preview || preview.red ? [] : preview.outcomes;
    playGameSound('contract-seal');
    costRef.current = { cents: preview?.inputsCents ?? null, text: preview?.inputs ?? null };
    setRunning(true);
    setFrozen(preview);
    setLandOn(null);
    resultRef.current = null;
    bridge
      .invoke('tradeup/run', { itemIds: picked })
      .then((result) => {
        resultRef.current = result;
        const wanted = bareName(result.item.name);
        const target = outcomes.findIndex((o) => bareName(o.name) === wanted);
        if (target >= 0) {
          setLandOn(target); // OutcomeRoll lands, then calls finish
        } else {
          finish();
        }
      })
      .catch((reason: unknown) => {
        resultRef.current = null;
        setFrozen(null);
        setLandOn(null);
        setRunning(false);
        setArmed(false);
        onError(reason instanceof Error ? reason.message : String(reason));
      });
  };

  // ---- auto -----------------------------------------------------------------
  const [autoRarity, setAutoRarity] = useState('1');
  const [autoStatTrak, setAutoStatTrak] = useState<'no' | 'yes' | 'both'>('no');
  const [grouping, setGrouping] = useState<TradeUpGrouping>('price');
  const [under, setUnder] = useState('');
  const [plan, setPlan] = useState<TradeUpAutoResult | null>(null);
  const [planError, setPlanError] = useState<string | null>(null);
  // Always true since 18 Oct 2026: the auto run no longer leaves out
  // equipped skins and good floats (the padlock keeps a skin out).
  const includeKept = true;
  const [autoArmed, setAutoArmed] = useState(false);
  const [autoRunning, setAutoRunning] = useState(false);
  const [progress, setProgress] = useState<{ done: number; total: number } | null>(null);
  const [generation, setGeneration] = useState(0);
  const underValue = typedUnitsOrNaN(under, symbol, currencyCode) ?? 0;
  const underValid = under.trim() === '' || (Number.isFinite(underValue) && underValue > 0);

  useEffect(() => {
    bridge
      .invoke('tradeup/auto', { status: true })
      .then((result) => {
        if (result.running) setAutoRunning(true);
      })
      .catch(() => {
        /* older launcher */
      });
  }, []);
  useEffect(() => {
    if (tab !== 'auto' || autoRunning || !underValid) return undefined;
    setAutoArmed(false);
    let cancelled = false;
    const timer = window.setTimeout(() => {
      bridge
        .invoke('tradeup/auto', {
          mode,
          rarity: Number(autoRarity),
          statTrak: autoStatTrak,
          grouping,
          max: under.trim() === '' ? 0 : underValue,
          currency: currencyCode,
          includeKept,
          dryRun: true,
        })
        .then((result) => {
          if (cancelled) return;
          setPlan(result);
          setPlanError(null);
          if (result.running) setAutoRunning(true);
        })
        .catch((reason: unknown) => {
          if (cancelled) return;
          setPlan(null);
          setPlanError(reason instanceof Error ? reason.message : String(reason));
        });
    }, 250);
    return () => {
      cancelled = true;
      window.clearTimeout(timer);
    };
  }, [tab, mode, autoRarity, autoStatTrak, grouping, under, underValue, underValid, currencyCode, includeKept, autoRunning, generation]);

  useBridgeEvent(
    'tradeup.progress',
    useCallback((payload: unknown) => {
      const p = payload as { done?: number; total?: number } | undefined;
      if (!p || typeof p.total !== 'number') return;
      setAutoRunning(true);
      setProgress({ done: p.done ?? 0, total: p.total });
    }, []),
  );
  useBridgeEvent(
    'tradeup.finished',
    useCallback(() => {
      setAutoRunning(false);
      setProgress(null);
      setGeneration((n) => n + 1);
    }, []),
  );
  // Starts signing contracts one after the other.
  const startAuto = () => {
    bridge
      .invoke('tradeup/auto', {
        mode,
        rarity: Number(autoRarity),
        statTrak: autoStatTrak,
        grouping,
        max: under.trim() === '' ? 0 : underValue,
        currency: currencyCode,
        includeKept,
        dryRun: false,
      })
      .then((result) => {
        if (result.started) {
          setAutoRunning(true);
          setProgress({ done: 0, total: result.contracts });
        }
      })
      .catch((reason: unknown) => {
        setAutoArmed(false);
        onError(reason instanceof Error ? reason.message : String(reason));
      });
  };

  useEffect(() => {
    const onKey = (event: KeyboardEvent) => {
      if (event.key === 'Escape' && !running) onClose();
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, [onClose, running]);

  // ---- render ---------------------------------------------------------------
  const modeOptions = [
    { value: 'standard', label: t('tu.mode.standard') },
    { value: 'red', label: t('tu.mode.red') },
  ];
  const rarityOptions = [{ value: 'any', label: t('tu.filter.any') }, ...RARITY_VALUES.map((r) => ({ value: String(r.value), label: rarityText(r.label, t) }))];
  const statTrakOptions = [
    { value: 'any', label: t('tu.st.any') },
    { value: 'no', label: t('tu.st.no') },
    { value: 'yes', label: t('tu.st.yes') },
  ];
  const autoRarityOptions = RARITY_VALUES.map((r) => ({ value: String(r.value), label: rarityText(r.label, t) }));
  const autoStatTrakOptions = [
    { value: 'no', label: t('tu.st.no') },
    { value: 'yes', label: t('tu.st.yes') },
    { value: 'both', label: t('tu.st.any') },
  ];
  const groupingOptions = [
    { value: 'price', label: t('tu.group.price') },
    { value: 'collection', label: t('tu.group.collection') },
    { value: 'float', label: t('tu.group.float') },
    { value: 'order', label: t('tu.group.order') },
  ];
  const gameRunning = eligible?.gameRunning ?? false;

  const reasonFor = (item: TradeUpCandidate): string | null => {
    if (!item.eligible) return item.reason ? t(REASON_KEYS[item.reason]) : null;
    if (first !== null && (item.rarityValue !== first.rarityValue || item.statTrak !== first.statTrak)) {
      // Not this contract's rarity / StatTrak-ness: say which, briefly.
      return first.rarityValue !== item.rarityValue
        ? `${rarityText(item.rarity, t)} ≠ ${rarityText(first.rarity, t)}`
        : 'StatTrak™';
    }
    return null;
  };

  const skippedParts: string[] = [];
  if (plan?.skippedNoOutcome) skippedParts.push(t('tu.auto.skippedNoOutcome').replace('{n}', String(plan.skippedNoOutcome)));
  if (plan?.skippedUnpriced) skippedParts.push(t('tu.auto.skippedUnpriced').replace('{n}', String(plan.skippedUnpriced)));
  if (plan?.skippedOverLimit) skippedParts.push(t('tu.auto.skippedOverLimit').replace('{n}', String(plan.skippedOverLimit)));

  return (
    <div className="dialog-overlay" role="dialog" aria-modal="true" aria-labelledby="tradeup-title">
      <div className="dialog tradeup" data-game-sound="contract">
        <header className="tradeup__head">
          <div>
            <p className="overline aftermatch__eyebrow">{t('tu.result.eyebrow')}</p>
            <h2 id="tradeup-title" className="tradeup__title">{t('tu.title')}</h2>
          </div>
          <nav className="tabs tradeup__tabs" aria-label={t('tu.title')}>
            {(['contract', 'auto'] as const).map((id) => (
              <button
                key={id}
                type="button"
                className={`tab${tab === id ? ' tab--current' : ''}`}
                aria-current={tab === id ? 'page' : undefined}
                onClick={() => setTab(id)}
              >
                {id === 'contract' ? t('tu.tab.contract') : t('tu.tab.auto')}
                {id === 'auto' && autoRunning && tab !== 'auto' && <span className="tab__dot" />}
              </button>
            ))}
          </nav>
          <Button onClick={onClose} disabled={running}>{t('am.close')}</Button>
        </header>

        {gameRunning && <p className="notice notice--warning tradeup__notice">{t('tu.gameRunning')}</p>}
        {loadError && <p className="notice notice--warning tradeup__notice">{loadError}</p>}

        {tab === 'contract' && (
          <div className="tradeup__body">
            {/* The outcomes first (10 Oct 2026): what the contract can give,
                as a row of the inventory's cards with the chance on each,
                and the button that runs it. The picker is under it. */}
            <section className="tradeup__top">
              <div className="tradeup__top-head">
                <p className="overline aftermatch__section-title">{t('tu.preview.title')}</p>
                {shownPreview !== null && shownPreview.valid && (frozen !== null || picked.length === max) && (
                  <p className="row__meta tradeup__figures">
                    {shownPreview.inputs && <span>{t('tu.preview.inputs').replace('{value}', shownPreview.inputs)}</span>}
                    {shownPreview.expected && <span>{t('tu.preview.expected').replace('{value}', shownPreview.expected)}</span>}
                    <span>{t('tu.preview.avgWear').replace('{value}', shownPreview.averageWear.toFixed(4))}</span>
                  </p>
                )}
                <div className="tradeup__actions">
                  <Button
                    variant="primary"
                    disabled={running || gameRunning || picked.length !== max || !preview || !preview.valid}
                    onClick={() => {
                      if (!armed) {
                        setArmed(true);
                        return;
                      }
                      run();
                    }}
                  >
                    {running ? t('tu.roll.rolling') : armed ? t('tu.runConfirm').replace('{n}', String(max)) : t('tu.run')}
                  </Button>
                </div>
              </div>
              {frozen === null && picked.length < max ? (
                <p className="row__meta tradeup__top-hint">{t('tu.preview.pick').replace('{n}', String(max))}</p>
              ) : shownPreview === null ? (
                <p className="row__meta tradeup__top-hint">{t('common.loading')}</p>
              ) : !shownPreview.valid ? (
                <p className="notice notice--warning">{shownPreview.problem}</p>
              ) : shownPreview.red ? (
                <>
                  <p className="row__meta tradeup__top-hint">{t('tu.preview.red')}</p>
                  <ul className="tradeup__collections-row">
                    {shownPreview.collections.map((c) => (
                      <li key={c.key} className="tradeup__outcome">
                        <span className="tradeup__outcome-name rarity-text--gold">{c.name}</span>
                        <span className="tradeup__outcome-chance">{c.chance !== null ? `${pct(c.chance)}%` : ''}</span>
                      </li>
                    ))}
                  </ul>
                </>
              ) : (
                <>
                  <OutcomeRoll
                    outcomes={shownPreview.outcomes}
                    images={images}
                    rolling={running}
                    landOn={landOn}
                    onLanded={finish}
                  />
                  {shownPreview.unnamedChance > 0.0005 && (
                    <p className="row__meta tradeup__top-hint">{t('tu.preview.unnamed').replace('{pct}', pct(shownPreview.unnamedChance))}</p>
                  )}
                </>
              )}
            </section>
            {/* 19 Oct 2026: finding a skin gets its own row -- the search
                (name or collection), the order and the filter panel --
                instead of a narrow box squeezed between the buttons. */}
            <div className="tradeup__find">
              <span className="tradeup__search-wrap">
                <span className="tradeup__search-icon" aria-hidden="true">⌕</span>
                <input
                  className="field tradeup__search"
                  type="search"
                  value={query}
                  placeholder={t('tu.searchHint')}
                  aria-label={t('tu.search')}
                  spellCheck={false}
                  autoComplete="off"
                  onChange={(event) => { setQuery(event.target.value); setPage(0); }}
                  onKeyDown={(event) => {
                    if (event.key === 'Escape' && query) {
                      event.stopPropagation();
                      setQuery('');
                      setPage(0);
                    }
                  }}
                />
                {query && (
                  <button
                    type="button"
                    className="tradeup__search-clear"
                    aria-label={t('tu.searchClear')}
                    onClick={() => { setQuery(''); setPage(0); }}
                  >
                    ×
                  </button>
                )}
              </span>
              <SortControl
                value={sortBy}
                fields={TRADEUP_SORT_FIELDS}
                defaults={TRADEUP_SORT_DIRS}
                onChange={(next) => { setSortBy(next); setPage(0); }}
              />
              <span className="row__meta tradeup__shown">
                {t('tu.shownN').replace('{n}', shownCandidates.length.toLocaleString())}
              </span>
            </div>
            {/* 16 Dec 2026: float, price and collection as pills, always in view. */}
            <InventoryFilterBar
              filters={filters}
              onChange={setFilters}
              items={facetItems ?? []}
              currency={currencyCode}
              symbol={symbol}
              working={filtering}
              sections={{ types: false, rarities: false, locked: false }}
            />
            <div className="tradeup__bar">
              <Select className="tradeup__mode" value={mode} options={modeOptions} onChange={(next) => setMode(next as TradeUpMode)} disabled={running} aria-label={t('tu.title')} />
              {mode === 'standard' && (
                <Select value={rarityFilter} options={rarityOptions} onChange={(next) => { setRarityFilter(next); setPage(0); }} aria-label={t('tu.filter.rarity')} />
              )}
              <Select value={statTrakFilter} options={statTrakOptions} onChange={(next) => { setStatTrakFilter(next as 'any' | 'no' | 'yes'); setPage(0); }} aria-label="StatTrak™" />
              <span className="tradeup__picked row__meta">{t('tu.picked').replace('{n}', String(picked.length)).replace('{max}', String(max))}</span>
              <Button disabled={running || picked.length >= max} onClick={() => fillCheapest(null)}>{t('tu.fillCheapest')}</Button>
              {first && picked.length < max && (
                <Button disabled={running} onClick={() => fillCheapest(first.collection)}>{t('tu.fillCollection')}</Button>
              )}
              <Button disabled={running || picked.length === 0} onClick={() => setPicked([])}>{t('tu.clear')}</Button>
            </div>

            <section className="tradeup__pool">
              {pageItems.length === 0 ? (
                <p className="row__meta tradeup__empty">{t('itm.inv.noMatches')}</p>
              ) : (
                <ul className="tradeup__grid">
                  {pageItems.map((item) => {
                    const isPicked = picked.includes(item.id);
                    const can = pickable(item);
                    const reason = reasonFor(item);
                    const off = !can && !isPicked;
                    return (
                      <li
                        key={item.id}
                        className={`tradeup__slot${off ? ' tradeup__slot--off' : ''}`}
                        title={reason ?? undefined}
                      >
                        {/* The inventory's own card (10 Oct 2026), selected
                            the way the backpack selects, greyed when it
                            cannot go in with the reason in the tooltip. */}
                        <ItemCard
                          item={cardOf(item, ranks.get(item.id))}
                          images={images}
                          selected={isPicked}
                          busy={running || off || (!isPicked && picked.length >= max)}
                          onToggle={() => toggle(item)}
                        />
                        {item.noOutcome && !off && (
                          <span className="tradeup__flag" title={t('tu.reason.noOutcome')}>!</span>
                        )}
                      </li>
                    );
                  })}
                </ul>
              )}
              {pages > 1 && (
                <nav className="tradeup__pager">
                  <Button disabled={current === 0} onClick={() => setPage(current - 1)}>&lt; {t('itm.common.previous')}</Button>
                  <span className="tradeup__pager-label">{t('itm.inv.pageOf').replace('{page}', String(current + 1)).replace('{pages}', String(pages))}</span>
                  <Button disabled={current + 1 >= pages} onClick={() => setPage(current + 1)}>{t('itm.common.next')} &gt;</Button>
                </nav>
              )}
            </section>
          </div>
        )}

        {tab === 'auto' && (
          <div className="tradeup__body tradeup__auto">
            <p className="row__meta">{t('tu.auto.hint')}</p>
            <div className="tradeup__bar">
              <Select className="tradeup__mode" value={mode} options={modeOptions} onChange={(next) => setMode(next as TradeUpMode)} disabled={autoRunning} aria-label={t('tu.title')} />
              {mode === 'standard' && (
                <Select value={autoRarity} options={autoRarityOptions} onChange={setAutoRarity} disabled={autoRunning} aria-label={t('tu.filter.rarity')} />
              )}
              <Select value={autoStatTrak} options={autoStatTrakOptions} onChange={(next) => setAutoStatTrak(next as 'no' | 'yes' | 'both')} disabled={autoRunning} aria-label="StatTrak™" />
              <label className="tradeup__label">
                {t('tu.auto.grouping')}
                <Select value={grouping} options={groupingOptions} onChange={(next) => setGrouping(next as TradeUpGrouping)} disabled={autoRunning} />
              </label>
              <label className="tradeup__label">
                {t('tu.auto.under')}
                <input
                  className="field tradeup__under"
                  type="text"
                  inputMode="decimal"
                  placeholder="0.50"
                  value={under}
                  disabled={autoRunning}
                  onChange={(event) => setUnder(event.target.value)}
                />
                <span className="row__meta">{currencyCode}</span>
              </label>
            </div>
            <MoneyRead text={under} format={unitsFormat(symbol, currencyCode)} />
            <p className={`tradeup__plan${autoArmed ? ' notice notice--warning' : ' row__meta'}`}>
              {autoRunning && progress
                ? t('tu.auto.progress').replace('{done}', String(Math.min(progress.done + 1, progress.total))).replace('{total}', String(progress.total))
                : planError
                  ? planError
                  : plan === null
                    ? t('common.loading')
                    : plan.contracts === 0
                      ? t('tu.auto.nothing')
                      : t('tu.auto.plan')
                          .replace('{contracts}', String(plan.contracts))
                          .replace('{items}', String(plan.items))
                          .replace('{leftover}', String(plan.leftover)) + (plan.inputs ? ` · ${t('tu.preview.inputs').replace('{value}', plan.inputs)}` : '')}
              {!autoRunning && skippedParts.length > 0 && <span className="row__meta"> {t('tu.auto.skipped').replace('{detail}', skippedParts.join(', '))}</span>}
            </p>
            {autoRunning && progress && progress.total > 0 && (
              <progress className="tradeup__bar-progress" max={progress.total} value={progress.done} />
            )}
            {plan && plan.collections.length > 0 && !autoRunning && (
              <p className="row__meta tradeup__collections">
                {plan.collections.map((c) => `${c.name} ×${c.count}`).join(', ')}
              </p>
            )}
            <div className="tradeup__actions">
              <Button
                variant="primary"
                disabled={autoRunning || gameRunning || !plan || plan.contracts === 0 || !underValid}
                onClick={() => {
                  if (!autoArmed) {
                    setAutoArmed(true);
                    return;
                  }
                  setAutoArmed(false);
                  startAuto();
                }}
              >
                {autoArmed && plan
                  ? t('tu.auto.confirm').replace('{n}', String(plan.contracts))
                  : t('tu.auto.start').replace('{n}', String(plan?.contracts ?? 0))}
              </Button>
            </div>
          </div>
        )}
      </div>
    </div>
  );
}

/**
 * The outcome cards and the roll over them (18 Oct 2026).
 *
 * While `rolling`, a white box hops between the cards at random. Once
 * `landOn` is known it keeps hopping until the roll has run for at least
 * MIN_SPIN_MS (so a quick host does not cut it short -- the first version
 * stopped dead at the answer and waited out the minimum, which read as a
 * freeze), then slows over a few hops and stops on that card, glows, and
 * calls `onLanded`. Its own state and timers, memoised: a hop redraws this
 * row only, not the whole panel and its picker grid.
 */
const MIN_SPIN_MS = 1200;
const SPIN_HOP_MS = 75;
const TAIL_HOPS_MS = [90, 100, 115, 135, 160, 190, 230, 280, 340];
const LANDED_HOLD_MS = 1100;

const OutcomeRoll = memo(function OutcomeRoll({
  outcomes,
  images,
  rolling,
  landOn,
  onLanded,
}: {
  outcomes: TradeUpOutcome[];
  images: Map<string, string>;
  rolling: boolean;
  landOn: number | null;
  onLanded: () => void;
}) {
  const [hot, setHot] = useState<number | null>(null);
  const [won, setWon] = useState<number | null>(null);
  const landedRef = useRef(onLanded);
  landedRef.current = onLanded;
  const landOnRef = useRef<number | null>(landOn);
  landOnRef.current = landOn;
  const outcomesRef = useRef(outcomes);
  outcomesRef.current = outcomes;

  useEffect(() => {
    if (!rolling) {
      setHot(null);
      setWon(null);
      return undefined;
    }
    const count = outcomes.length;
    const startedAt = Date.now();
    let timer: number | null = null;
    let last = -1;
    const pickOther = () => {
      if (count <= 1) return 0;
      let next = Math.floor(Math.random() * count);
      if (next === last) next = (next + 1) % count;
      last = next;
      return next;
    };
    const land = (target: number) => {
      let step = 0;
      const hop = () => {
        if (step < TAIL_HOPS_MS.length && count > 1) {
          setHot(pickOther());
          playGameSound('reel-tick');
          timer = window.setTimeout(hop, TAIL_HOPS_MS[step]);
          step += 1;
          return;
        }
        setHot(target);
        setWon(target);
        const winner = outcomesRef.current[target];
        if (winner) playGameSound(revealSound(winner.rarity));
        timer = window.setTimeout(() => landedRef.current(), LANDED_HOLD_MS);
      };
      hop();
    };
    const spin = () => {
      const target = landOnRef.current;
      if (target !== null && Date.now() - startedAt >= MIN_SPIN_MS) {
        land(target);
        return;
      }
      setHot(pickOther());
      playGameSound('reel-tick');
      timer = window.setTimeout(spin, SPIN_HOP_MS);
    };
    spin();
    return () => {
      if (timer !== null) window.clearTimeout(timer);
    };
    // One roll per `rolling`; the winner is read through landOnRef.
  }, [rolling, outcomes.length]);

  return (
    <ul className={`tradeup__outcome-cards${rolling ? ' tradeup__outcome-cards--rolling' : ''}`}>
      {outcomes.map((o, index) => (
        <li
          key={`${o.name}-${o.collection}`}
          className={`tradeup__outcome-card${hot === index ? ' tradeup__outcome-card--hot' : ''}${
            won === index ? ' tradeup__outcome-card--won' : ''
          }`}
        >
          <ItemCard item={cardOf(o)} images={images} />
          {/* The odds as a bar under the card (R2): the chances of a
              contract are read against each other, which a row of bars
              does at a glance and a row of numbers does not. */}
          <span className="tradeup__chance">
            <span className="tradeup__chance-track" aria-hidden="true">
              <span className="tradeup__chance-fill" style={{ inlineSize: `${Math.min(100, o.chance * 100)}%` }} />
            </span>
            <span className="tradeup__chance-text">{pct(o.chance)}%</span>
          </span>
        </li>
      ))}
    </ul>
  );
});
