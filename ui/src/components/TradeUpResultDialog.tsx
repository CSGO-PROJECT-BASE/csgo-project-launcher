import { useEffect, useMemo } from 'react';

import { Button } from './Button';
import { ItemCard, cardArtKeys, rarityClass } from './ItemCard';
import type { CardItem } from './ItemCard';
import { useItemImages } from '../pages/inventoryImages';
import type { InventoryEntry, QuickOpenItem } from '../bridge/types';
import type { TradeUpCost } from './TradeUpPanel';
import { useT } from '../i18n/i18n';
import './AfterMatch.css';
import './TradeUpResultDialog.css';

/**
 * What a contract gave (18 Oct 2026): the item as the inventory's own card,
 * big, in the middle -- not a line in a list. When the grid has already
 * re-read it, the card is the real inventory row (stickers, pattern tier,
 * float medal) with its padlock working; until then it is drawn from the
 * contract's answer, which has everything but the padlock.
 */
export function TradeUpResultDialog({
  item,
  cost,
  entry,
  locking,
  onLock,
  onClose,
}: {
  item: QuickOpenItem;
  /** What the inputs were worth (R2): the result is read against it. */
  cost?: TradeUpCost;
  /** The inventory row for it, once the grid has it. */
  entry: InventoryEntry | null;
  locking: boolean;
  onLock: (itemId: number) => void;
  onClose: () => void;
}) {
  const t = useT();
  const card: CardItem = useMemo(
    () =>
      entry ?? {
        artKey: item.artKey,
        name: item.name,
        rarity: item.rarity,
        statTrak: item.statTrak,
        souvenir: item.souvenir,
        isSkin: item.floatValue !== null,
        wear: item.wear,
        floatValue: item.floatValue,
        pattern: item.pattern ?? null,
        stickers: [],
        priceKnown: true,
        priceCents: item.priceCents,
        price: item.price,
      },
    [entry, item],
  );
  const change =
    cost?.cents && cost.cents > 0 && item.priceCents !== null
      ? ((item.priceCents - cost.cents) / cost.cents) * 100
      : null;
  const { images, request } = useItemImages();
  useEffect(() => {
    const keys = cardArtKeys(card).filter((key) => key !== '');
    if (keys.length > 0) request(keys);
  }, [card, request]);

  useEffect(() => {
    const onKey = (event: KeyboardEvent) => {
      if (event.key === 'Escape' || event.key === 'Enter') onClose();
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, [onClose]);

  return (
    <div className="dialog-overlay" role="dialog" aria-modal="true" aria-labelledby="tu-result-title">
      <div className={`dialog tu-result tu-result--${rarityClass(item.rarity)}`}>
        <div className="tu-result__head">
          <p className="overline aftermatch__eyebrow">{t('tu.result.eyebrow')}</p>
          <h2 id="tu-result-title" className="tu-result__title">{t('tu.result.got')}</h2>
        </div>
        <div className="tu-result__stage">
          <div className="tu-result__card">
            <ItemCard
              item={card}
              images={images}
              busy={locking}
              onLock={entry ? () => onLock(entry.id) : undefined}
            />
          </div>
          {item.from && <p className="row__meta tu-result__from">{t('tu.result.from').replace('{detail}', item.from)}</p>}
          {cost?.text && item.price && (
            <dl className="tu-result__value">
              <div>
                <dt className="overline">{t('tu.result.putIn')}</dt>
                <dd>{cost.text}</dd>
              </div>
              <div>
                <dt className="overline">{t('tu.result.cameOut')}</dt>
                <dd>
                  {item.price}
                  {change !== null && (
                    <span className={`tu-result__change tu-result__change--${change >= 0 ? 'up' : 'down'}`}>
                      {change >= 0 ? '+' : '−'}
                      {Math.abs(change).toFixed(Math.abs(change) >= 100 ? 0 : 1)}%
                    </span>
                  )}
                </dd>
              </div>
            </dl>
          )}
        </div>
        <div className="aftermatch__actions">
          <Button variant="primary" onClick={onClose}>{t('tu.result.again')}</Button>
        </div>
      </div>
    </div>
  );
}
