// Too many items to play, and selling down.

import { useCallback, useEffect, useRef, useState } from 'react';
import { createPortal } from 'react-dom';

import { Button } from './Button';
import { bridge } from '../bridge/bridge';
import type { BridgeStatus, CommandResult } from '../bridge/types';
import { useT } from '../i18n/i18n';
import { formatMoney } from '../money';
import './TooManyItemsDialog.css';

export type GameItemLimit = CommandResult<'inventory/game-limit'>;
type LimitQuote = CommandResult<'inventory/limit-quote'>;

/**
 * Asks the launcher whether this player's main inventory is within the limit
 * (6 Dec 2026, item_limits.hpp: 10,000 items, storage unit contents and keys
 * not counted).
 *
 * Answers the limit when the player is OVER it, so the page shows the pop-up
 * and sends nothing; null when they are fine, or when the launcher core is
 * older and does not know the command (it then refuses the search or the
 * start itself, so nothing is lost by carrying on).
 */
export function checkGameItemLimit(): Promise<GameItemLimit | null> {
  return bridge
    .invoke('inventory/game-limit')
    .then((answer) => (answer.over ? answer : null))
    .catch(() => null);
}

interface TooManyItemsDialogProps {
  limit: GameItemLimit;
  /** Opens the Inventory page. */
  onInventory: () => void;
  onClose: () => void;
}

type Selling =
  | { phase: 'idle' }
  | { phase: 'confirm' }
  | { phase: 'selling'; sold: number; cents: number }
  | { phase: 'finished'; sold: number; cents: number; count: number }
  | { phase: 'failed'; sold: number; cents: number; error: string };

/**
 * The "inventory over the limit" window (6 Dec 2026). Shown once after
 * signing in while over, and instead of a search or a game start. A player
 * over the limit cannot play, buy or receive items (match drops are paid to
 * their wallet instead) until they are back at the limit. One button quick
 * sells their cheapest items, at the normal quick sell rates, until they are.
 */
export function TooManyItemsDialog({ limit, onInventory, onClose }: TooManyItemsDialogProps) {
  const t = useT();
  const [quote, setQuote] = useState<LimitQuote | null>(null);
  const [quoteError, setQuoteError] = useState<string | null>(null);
  const [selling, setSelling] = useState<Selling>({ phase: 'idle' });
  const stopRef = useRef(false);

  useEffect(() => {
    let cancelled = false;
    bridge
      .invoke('inventory/limit-quote')
      .then((answer) => {
        if (!cancelled) setQuote(answer);
      })
      .catch((reason: unknown) => {
        if (!cancelled) setQuoteError(reason instanceof Error ? reason.message : String(reason));
      });
    return () => {
      cancelled = true;
      stopRef.current = true;
    };
  }, []);

  const busy = selling.phase === 'selling';
  const close = useCallback(() => {
    if (!busy) onClose();
  }, [busy, onClose]);

  // Escape closes, like every other window in the launcher (not mid-sale).
  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === 'Escape') close();
    };
    document.addEventListener('keydown', onKeyDown);
    return () => document.removeEventListener('keydown', onKeyDown);
  }, [close]);

  // Part by part (up to 1,000 items a call) until the host says done.
  const sell = useCallback(async () => {
    let sold = 0;
    let cents = 0;
    let count = limit.count;
    setSelling({ phase: 'selling', sold, cents });
    try {
      for (let rounds = 0; rounds < 1000 && !stopRef.current; rounds += 1) {
        const part = await bridge.invoke('inventory/limit-sell');
        sold += part.soldCount;
        cents += part.totalCents;
        count = part.count;
        setSelling({ phase: 'selling', sold, cents });
        if (part.done || part.nothingLeftToSell) break;
      }
      setSelling({ phase: 'finished', sold, cents, count });
    } catch (reason: unknown) {
      setSelling({ phase: 'failed', sold, cents, error: reason instanceof Error ? reason.message : String(reason) });
    }
  }, [limit.count]);

  const most = limit.limit.toLocaleString();
  const over = Math.max(0, limit.count - limit.limit).toLocaleString();
  const money = quote?.money;
  const fmt = (value: number) => (money ? formatMoney(value, money) : '');

  let sellPart: JSX.Element | null = null;
  if (selling.phase === 'selling') {
    sellPart = (
      <p className="items-limit__progress" role="status">
        {t('itemLimit.selling')
          .replace('{done}', selling.sold.toLocaleString())
          .replace('{n}', (quote?.sellCount ?? 0).toLocaleString())
          .replace('{total}', fmt(selling.cents))}
      </p>
    );
  } else if (selling.phase === 'finished') {
    const stillOver = selling.count > limit.limit;
    sellPart = (
      <p className={`items-limit__progress${stillOver ? '' : ' items-limit__progress--done'}`} role="status">
        {(stillOver ? t('itemLimit.doneShort') : t('itemLimit.done'))
          .replace('{done}', selling.sold.toLocaleString())
          .replace('{total}', fmt(selling.cents))
          .replace('{c}', selling.count.toLocaleString())}
      </p>
    );
  } else if (selling.phase === 'failed') {
    sellPart = (
      <p className="notice notice--warning" role="alert">
        {selling.sold > 0
          ? t('itemLimit.failedPart')
              .replace('{done}', selling.sold.toLocaleString())
              .replace('{total}', fmt(selling.cents))
              .replace('{error}', selling.error)
          : selling.error}
      </p>
    );
  } else if (quoteError) {
    sellPart = <p className="notice notice--warning">{quoteError}</p>;
  } else if (!quote) {
    sellPart = <p className="items-limit__how">{t('itemLimit.loading')}</p>;
  } else if (quote.over && quote.sellCount > 0) {
    sellPart = (
      <div className="items-limit__sell">
        <p className="items-limit__body">
          {t('itemLimit.sellAbout')
            .replace('{n}', quote.sellCount.toLocaleString())
            .replace('{total}', fmt(quote.totalCents))}
        </p>
        {quote.shortBy > 0 && (
          <p className="items-limit__how">{t('itemLimit.sellShort').replace('{k}', quote.shortBy.toLocaleString())}</p>
        )}
        {selling.phase === 'confirm' && (
          <p className="notice notice--warning">{t('itemLimit.confirmText').replace('{n}', quote.sellCount.toLocaleString())}</p>
        )}
      </div>
    );
  } else if (quote.over) {
    sellPart = <p className="items-limit__how">{t('itemLimit.cantSell')}</p>;
  }

  const canSell = quote !== null && quote.over && quote.sellCount > 0 && quote.enabled;
  const finished = selling.phase === 'finished' || selling.phase === 'failed';

  return createPortal(
    <div
      className="items-limit-modal"
      role="dialog"
      aria-modal="true"
      aria-labelledby="items-limit-title"
      onClick={(event) => {
        if (event.target === event.currentTarget) close();
      }}
    >
      <div className="items-limit-modal__card">
        <h2 id="items-limit-title" className="items-limit__title">
          {t('itemLimit.title')}
        </h2>
        <p className="items-limit__count">
          <span className="items-limit__number">{limit.count.toLocaleString()}</span>
          <span className="items-limit__of">{t('itemLimit.of').replace('{m}', most)}</span>
        </p>
        <p className="items-limit__body">{t('itemLimit.body').replace('{m}', most).replace('{n}', over)}</p>
        <p className="items-limit__how">{t('itemLimit.how')}</p>
        {sellPart}
        <div className="items-limit__actions">
          {canSell && !finished && selling.phase !== 'confirm' && (
            <Button variant="primary" onClick={() => setSelling({ phase: 'confirm' })} disabled={busy}>
              {t('itemLimit.sell').replace('{n}', (quote?.sellCount ?? 0).toLocaleString())}
            </Button>
          )}
          {selling.phase === 'confirm' && (
            <>
              <Button variant="primary" onClick={() => void sell()}>
                {t('itemLimit.confirm')}
              </Button>
              <Button variant="secondary" onClick={() => setSelling({ phase: 'idle' })}>
                {t('itemLimit.back')}
              </Button>
            </>
          )}
          {selling.phase !== 'confirm' && (
            <>
              <Button variant={canSell && !finished ? 'secondary' : 'primary'} onClick={onInventory} disabled={busy}>
                {t('itemLimit.inventory')}
              </Button>
              <Button variant="secondary" onClick={close} disabled={busy}>
                {t('itemLimit.close')}
              </Button>
            </>
          )}
        </div>
      </div>
    </div>,
    document.body,
  );
}

interface InventoryLimitWarningProps {
  status: BridgeStatus;
  onInventory: () => void;
}

/**
 * The sign-in warning (6 Dec 2026). Checks once the launcher is ready, and
 * shows the window above if the player is over the limit. Closed, it stays
 * away for the rest of this launcher session; Find Match and Start Game still
 * show it again, since those are refused while over.
 */
export function InventoryLimitWarning({ status, onInventory }: InventoryLimitWarningProps) {
  const [limit, setLimit] = useState<GameItemLimit | null>(null);
  const shownRef = useRef(false);

  useEffect(() => {
    if (status !== 'ready' || shownRef.current) return undefined;
    let cancelled = false;
    // A moment after sign-in, so the inventory has loaded from the host.
    const timer = window.setTimeout(() => {
      checkGameItemLimit().then((over) => {
        if (cancelled || shownRef.current || !over) return;
        shownRef.current = true;
        setLimit(over);
      });
    }, 4000);
    return () => {
      cancelled = true;
      window.clearTimeout(timer);
    };
  }, [status]);

  if (!limit) return null;
  return (
    <TooManyItemsDialog
      limit={limit}
      onInventory={() => {
        setLimit(null);
        onInventory();
      }}
      onClose={() => setLimit(null)}
    />
  );
}
