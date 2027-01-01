// Quick sell: sells an item to the shop at once, with the price shown first.

import { useCallback, useEffect, useMemo, useRef, useState } from 'react';

import { Button } from './Button';
import { ConfirmButton } from './ConfirmButton';
import { rarityClass } from './ItemCard';
import { bridge } from '../bridge/bridge';
import type { InventoryEntry, QuickSellQuote } from '../bridge/types';
import { formatMoney } from '../money';
import { formatWhen } from '../timeFormat';
import { useT } from '../i18n/i18n';
import './QuickSellDialog.css';

interface QuickSellDialogProps {
  items: InventoryEntry[];
  busy: boolean;
  onSold: (message: string) => void;
  onError: (message: string) => void;
  onClose: () => void;
}

/** Basis points to a short percent: 3300 -> "33", 2853 -> "28.5". */
function percent(bp: number): string {
  const value = Math.round(bp / 10) / 10;
  return Number.isInteger(value) ? String(value) : value.toFixed(1);
}

/**
 * "Quick sell" on the selected inventory items (10 Oct 2026). The host prices
 * the selection -- a share of each skin's price sheet value that falls the
 * dearer the skin is and the more the player has quick sold this week -- and
 * this shows each line, the total, the prize pool's share on top and where
 * the player's rate will be afterwards. Selling takes two presses. The host
 * refuses if the offer has dropped since it was shown, and the page then
 * shows the new one.
 *
 * BATCHES (8 Nov 2026), for "Quick sell by filter". The host takes up to
 * quicksell_max_items items in one sale (100 unless an admin changed it).
 * More than that is sold in batches: each batch is priced by the host and
 * sold for exactly that price, one after the other, so later batches pay at
 * the rate left after the ones before -- the same as selling them by hand.
 * The first batch is shown before anything is sold, and the player can stop
 * after any batch. A host set lower than 100 says so in its answer ("up to
 * N"), and the batches shrink to fit.
 */

/** The most items one sale may hold, read from a host's "up to N items" refusal. */
function upToFrom(message: string): number | null {
  const match = /up to (\d+)/.exec(message);
  if (!match) return null;
  const value = Number(match[1]);
  return Number.isFinite(value) && value > 0 ? value : null;
}

function idsOf(batch: InventoryEntry[]) {
  return {
    dbItemIds: batch.filter((item) => item.dbItemId > 0).map((item) => item.dbItemId),
    itemIds: batch.filter((item) => item.dbItemId <= 0).map((item) => item.id),
  };
}
// The window that sells items to the shop.
export function QuickSellDialog({ items, busy, onSold, onError, onClose }: QuickSellDialogProps) {
  const t = useT();
  const [quote, setQuote] = useState<QuickSellQuote | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [selling, setSelling] = useState(false);
  const [batchSize, setBatchSize] = useState(100);
  const batches = useMemo(() => {
    const out: InventoryEntry[][] = [];
    for (let at = 0; at < items.length; at += batchSize) out.push(items.slice(at, at + batchSize));
    return out;
  }, [items, batchSize]);
  const batchMode = batches.length > 1;
  const [progress, setProgress] = useState<{ at: number; sold: number; cents: number } | null>(null);
  const stopRef = useRef(false);
  const [stopAsked, setStopAsked] = useState(false);

  const ask = useCallback(() => {
    // In batch mode only the first batch is priced up front.
    bridge
      .invoke('quicksell/quote', idsOf(batches[0] ?? []))
      .then((result) => {
        setQuote(result);
        setError(null);
      })
      .catch((reason: unknown) => {
        const message = reason instanceof Error ? reason.message : String(reason);
        const most = upToFrom(message);
        if (most !== null && most < batchSize) {
          setBatchSize(most);  // the batches are rebuilt and asked again
          return;
        }
        setError(message);
      });
  }, [batches, batchSize]);

  useEffect(() => {
    ask();
  }, [ask]);

  useEffect(() => {
    const onKey = (event: KeyboardEvent) => {
      if (event.key === 'Escape' && !selling) onClose();
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, [onClose, selling]);

  const sellable = quote ? quote.items.filter((line) => line.ok) : [];
  const refused = quote ? quote.items.filter((line) => !line.ok) : [];
  const money = quote?.money;

  // Sells a big selection in parts.
  const sellInBatches = async () => {
    if (!quote) return;
    setSelling(true);
    stopRef.current = false;
    setStopAsked(false);
    let sold = 0;
    let cents = 0;
    let money = quote.money;
    let failure: string | null = null;
    for (let index = 0; index < batches.length; index += 1) {
      if (stopRef.current) break;
      setProgress({ at: index + 1, sold, cents });
      try {
        // Priced now, at the rate left after the batches before.
        const batchQuote = await bridge.invoke('quicksell/quote', idsOf(batches[index] ?? []));
        money = batchQuote.money;
        const lines = batchQuote.items.filter((line) => line.ok);
        if (!batchQuote.enabled) {
          failure = t('qs.off');
          break;
        }
        if (lines.length === 0) continue;  // nothing in this batch the host will take
        const result = await bridge.invoke('quicksell/sell', {
          dbItemIds: lines.map((line) => line.dbItemId),
          expectedCents: batchQuote.totalCents,
        });
        sold += result.soldCount;
        cents += result.totalCents;
        money = result.money;
      } catch (reason: unknown) {
        failure = reason instanceof Error ? reason.message : String(reason);
        break;
      }
    }
    setSelling(false);
    setProgress(null);
    const total = formatMoney(cents, money);
    if (failure !== null) {
      const message = t('qs.batch.failed').replace('{error}', failure).replace('{n}', String(sold)).replace('{total}', total);
      setError(message);
      if (sold > 0) onSold(message);
      else onError(message);
      if (sold === 0) ask();
      return;
    }
    onSold(
      (stopRef.current ? t('qs.batch.stopped') : t('qs.batch.done'))
        .replace('{n}', String(sold))
        .replace('{total}', total),
    );
    onClose();
  };

  // Sells the items for the price that was shown, or shows the new price.
  const sell = () => {
    if (batchMode) {
      void sellInBatches();
      return;
    }
    if (!quote || sellable.length === 0) return;
    setSelling(true);
    bridge
      .invoke('quicksell/sell', { dbItemIds: sellable.map((line) => line.dbItemId), expectedCents: quote.totalCents })
      .then((result) => {
        onSold(
          t('qs.sold')
            .replace('{n}', String(result.soldCount))
            .replace('{total}', formatMoney(result.totalCents, result.money)),
        );
        onClose();
      })
      .catch((reason: unknown) => {
        const message = reason instanceof Error ? reason.message : String(reason);
        setError(message);
        onError(message);
        // The offer may have moved (or an item gone): show the new one.
        ask();
      })
      .finally(() => setSelling(false));
  };

  const title =
    items.length === 1 && items[0]
      ? t('qs.title.one').replace('{name}', items[0].name)
      : t('qs.title.many').replace('{n}', String(items.length));

  return (
    <div className="dialog-overlay" role="dialog" aria-modal="true" aria-labelledby="qs-title" onClick={() => !selling && onClose()}>
      <div className="dialog qs" onClick={(event) => event.stopPropagation()}>
        <div className="qs__head">
          <div>
            <p className="overline aftermatch__eyebrow">{t('qs.eyebrow')}</p>
            <h2 id="qs-title" className="qs__title">{title}</h2>
          </div>
          <Button variant="secondary" disabled={selling} onClick={onClose}>{t('am.close')}</Button>
        </div>

        <div className="qs__body">
          {!quote || !money ? (
            <p className="row__meta">{error ?? t('qs.loading')}</p>
          ) : (
            <>
              {!quote.enabled && <p className="notice notice--warning">{t('qs.off')}</p>}
              {error && <p className="notice notice--warning">{error}</p>}
              {batchMode && (
                <p className="notice">
                  {t('qs.batch.note')
                    .replace('{n}', items.length.toLocaleString())
                    .replace('{batches}', String(batches.length))
                    .replace('{size}', String(batchSize))}
                </p>
              )}
              {progress && money && (
                <p className="notice">
                  {t('qs.batch.progress')
                    .replace('{at}', String(progress.at))
                    .replace('{batches}', String(batches.length))
                    .replace('{n}', String(progress.sold))
                    .replace('{total}', formatMoney(progress.cents, money))}
                </p>
              )}

              <div className="qs__rate">
                <div className="qs__meter" aria-hidden="true">
                  <span className="qs__meter-fill" style={{ width: `${quote.freshnessPermille / 10}%` }} />
                </div>
                <p className="row__meta row__meta--wrap">
                  {t('qs.rate').replace('{fresh}', percent(quote.freshnessPermille * 10))}
                  {quote.fullAgainAt > 0 ? ` ${t('qs.rateBack').replace('{when}', formatWhen(quote.fullAgainAt))}` : ''}
                </p>
                {(quote.memberBonusPercent ?? 0) > 0 && (
                  <p className="row__meta row__meta--wrap">
                    {t('qs.memberBonus').replace('{n}', String(quote.memberBonusPercent))}
                  </p>
                )}
                <p className="row__meta row__meta--wrap">
                  {t('qs.explain')
                    .replace('{max}', String(quote.maxPercent))
                    .replace('{min}', String(quote.minPercent))
                    .replace('{days}', String(quote.recoveryDays))}
                </p>
              </div>

              {sellable.length > 0 ? (
                <table className="qs__table">
                  <thead>
                    <tr>
                      <th>{t('qs.col.item')}</th>
                      <th className="qs__num">{t('qs.col.value')}</th>
                      <th className="qs__num">{t('qs.col.rate')}</th>
                      <th className="qs__num">{t('qs.col.get')}</th>
                    </tr>
                  </thead>
                  <tbody>
                    {sellable.map((line) => (
                      <tr key={line.dbItemId}>
                        <td className="qs__name">
                          <span className={`qs__dot card__rarity--${rarityClass(line.item?.rarity ?? '')}`} aria-hidden="true" />
                          <span title={line.itemName}>{line.itemName}</span>
                          {line.item?.wear && <span className="row__meta"> {line.item.wear}</span>}
                        </td>
                        <td className="qs__num">{formatMoney(line.valueCents, money)}</td>
                        <td className="qs__num">{percent(line.rateBp)}%</td>
                        <td className="qs__num qs__get">{formatMoney(line.payoutCents, money)}</td>
                      </tr>
                    ))}
                  </tbody>
                </table>
              ) : (
                <p className="notice notice--warning">{t('qs.none')}</p>
              )}

              {refused.length > 0 && (
                <div className="qs__refused">
                  {sellable.length > 0 && (
                    <p className="row__meta row__meta--wrap">{t('qs.skipped').replace('{n}', String(refused.length))}</p>
                  )}
                  <ul>
                    {refused.map((line) => (
                      <li key={line.dbItemId} className="row__meta row__meta--wrap">
                        <strong>{line.itemName || `#${line.dbItemId}`}</strong>: {line.reason}
                      </li>
                    ))}
                  </ul>
                </div>
              )}

              {sellable.length > 0 && (
                <div className="qs__summary">
                  <p className="qs__total">{t('qs.total').replace('{total}', formatMoney(quote.totalCents, money))}</p>
                  {quote.poolCents > 0 && (
                    <p className="row__meta row__meta--wrap">
                      {t('qs.pool')
                        .replace('{pool}', formatMoney(quote.poolCents, money))
                        .replace('{percent}', String(quote.poolPercent))}
                    </p>
                  )}
                  <p className="row__meta row__meta--wrap">
                    {t('qs.after').replace('{fresh}', percent(quote.freshnessAfterPermille * 10))}
                  </p>
                </div>
              )}
            </>
          )}
        </div>

        <div className="qs__foot">
          <span className="qs__spacer" />
          {selling && batchMode ? (
            <Button
              variant="secondary"
              disabled={stopAsked}
              onClick={() => {
                stopRef.current = true;
                setStopAsked(true);
              }}
            >
              {t('qs.batch.stop')}
            </Button>
          ) : (
            <Button variant="secondary" disabled={selling} onClick={onClose}>{t('common.cancel')}</Button>
          )}
          <ConfirmButton
            variant="primary"
            armedLabel={t('qs.armed')}
            disabled={busy || selling || !quote || !quote.enabled || (!batchMode && sellable.length === 0)}
            onConfirm={sell}
          >
            {selling
              ? t('qs.selling')
              : batchMode
                ? t('qs.batch.sellAll').replace('{n}', items.length.toLocaleString())
                : quote && money
                  ? t('qs.sell').replace('{total}', formatMoney(quote.totalCents, money))
                  : t('qs.eyebrow')}
          </ConfirmButton>
        </div>
      </div>
    </div>
  );
}
