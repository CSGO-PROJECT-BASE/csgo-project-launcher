// Putting an item in the auctions.

import { useEffect, useMemo, useState } from 'react';

import { Button } from './Button';
import { MoneyRead } from './MoneyRead';
import { bridge } from '../bridge/bridge';
import type { AuctionFeatures, InventoryEntry } from '../bridge/types';
import { formatMoney, parseMoney } from '../money';
import type { MoneyFormat } from '../money';
import { useT } from '../i18n/i18n';
import './AuctionListDialog.css';

interface AuctionListDialogProps {
  item: InventoryEntry;
  busy: boolean;
  onListed: (message: string) => void;
  onError: (message: string) => void;
  onClose: () => void;
}

const USD: MoneyFormat = { code: 'USD', symbol: '$', rateFromUsd: 1, decimals: 2 };

/** "5 min", "1 h", "3 h", "1 day", "1 week". */
function durationLabel(minutes: number, t: (key: 'auc.dur.min' | 'auc.dur.hour' | 'auc.dur.day' | 'auc.dur.week') => string): string {
  if (minutes % 10080 === 0) return t('auc.dur.week').replace('{n}', String(minutes / 10080));
  if (minutes % 1440 === 0) return t('auc.dur.day').replace('{n}', String(minutes / 1440));
  if (minutes % 60 === 0) return t('auc.dur.hour').replace('{n}', String(minutes / 60));
  return t('auc.dur.min').replace('{n}', String(minutes));
}

/**
 * "Auction..." on a selected inventory item (10 Oct 2026): a starting price,
 * typed in the display currency, and one of the host's lengths. Says what
 * the seller keeps after tax, and that the item is locked away until the
 * auction ends. The host does the listing; this launcher drops the item
 * from its copy on success.
 */
export function AuctionListDialog({ item, busy, onListed, onError, onClose }: AuctionListDialogProps) {
  const t = useT();
  const [features, setFeatures] = useState<AuctionFeatures | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [priceText, setPriceText] = useState('');
  // Buy Now (4 Nov 2026): optional; blank = bids only.
  const [buyNowText, setBuyNowText] = useState('');
  const [minutes, setMinutes] = useState<number>(0);
  const [sending, setSending] = useState(false);

  useEffect(() => {
    bridge
      .invoke('auction/features')
      .then((result) => {
        setFeatures(result);
        setMinutes((previous) => (previous > 0 ? previous : result.durationsMinutes.includes(60) ? 60 : result.durationsMinutes[0] ?? 60));
        // The sheet price is a sensible opening figure; blank when there is none.
        setPriceText((previous) =>
          previous !== '' ? previous : item.priceCents && item.priceCents > 0 ? formatMoney(item.priceCents, result.money) : '',
        );
      })
      .catch((reason: unknown) => setError(reason instanceof Error ? reason.message : String(reason)));
  }, [item.priceCents]);

  useEffect(() => {
    const onKey = (event: KeyboardEvent) => {
      if (event.key === 'Escape') onClose();
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, [onClose]);

  const money = features?.money ?? USD;
  const startCents = useMemo(() => parseMoney(priceText, money), [priceText, money]);
  const priceOk =
    features !== null && startCents !== null && startCents >= features.minStartCents && startCents <= features.maxStartCents;
  const buyNowCents = useMemo(() => (buyNowText.trim() === '' ? 0 : parseMoney(buyNowText, money)), [buyNowText, money]);
  // Blank is fine; anything typed must read as money and beat the start.
  const buyNowOk =
    buyNowCents === 0 ||
    (buyNowCents !== null &&
      startCents !== null &&
      buyNowCents > startCents &&
      buyNowCents <= (features?.maxBuyNowCents ?? Number.MAX_SAFE_INTEGER));
  const full = features !== null && features.openCount >= features.maxOpen;
  const closed = features !== null && !features.enabled;
  const net = startCents !== null && features ? startCents - Math.floor((startCents * features.taxPercent) / 100) : null;

  const list = () => {
    if (!features || startCents === null || !priceOk || !buyNowOk || minutes <= 0) return;
    setSending(true);
    bridge
      .invoke('auction/create', {
        itemId: item.id,
        dbItemId: item.dbItemId > 0 ? item.dbItemId : undefined,
        startCents,
        durationMinutes: minutes,
        buyNowCents: buyNowCents && buyNowCents > 0 ? buyNowCents : undefined,
      })
      .then((result) => {
        onListed(result.message);
        onClose();
      })
      .catch((reason: unknown) => onError(reason instanceof Error ? reason.message : String(reason)))
      .finally(() => setSending(false));
  };

  return (
    <div className="dialog-overlay" role="dialog" aria-modal="true" aria-labelledby="auc-list-title" onClick={onClose}>
      <div className="dialog auc-list" onClick={(event) => event.stopPropagation()}>
        <div className="auc-list__head">
          <div>
            <p className="overline aftermatch__eyebrow">{t('nav.auctions')}</p>
            <h2 id="auc-list-title" className="auc-list__title">{t('auc.list.title').replace('{name}', item.name)}</h2>
          </div>
          <Button variant="secondary" onClick={onClose}>{t('am.close')}</Button>
        </div>
        <div className="auc-list__body">
          {!features ? (
            <p className="row__meta">{error ?? t('auc.loading')}</p>
          ) : (
            <>
              {closed && <p className="notice notice--warning">{t('auc.closed')}</p>}
              {full && !closed && (
                <p className="notice notice--warning">
                  {t('auc.list.full').replace('{max}', String(features.maxOpen))}
                </p>
              )}
              <label className="auc-list__label" htmlFor="auc-start">
                {t('auc.list.startPrice')}
              </label>
              <div className="auc-list__row">
                <span className="auc-list__symbol">{money.symbol}</span>
                <input
                  id="auc-start"
                  className="field auc-list__amount"
                  type="text"
                  inputMode="decimal"
                  value={priceText}
                  autoFocus
                  onChange={(event) => setPriceText(event.target.value)}
                />
                {item.price && (
                  <span className="row__meta">{t('auc.list.sheet').replace('{price}', item.price)}</span>
                )}
              </div>
              <MoneyRead text={priceText} format={money} />
              {features.buyNow && (
                <>
                  <label className="auc-list__label" htmlFor="auc-buynow">
                    {t('auc.list.buyNow')}
                  </label>
                  <div className="auc-list__row">
                    <span className="auc-list__symbol">{money.symbol}</span>
                    <input
                      id="auc-buynow"
                      className="field auc-list__amount"
                      type="text"
                      inputMode="decimal"
                      value={buyNowText}
                      onChange={(event) => setBuyNowText(event.target.value)}
                    />
                  </div>
                  <MoneyRead text={buyNowText} format={money} />
                  <p className="row__meta row__meta--wrap auc-list__note">
                    {buyNowOk ? t('auc.list.buyNowHint') : t('auc.list.buyNowLow')}
                  </p>
                </>
              )}
              <p className="overline aftermatch__section-title">{t('auc.list.length')}</p>
              <div className="auc-list__durations">
                {features.durationsMinutes.map((candidate) => (
                  <button
                    key={candidate}
                    type="button"
                    className={`toggle${minutes === candidate ? ' toggle--on' : ''}`}
                    aria-pressed={minutes === candidate}
                    onClick={() => setMinutes(candidate)}
                  >
                    {durationLabel(candidate, t)}
                  </button>
                ))}
              </div>
              <p className="row__meta row__meta--wrap auc-list__note">
                {t('auc.list.note')
                  .replace('{keep}', String(100 - features.taxPercent))
                  .replace('{tax}', String(features.taxPercent))
                  .replace('{pool}', String(features.poolPercent))}
                {net !== null && priceOk ? ` ${t('auc.list.netAtStart').replace('{net}', formatMoney(net, money))}` : ''}
              </p>
              {/* 25 Oct 2026: a member's own lower rate, said plainly. */}
              {features.houseTaxPercent !== undefined && features.taxPercent < features.houseTaxPercent && (
                <p className="row__meta row__meta--wrap auc-list__member">
                  {t(features.memberTier === 2 ? 'auc.memberRatePlus' : 'auc.memberRate')
                    .replace('{tax}', String(features.taxPercent))
                    .replace('{house}', String(features.houseTaxPercent))}
                </p>
              )}
              <p className="row__meta row__meta--wrap">{t('auc.list.locked')}</p>
            </>
          )}
        </div>
        <div className="auc-list__foot">
          <span className="row__meta auc-list__status">
            {features && startCents !== null && !priceOk
              ? t('auc.list.priceRange')
                  .replace('{min}', formatMoney(features.minStartCents, money))
                  .replace('{max}', formatMoney(features.maxStartCents, money))
              : ''}
          </span>
          <Button variant="secondary" onClick={onClose}>{t('common.cancel')}</Button>
          <Button variant="primary" disabled={busy || sending || !features || !priceOk || !buyNowOk || full || closed || minutes <= 0} onClick={list}>
            {sending ? t('auc.list.listing') : t('auc.list.button')}
          </Button>
        </div>
      </div>
    </div>
  );
}
