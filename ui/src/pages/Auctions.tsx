// The auction house.

import { useCallback, useEffect, useMemo, useState } from 'react';

import { Button } from '../components/Button';
import { ConfirmButton } from '../components/ConfirmButton';
import { ItemCard, cardArtKeys, medalClass } from '../components/ItemCard';
import { Panel } from '../components/Panel';
import { Select } from '../components/Select';
import { canInspectItem, useItemInspect } from '../components/itemPreview/useInspect';
import { bridge } from '../bridge/bridge';
import { useBridgeEvent } from '../bridge/useBridge';
import type {
  Auction, AuctionDetail, AuctionFeatures, AuctionMine, AuctionPage, BridgeStatus,
} from '../bridge/types';
import { useItemImages } from './inventoryImages';
import { MoneyRead } from '../components/MoneyRead';
import { formatMoney, parseMoney } from '../money';
import type { MoneyFormat } from '../money';
import { formatWhen } from '../timeFormat';
import { useCount, useT } from '../i18n/i18n';
import { auctionIdOf, auctionScope, onlyPoolOrRules } from '../auctionScope';
import './Auctions.css';

interface AuctionsProps {
  status: BridgeStatus;
  /** Opens already searching for this, from the Skin Database. */
  initialSearch?: string;
}

type AuctionTab = 'browse' | 'listings' | 'bids' | 'closed';
type SortKey = 'ending' | 'price' | 'priceDesc' | 'newest';

const TAB_KEYS = {
  browse: 'auc.tab.browse',
  listings: 'auc.tab.listings',
  bids: 'auc.tab.bids',
  closed: 'auc.tab.closed',
} as const;

const EMPTY_KEYS = {
  browse: 'auc.empty.browse',
  listings: 'auc.empty.listings',
  bids: 'auc.empty.bids',
  closed: 'auc.empty.closed',
} as const;

const BID_STATUS_KEYS = {
  high: 'auc.bidStatus.high',
  outbid: 'auc.bidStatus.outbid',
  raised: 'auc.bidStatus.raised',
  won: 'auc.bidStatus.won',
  refunded: 'auc.bidStatus.refunded',
} as const;

const USD: MoneyFormat = { code: 'USD', symbol: '$', rateFromUsd: 1, decimals: 2 };

/** "4m 12s" / "2h 05m" / "3d 4h" / "ended". */
export function formatRemaining(seconds: number, endedLabel: string): string {
  if (seconds <= 0) return endedLabel;
  const d = Math.floor(seconds / 86400);
  const h = Math.floor((seconds % 86400) / 3600);
  const m = Math.floor((seconds % 3600) / 60);
  const s = seconds % 60;
  if (d > 0) return `${d}d ${h}h`;
  if (h > 0) return `${h}h ${String(m).padStart(2, '0')}m`;
  if (m > 0) return `${m}m ${String(s).padStart(2, '0')}s`;
  return `${s}s`;
}

type ListedItem = NonNullable<Auction['item']> & { floatRank?: number; floatRankOf?: number };

/**
 * The listed item with its float rank put on it (12 Oct 2026), the shape the
 * card draws a No.1 / No.2 / No.3 float medal from -- the same medal the
 * inventory shows. A rank past 3 changes nothing on the card.
 */
function withFloatRank(auction: Auction): ListedItem | null {
  if (!auction.item) return null;
  if (!auction.floatRank) return auction.item;
  return { ...auction.item, floatRank: auction.floatRank, floatRankOf: auction.floatRankOf };
}

/**
 * The auction house (10 Oct 2026): skins for wallet money, highest bid when
 * the clock runs out wins. Browse what is for sale, follow your own listings
 * and bids, read what closed. Listing starts from the Inventory page
 * ("Auction..." on a selected item); bidding happens here.
 *
 * Every figure comes from the host: the countdown runs off the host's
 * `endsAt` against its `now`, with this page keeping the offset between the
 * two clocks so a wrong PC clock cannot show an auction ending early.
 */
export function Auctions({ status, initialSearch = '' }: AuctionsProps) {
  const t = useT();
  const count = useCount();
  const [tab, setTab] = useState<AuctionTab>('browse');
  const [features, setFeatures] = useState<AuctionFeatures | null>(null);
  const [page, setPage] = useState<AuctionPage | null>(null);
  const [mine, setMine] = useState<AuctionMine | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [query, setQuery] = useState(initialSearch);
  const [sort, setSort] = useState<SortKey>('ending');
  const [pageIndex, setPageIndex] = useState(0);
  const [selectedId, setSelectedId] = useState<string | null>(null);
  // Host clock minus ours, in seconds; refreshed by every reply.
  const [clockOffset, setClockOffset] = useState(0);
  const [tick, setTick] = useState(0);
  const { images, request } = useItemImages();

  useEffect(() => {
    // The countdowns only move while someone can see them (10 Nov 2026 sweep):
    // this redrew the whole page every second behind a running game too.
    const timer = window.setInterval(() => {
      if (document.visibilityState !== 'hidden') setTick((value) => value + 1);
    }, 1000);
    return () => window.clearInterval(timer);
  }, []);
  // Recomputed every second (`tick`) so the countdowns move.
  const hostNow = useMemo(() => Math.floor(Date.now() / 1000) + clockOffset, [clockOffset, tick]);

  const readFeatures = useCallback(() => {
    if (status !== 'ready') return;
    bridge
      .invoke('auction/features')
      .then((result) => {
        setFeatures(result);
        setClockOffset(result.now - Math.floor(Date.now() / 1000));
        setError(null);
      })
      .catch((reason: unknown) => setError(reason instanceof Error ? reason.message : String(reason)));
  }, [status]);

  const readPage = useCallback(() => {
    if (status !== 'ready') return;
    const closed = tab === 'closed';
    bridge
      .invoke('auction/list', {
        status: closed ? 'closed' : 'open',
        q: query.trim() || undefined,
        sort: closed ? 'recent' : sort,
        page: pageIndex,
        pageSize: 24,
      })
      .then((result) => {
        setPage(result);
        setClockOffset(result.now - Math.floor(Date.now() / 1000));
        setError(null);
      })
      .catch((reason: unknown) => setError(reason instanceof Error ? reason.message : String(reason)));
  }, [status, tab, query, sort, pageIndex]);

  const readMine = useCallback(() => {
    if (status !== 'ready') return;
    bridge
      .invoke('auction/mine')
      .then((result) => {
        setMine(result);
        setClockOffset(result.now - Math.floor(Date.now() / 1000));
      })
      .catch(() => undefined);
  }, [status]);

  useEffect(readFeatures, [readFeatures]);
  useEffect(() => {
    if (tab === 'browse' || tab === 'closed') {
      const timer = window.setTimeout(readPage, query ? 250 : 0);
      return () => window.clearTimeout(timer);
    }
    return undefined;
  }, [tab, readPage, query]);
  useEffect(() => {
    if (tab === 'listings' || tab === 'bids') readMine();
  }, [tab, readMine]);
  useEffect(() => {
    setPageIndex(0);
  }, [tab, query, sort]);

  const reread = useCallback(() => {
    readFeatures();
    if (tab === 'browse' || tab === 'closed') readPage();
    else readMine();
  }, [readFeatures, readPage, readMine, tab]);
  // 22 Oct 2026: a pool or rules change re-reads the rules (the pool is on
  // them) and nothing else -- no listing, bid or outcome moved.
  const rereadFor = useCallback(
    (payload: unknown) => {
      if (onlyPoolOrRules(payload)) readFeatures();
      else reread();
    },
    [readFeatures, reread],
  );
  useBridgeEvent('auction.update', rereadFor);
  useBridgeEvent('auction.changed', reread);
  useBridgeEvent('inventory.changed', readFeatures);

  const money = features?.money ?? page?.money ?? USD;

  const shown: Auction[] = useMemo(() => {
    if (tab === 'listings') return mine?.listings ?? [];
    if (tab === 'bids') return mine?.bids ?? [];
    return page?.auctions ?? [];
  }, [tab, mine, page]);

  useEffect(() => {
    const keys: string[] = [];
    for (const auction of shown) {
      if (auction.item) keys.push(...cardArtKeys(auction.item));
    }
    if (keys.length > 0) request(keys);
  }, [shown, request]);

  const outbid = useMemo(() => new Set(mine?.outbidAuctionIds ?? []), [mine]);

  // Built once per reply, not on every one-second tick: a card only draws
  // again when the item object it is handed changes.
  const cardItems = useMemo(() => {
    const items = new Map<string, ListedItem>();
    for (const auction of shown) {
      const item = withFloatRank(auction);
      if (item) items.set(auction.auctionId, item);
    }
    return items;
  }, [shown]);

  const sortOptions = useMemo(
    () => [
      { value: 'ending', label: t('auc.sort.ending') },
      { value: 'newest', label: t('auc.sort.newest') },
      { value: 'price', label: t('auc.sort.priceAsc') },
      { value: 'priceDesc', label: t('auc.sort.priceDesc') },
    ],
    [t],
  );

  const statusLine = (auction: Auction) => {
    if (auction.status === 'open' || auction.status === 'settling') {
      return formatRemaining(auction.endsAt - hostNow, t('auc.ended'));
    }
    if (auction.status === 'settled') return t('auc.status.sold').replace('{price}', formatMoney(auction.saleCents, money));
    if (auction.status === 'returned') return t('auc.status.returned');
    if (auction.status === 'cancelled') return t('auc.status.cancelled');
    return t('auc.status.failed');
  };

  const renderCard = (auction: Auction) => {
    const open = auction.status === 'open' || auction.status === 'settling';
    const remaining = auction.endsAt - hostNow;
    const urgent = open && remaining > 0 && remaining <= 60;
    const youLead = auction.isHighBidder && open;
    const youAreOutbid = outbid.has(auction.auctionId) || (!auction.isHighBidder && auction.hasBid && open);
    return (
      <li key={auction.auctionId} className="auc__card">
        <button
          type="button"
          className={`auc__card-button${auction.isSeller ? ' auc__card-button--mine' : ''}${youLead ? ' auc__card-button--lead' : ''}${youAreOutbid ? ' auc__card-button--outbid' : ''}`}
          onClick={() => setSelectedId(auction.auctionId)}
        >
          {auction.item ? (
            <ItemCard item={cardItems.get(auction.auctionId) ?? auction.item} images={images} variant="compact" />
          ) : (
            <div className="auc__card-blank">{auction.itemName}</div>
          )}
          <div className="auc__card-foot">
            <span className="auc__price">
              {auction.currentCents > 0 ? formatMoney(auction.currentCents, money) : formatMoney(auction.startCents, money)}
              <span className="auc__price-label">
                {auction.currentCents > 0
                  ? count('auc.bidsCount', auction.bidCount).replace('{n}', String(auction.bidCount))
                  : t('auc.startingPrice')}
              </span>
            </span>
            <span className={`auc__time${urgent ? ' auc__time--urgent' : ''}`}>{statusLine(auction)}</span>
          </div>
          {auction.buyNowOpen && (auction.buyNowCents ?? 0) > 0 && (
            <span className="auc__buynow-tag">
              {t('auc.buyNowCard').replace('{price}', formatMoney(auction.buyNowCents ?? 0, money))}
            </span>
          )}
          {(auction.isSeller || youLead || youAreOutbid) && (
            <span className={`auc__flag${youLead ? ' auc__flag--lead' : youAreOutbid ? ' auc__flag--outbid' : ''}`}>
              {auction.isSeller ? t('auc.flag.yours') : youLead ? t('auc.flag.leading') : t('auc.flag.outbid')}
            </span>
          )}
        </button>
      </li>
    );
  };

  const subtitle = features
    ? t('auc.subtitle')
        .replace('{wallet}', formatMoney(features.walletCents, money))
        .replace('{held}', formatMoney(mine?.heldCents ?? 0, money))
        .replace('{tax}', String(features.taxPercent))
        .replace('{pool}', String(features.poolPercent))
    : undefined;

  const totalPages = page ? Math.max(1, Math.ceil(page.total / page.pageSize)) : 1;

  return (
    <>
      <Panel
        title={t('nav.auctions')}
        subtitle={subtitle}
        actions={
          features && features.poolCents >= 0 ? (
            <span className="auc__pool" title={t('auc.poolHint').replace('{pool}', String(features.poolPercent))}>
              <span className="overline">{t('auc.pool')}</span>
              <span className="auc__pool-amount">{formatMoney(features.poolCents, money)}</span>
            </span>
          ) : undefined
        }
      >
        <nav className="tabs auc__tabs" aria-label={t('nav.auctions')}>
          {(['browse', 'listings', 'bids', 'closed'] as const).map((id) => (
            <button
              key={id}
              type="button"
              className={`tab${tab === id ? ' tab--current' : ''}`}
              aria-current={tab === id ? 'page' : undefined}
              onClick={() => setTab(id)}
            >
              {t(TAB_KEYS[id])}
              {id === 'bids' && outbid.size > 0 && <span className="auc__tab-badge">{outbid.size}</span>}
            </button>
          ))}
        </nav>

        {features && !features.enabled && <p className="notice notice--warning">{t('auc.closed')}</p>}
        {error && <p className="notice notice--warning">{error}</p>}

        {(tab === 'browse' || tab === 'closed') && (
          <div className="auc__bar">
            <input
              className="field auc__search"
              type="text"
              value={query}
              placeholder={t('auc.searchPlaceholder')}
              spellCheck={false}
              autoComplete="off"
              onChange={(event) => setQuery(event.target.value)}
            />
            {tab === 'browse' && (
              <Select
                aria-label={t('auc.sort')}
                value={sort}
                options={sortOptions}
                onChange={(value) => setSort(value as SortKey)}
                className="auc__sort"
              />
            )}
            {page && (
              <span className="row__meta auc__count">
                {count('auc.count', page.total).replace('{n}', String(page.total))}
              </span>
            )}
          </div>
        )}

        {tab === 'listings' && mine && (
          <p className="row__meta auc__hint">
            {t('auc.listingsHint').replace('{n}', String(mine.openCount)).replace('{max}', String(mine.maxOpen))}
          </p>
        )}
        {tab === 'bids' && mine && (
          <p className="row__meta auc__hint">{t('auc.bidsHint').replace('{held}', formatMoney(mine.heldCents, money))}</p>
        )}

        {shown.length === 0 ? (
          <div className="empty-state auc__empty">
            <p className="overline empty-state__title">{t(EMPTY_KEYS[tab])}</p>
            <p className="empty-state__detail">{t('auc.emptyDetail')}</p>
          </div>
        ) : (
          <ul className="auc__grid">{shown.map(renderCard)}</ul>
        )}

        {(tab === 'browse' || tab === 'closed') && page && totalPages > 1 && (
          <div className="auc__pager">
            <Button variant="secondary" disabled={pageIndex <= 0} onClick={() => setPageIndex((value) => value - 1)}>
              {t('itm.common.previous')}
            </Button>
            <span className="auc__pager-label">{`${pageIndex + 1} / ${totalPages}`}</span>
            <Button
              variant="secondary"
              disabled={pageIndex + 1 >= totalPages}
              onClick={() => setPageIndex((value) => value + 1)}
            >
              {t('itm.common.next')}
            </Button>
          </div>
        )}
      </Panel>

      {selectedId && (
        <AuctionDialog
          auctionId={selectedId}
          features={features}
          hostNow={hostNow}
          images={images}
          requestArt={request}
          onClose={() => setSelectedId(null)}
          onChanged={reread}
        />
      )}
    </>
  );
}

// ---------------------------------------------------------------------------

interface AuctionDialogProps {
  auctionId: string;
  features: AuctionFeatures | null;
  hostNow: number;
  images: Map<string, string>;
  requestArt: (keys: string[]) => void;
  onClose: () => void;
  onChanged: () => void;
}

/**
 * One auction: the item, the clock, the bid box with the least the host will
 * take pre-filled, and every bid so far. Bidding takes the money at once;
 * being outbid gives it back at once -- the box says both.
 */
function AuctionDialog({ auctionId, features, hostNow, images, requestArt, onClose, onChanged }: AuctionDialogProps) {
  const t = useT();
  const count = useCount();
  const [detail, setDetail] = useState<AuctionDetail | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [amountText, setAmountText] = useState('');
  const [busy, setBusy] = useState(false);
  const [notice, setNotice] = useState<string | null>(null);

  const money = detail?.money ?? features?.money ?? USD;
  // The 3D preview of what is for sale (10 Oct 2026): the trade screen's
  // own inspector, keyed on the host's description of the item.
  const { inspect, element: inspector } = useItemInspect();
  const listedItem = useMemo(() => (detail ? withFloatRank(detail.auction) : null), [detail]);

  const read = useCallback(() => {
    bridge
      .invoke('auction/get', { auctionId })
      .then((result) => {
        setDetail(result);
        setError(null);
        if (result.auction.item) requestArt(cardArtKeys(result.auction.item));
        // The least the host accepts, as a starting point for the box. Only
        // while the field is untouched: a figure being typed is the player's.
        setAmountText((previous) => (previous === '' ? formatMoney(result.auction.minNextBidCents, result.money) : previous));
      })
      .catch((reason: unknown) => setError(reason instanceof Error ? reason.message : String(reason)));
  }, [auctionId, requestArt]);

  useEffect(read, [read]);
  // Only this auction's own news (22 Oct 2026), or a rules change (the
  // minimum next bid follows the rules).
  const readFor = useCallback(
    (payload: unknown) => {
      const scope = auctionScope(payload);
      const about = auctionIdOf(payload);
      if (scope === 'config' || (about !== '' ? about === auctionId : !onlyPoolOrRules(payload))) read();
    },
    [read, auctionId],
  );
  useBridgeEvent('auction.update', readFor);

  useEffect(() => {
    const onKey = (event: KeyboardEvent) => {
      if (event.key === 'Escape') onClose();
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, [onClose]);

  if (!detail) {
    return (
      <div className="dialog-overlay" role="dialog" aria-modal="true" onClick={onClose}>
        <div className="dialog auc-dialog" onClick={(event) => event.stopPropagation()}>
          <div className="auc-dialog__body">
            <p className="row__meta">{error ?? t('auc.loading')}</p>
          </div>
        </div>
      </div>
    );
  }

  const auction = detail.auction;
  const open = auction.status === 'open' || auction.status === 'settling';
  const remaining = auction.endsAt - hostNow;
  const amountCents = parseMoney(amountText, money);
  const minNext = auction.minNextBidCents;
  const canBid = open && remaining > 0 && !auction.isSeller && (features?.enabled ?? true);
  // Buy Now (4 Nov 2026). A bid at or over the Buy Now price is pointed at
  // the button (the host refuses it the same way).
  const buyNowCents = auction.buyNowCents ?? 0;
  const canBuyNow = canBid && auction.buyNowOpen === true && buyNowCents > 0;
  const overBuyNow = canBuyNow && amountCents !== null && amountCents >= buyNowCents;
  const buyNowCharge = auction.isHighBidder ? Math.max(0, buyNowCents - auction.currentCents) : buyNowCents;
  const buyNowAffordable = buyNowCharge <= detail.walletCents;
  const amountOk = amountCents !== null && amountCents >= minNext && !overBuyNow;
  // What this bid actually takes from the wallet: the whole amount, or only
  // the raise when the player already leads.
  const charge = amountCents === null ? 0 : auction.isHighBidder ? Math.max(0, amountCents - auction.currentCents) : amountCents;
  const affordable = amountCents !== null && charge <= detail.walletCents;

  const bid = () => {
    if (amountCents === null || !amountOk) return;
    setBusy(true);
    setNotice(null);
    bridge
      .invoke('auction/bid', { auctionId, amountCents })
      .then((result) => {
        setNotice(result.extended ? t('auc.bidPlacedExtended').replace('{s}', String(features?.snipeExtendSeconds ?? 30)) : t('auc.bidPlaced'));
        setAmountText('');
        read();
        onChanged();
      })
      .catch((reason: unknown) => setNotice(reason instanceof Error ? reason.message : String(reason)))
      .finally(() => setBusy(false));
  };

  const buyNow = () => {
    if (!canBuyNow) return;
    setBusy(true);
    setNotice(null);
    bridge
      .invoke('auction/buynow', { auctionId, expectedCents: buyNowCents })
      .then(() => {
        setNotice(t('auc.boughtNow'));
        setAmountText('');
        read();
        onChanged();
      })
      .catch((reason: unknown) => setNotice(reason instanceof Error ? reason.message : String(reason)))
      .finally(() => setBusy(false));
  };

  const cancel = () => {
    setBusy(true);
    bridge
      .invoke('auction/cancel', { auctionId })
      .then(() => {
        onChanged();
        onClose();
      })
      .catch((reason: unknown) => setNotice(reason instanceof Error ? reason.message : String(reason)))
      .finally(() => setBusy(false));
  };

  return (
    <div className="dialog-overlay" role="dialog" aria-modal="true" aria-labelledby="auc-dialog-title" onClick={onClose}>
      <div className="dialog auc-dialog" onClick={(event) => event.stopPropagation()}>
        <div className="auc-dialog__head">
          <div>
            <p className="overline aftermatch__eyebrow">{t('nav.auctions')}</p>
            <h2 id="auc-dialog-title" className="auc-dialog__title">{auction.itemName}</h2>
            <p className="row__meta">
              {t('auc.seller').replace('{name}', auction.sellerName || auction.sellerSteamId)}
              {' · '}
              {t('auc.listedAt').replace('{when}', formatWhen(auction.createdAt))}
            </p>
          </div>
          <Button variant="secondary" onClick={onClose}>{t('am.close')}</Button>
        </div>
        <div className="auc-dialog__body">
          <div className="auc-dialog__columns">
            <div className="auc-dialog__item">
              {listedItem ? (
                <ItemCard
                  item={listedItem}
                  images={images}
                  variant="full"
                  onInspect={auction.item && canInspectItem(auction.item) ? () => inspect(auction.item as NonNullable<Auction['item']>) : undefined}
                />
              ) : (
                <div className="auc__card-blank">{auction.itemName}</div>
              )}
              {auction.floatRank ? (
                <p
                  className={`auc-dialog__floatrank${
                    medalClass(auction.floatRank) ? ` auc-dialog__floatrank--${medalClass(auction.floatRank)}` : ''
                  }`}
                >
                  {t('auc.floatRank')
                    .replace('{rank}', String(auction.floatRank))
                    .replace('{total}', String(auction.floatRankOf ?? auction.floatRank))}
                </p>
              ) : null}
            </div>
            <div className="auc-dialog__side">
              <div className="auc-dialog__figures">
                <div className="auc-dialog__figure">
                  <span className="overline">{auction.currentCents > 0 ? t('auc.currentBid') : t('auc.startingPrice')}</span>
                  <span className="auc-dialog__big">
                    {formatMoney(auction.currentCents > 0 ? auction.currentCents : auction.startCents, money)}
                  </span>
                  <span className="row__meta">
                    {auction.currentCents > 0
                      ? t('auc.highBidder').replace('{name}', auction.isHighBidder ? t('match.you') : auction.highBidderName || '?')
                      : t('auc.noBids')}
                  </span>
                </div>
                <div className="auc-dialog__figure">
                  <span className="overline">{open ? t('auc.endsIn') : t('auc.status.label')}</span>
                  <span className={`auc-dialog__big${open && remaining > 0 && remaining <= 60 ? ' auc__time--urgent' : ''}`}>
                    {open
                      ? formatRemaining(remaining, t('auc.ended'))
                      : auction.status === 'settled'
                        ? t('auc.status.sold').replace('{price}', formatMoney(auction.saleCents, money))
                        : auction.status === 'returned'
                          ? t('auc.status.returned')
                          : auction.status === 'cancelled'
                            ? t('auc.status.cancelled')
                            : t('auc.status.failed')}
                  </span>
                  <span className="row__meta">
                    {open
                      ? `${formatWhen(auction.endsAt)}${auction.extensions > 0 ? ` · ${t('auc.extended').replace('{n}', String(auction.extensions))}` : ''}`
                      : count('auc.bidsCount', auction.bidCount).replace('{n}', String(auction.bidCount))}
                  </span>
                </div>
              </div>

              {canBuyNow && (
                <div className="auc-dialog__bidbox auc-dialog__buynow">
                  <ConfirmButton
                    variant="primary"
                    disabled={busy || !buyNowAffordable}
                    armedLabel={t('auc.buyNowConfirm').replace('{price}', formatMoney(buyNowCents, money))}
                    onConfirm={buyNow}
                  >
                    {t('auc.buyNowFor').replace('{price}', formatMoney(buyNowCents, money))}
                  </ConfirmButton>
                  <p className="row__meta row__meta--wrap">
                    {buyNowAffordable
                      ? t('auc.buyNowNote')
                          .replace('{charge}', formatMoney(buyNowCharge, money))
                          .replace('{wallet}', formatMoney(detail.walletCents, money))
                      : t('auc.cantAfford').replace('{wallet}', formatMoney(detail.walletCents, money))}
                  </p>
                </div>
              )}
              {canBid && (
                <div className="auc-dialog__bidbox">
                  <label className="auc-dialog__label" htmlFor="auc-amount">
                    {t('auc.yourBid').replace('{min}', formatMoney(minNext, money))}
                  </label>
                  <div className="auc-dialog__bidrow">
                    <span className="auc-dialog__symbol">{money.symbol}</span>
                    <input
                      id="auc-amount"
                      className="field auc-dialog__amount"
                      type="text"
                      inputMode="decimal"
                      value={amountText}
                      onChange={(event) => setAmountText(event.target.value)}
                      onKeyDown={(event) => {
                        if (event.key === 'Enter' && amountOk && affordable && !busy) bid();
                      }}
                    />
                    <Button variant="primary" disabled={busy || !amountOk || !affordable} onClick={bid}>
                      {busy ? '…' : auction.isHighBidder ? t('auc.raise') : t('auc.bid')}
                    </Button>
                  </div>
                  <MoneyRead text={amountText} format={money} />
                  <p className="row__meta row__meta--wrap">
                    {overBuyNow
                      ? t('auc.bidOverBuyNow')
                      : amountCents !== null && !amountOk
                      ? t('auc.bidTooLow').replace('{min}', formatMoney(minNext, money))
                      : !affordable && amountCents !== null
                        ? t('auc.cantAfford').replace('{wallet}', formatMoney(detail.walletCents, money))
                        : t('auc.bidNote')
                            .replace('{charge}', formatMoney(charge, money))
                            .replace('{wallet}', formatMoney(detail.walletCents, money))}
                  </p>
                  {features && features.snipeWindowSeconds > 0 && (
                    <p className="row__meta row__meta--wrap">
                      {t('auc.snipeNote')
                        .replace('{window}', String(features.snipeWindowSeconds))
                        .replace('{extend}', String(features.snipeExtendSeconds))}
                    </p>
                  )}
                </div>
              )}
              {auction.isSeller && open && (
                <div className="auc-dialog__bidbox">
                  <p className="row__meta row__meta--wrap">
                    {auction.bidCount === 0 ? t('auc.sellerNoBids') : t('auc.sellerHasBids')}
                  </p>
                  {auction.bidCount === 0 && (
                    <ConfirmButton variant="secondary" disabled={busy} armedLabel={t('auc.withdrawConfirm')} onConfirm={cancel}>
                      {t('auc.withdraw')}
                    </ConfirmButton>
                  )}
                  {features && (
                    <p className="row__meta row__meta--wrap">
                      {t('auc.sellerNet')
                        .replace('{percent}', String(100 - features.taxPercent))
                        .replace('{tax}', String(features.taxPercent))
                        .replace('{pool}', String(features.poolPercent))}
                    </p>
                  )}
                </div>
              )}
              {notice && <p className="notice">{notice}</p>}

              <p className="overline aftermatch__section-title">{t('auc.bidHistory')}</p>
              {detail.bids.length === 0 ? (
                <p className="row__meta">{t('auc.noBids')}</p>
              ) : (
                <ul className="auc-dialog__bids">
                  {detail.bids.map((entry) => (
                    <li key={entry.bidId} className={`auc-dialog__bid auc-dialog__bid--${entry.status}`}>
                      <span className="auc-dialog__bid-name">{entry.bidderName || entry.bidderSteamId}</span>
                      <span className="auc-dialog__bid-amount">{formatMoney(entry.amountCents, money)}</span>
                      <span className="row__meta">{formatWhen(entry.placedAt)}</span>
                      <span className="row__meta">{t(BID_STATUS_KEYS[entry.status] ?? 'auc.bidStatus.outbid')}</span>
                    </li>
                  ))}
                </ul>
              )}
            </div>
          </div>
        </div>
      </div>
      {/* Inside the overlay's DOM, so its clicks must not reach the
          overlay's close-on-click. */}
      {inspector && <div onClick={(event) => event.stopPropagation()}>{inspector}</div>}
    </div>
  );
}
