// NOT USED: a panel for selling or clearing cheap items in one go. No page shows it
// any more, the inventory page has its own.

import { useEffect, useState } from 'react';

import { Button } from './Button';
import { MoneyRead, unitsFormat } from './MoneyRead';
import { bridge } from '../bridge/bridge';
import type { ClearUnderPlan } from '../bridge/types';
import { useT } from '../i18n/i18n';
import { typedUnitsOrNaN } from '../typedMoney';
import './ClearUnderPanel.css';

/**
 * "Clear items under <amount>": the full clear's little brother.
 *
 * The player types an amount in the currency the page is showing; the
 * launcher answers with a dry run -- how many items, worth how much, would
 * go -- and only a second, armed press deletes. The rule the launcher
 * applies, repeated here so the player reads it before pressing anything:
 * an item with NO price (no source has one, or the lookup is still running)
 * is never deleted, whatever the amount. Locked, equipped, cases, storage
 * units and their contents are spared like a normal clear.
 */
export function ClearUnderPanel({
  currency,
  symbol,
  busy,
  pendingPrices,
  onRun,
  onClose,
}: {
  /** The display currency code the page's prices are drawn in. */
  currency: string;
  symbol: string;
  busy: boolean;
  /** How many prices the page is still waiting on (those items are kept). */
  pendingPrices: number;
  /** Runs the real clear through the page's action pipeline. */
  onRun: (run: () => Promise<{ message: string }>) => void;
  onClose: () => void;
}) {
  const t = useT();
  const [amount, setAmount] = useState('');
  const [plan, setPlan] = useState<ClearUnderPlan | null>(null);
  const [planError, setPlanError] = useState<string | null>(null);
  const [armed, setArmed] = useState(false);
  // 7 Oct 2026: which amount and currency the preview on screen was worked
  // out for. After the amount was changed the old preview stayed up until
  // the new one arrived, and the button could be armed and pressed in that
  // gap: it then deleted everything under the NEW amount while still showing
  // the old count. The button now waits for the preview of what is typed.
  const [planFor, setPlanFor] = useState('');

  const value = typedUnitsOrNaN(amount, symbol, currency) ?? 0;
  const valid = Number.isFinite(value) && value > 0;
  const planKey = `${value}|${currency}`;
  const planCurrent = plan !== null && planFor === planKey;

  // The preview follows the typed amount, a beat behind the keystrokes.
  useEffect(() => {
    setArmed(false);
    if (!valid) {
      setPlan(null);
      setPlanError(null);
      return;
    }
    let cancelled = false;
    const timer = window.setTimeout(() => {
      bridge
        .invoke('inventory/clear-under', { max: value, currency, dryRun: true })
        .then((result) => {
          if (!cancelled) {
            setPlan(result);
            setPlanFor(`${value}|${currency}`);
            setPlanError(null);
          }
        })
        .catch((reason: unknown) => {
          if (!cancelled) {
            setPlan(null);
            setPlanError(reason instanceof Error ? reason.message : String(reason));
          }
        });
    }, 350);
    return () => {
      cancelled = true;
      window.clearTimeout(timer);
    };
  }, [valid, value, currency, pendingPrices]);

  const kept = (plan?.keptUnpriced ?? 0) + (plan?.keptPending ?? 0);

  return (
    <div className="clear-under">
      <div className="clear-under__row">
        <label className="clear-under__label" htmlFor="clear-under-amount">
          {t('itm.cu.label')}
        </label>
        <span className="clear-under__field">
          <span className="clear-under__symbol">{symbol}</span>
          <input
            id="clear-under-amount"
            className="field clear-under__input"
            type="text"
            inputMode="decimal"
            placeholder="0.50"
            value={amount}
            autoFocus
            disabled={busy}
            onChange={(event) => setAmount(event.target.value)}
          />
          <span className="clear-under__code">{currency}</span>
        </span>
        <Button
          variant="danger"
          disabled={busy || !valid || !plan || !planCurrent || plan.count === 0}
          onClick={() => {
            if (!armed) {
              setArmed(true);
              return;
            }
            onRun(() => bridge.invoke('inventory/clear-under', { max: value, currency, dryRun: false }));
          }}
        >
          {armed && plan
            ? t('itm.cu.confirmN').replace('{n}', String(plan.count))
            : plan && plan.count > 0
              ? t('itm.cu.deleteN').replace('{n}', String(plan.count))
              : t('itm.cu.delete')}
        </Button>
        <Button disabled={busy} onClick={onClose}>{t('common.cancel')}</Button>
      </div>
      <MoneyRead text={amount} format={unitsFormat(symbol, currency)} />
      {/* Wraps rather than being cut with "..." (8 Oct 2026). */}
      <p className={`clear-under__plan${armed ? ' notice notice--warning' : ' row__meta row__meta--wrap'}`}>
        {planError
          ? planError
          : !valid
            ? t('itm.cu.rule')
            : !plan
              ? t('itm.cu.working')
              : plan.count === 0
                ? kept > 0
                  ? t('itm.cu.nothingKept').replace('{max}', String(plan.max)).replace('{n}', String(kept))
                  : t('itm.cu.nothing').replace('{max}', String(plan.max))
                : t('itm.cu.plan').replace('{n}', String(plan.count)).replace('{value}', String(plan.value)) +
                  (plan.keptUnpriced > 0
                    ? ' ' + t('itm.cu.keptUnpriced').replace('{n}', String(plan.keptUnpriced))
                    : '') +
                  (plan.keptPending > 0
                    ? ' ' + t('itm.cu.keptPending').replace('{n}', String(plan.keptPending))
                    : '')}
      </p>
    </div>
  );
}
