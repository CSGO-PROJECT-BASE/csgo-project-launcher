import { useCallback, useEffect, useState } from 'react';

import { Button } from './Button';
import { QuickOpenInsta, readInstaRules, storeInstaRules } from './QuickOpenInsta';
import { Select } from './Select';
import { bridge } from '../bridge/bridge';
import { useBridgeEvent } from '../bridge/useBridge';
import type { QuickOpenInstaResult, QuickOpenInstaRules, QuickOpenResult, QuickOpenScope } from '../bridge/types';
import { useT } from '../i18n/i18n';
import { rulesToSend } from '../instaPriceLimit';
import './QuickOpenPanel.css';

/**
 * Quick open (5 Oct 2026): the "open every case" row on the Inventory
 * toolbar. Every player has it since 10 Oct 2026 (admin launcher only before).
 *
 * Shaped like ClearUnderPanel: pick a scope, the launcher answers with a dry
 * run (how many containers, of what), and only a second, armed press opens
 * them. The containers go through the host one at a time -- the same
 * `mint_unbox` the game sends -- which for two hundred cases is minutes, far
 * past the 15 seconds a native call is allowed. So the press only STARTS the
 * run: the launcher answers at once, reports each container on
 * inventory.quick-open.progress, and hands the haul over on
 * inventory.quick-open.finished. The PAGE listens for that one (Inventory.tsx),
 * not this row, so the results card still appears when this row has been
 * closed in the meantime; here it only ends the running state. A row opened
 * while a run is already going (the player left and came back) asks
 * `status: true` and picks the run up where it is.
 *
 * What it will NOT touch is written on the row before anything is pressed:
 * locked items, trade-locked items, storage units and their contents. The
 * launcher applies those rules (quick_open_commands.cpp, inventory/quick-open); this
 * only repeats them.
 */
export function QuickOpenPanel({
  busy,
  onError,
  onClose,
  currency,
  symbol,
}: {
  /** The page is doing something else (a delete, a clear): no start meanwhile. */
  busy: boolean;
  /** The display currency, for the insta filter's price box. */
  currency: string;
  symbol: string;
  /** A start was refused. */
  onError: (message: string) => void;
  onClose: () => void;
}) {
  const t = useT();
  const [scope, setScope] = useState<QuickOpenScope>('all');
  const [plan, setPlan] = useState<QuickOpenResult | null>(null);
  const [planError, setPlanError] = useState<string | null>(null);
  const [planning, setPlanning] = useState(false);
  const [armed, setArmed] = useState(false);
  const [running, setRunning] = useState(false);
  const [progress, setProgress] = useState<{
    done: number;
    total: number;
    opened: number;
    name: string;
    insta?: QuickOpenInstaResult;
  } | null>(null);
  // 19 Oct 2026: the insta filter's rules, sent with every start.
  const [insta, setInsta] = useState<QuickOpenInstaRules>(readInstaRules);
  useEffect(() => storeInstaRules(insta), [insta]);
  // Bumped when a run finishes, so the plan is counted again on the new inventory.
  const [generation, setGeneration] = useState(0);

  const scopeOptions = [
    { value: 'all', label: t('itm.qo.scope.all') },
    { value: 'cases', label: t('itm.qo.scope.cases') },
  ];

  // Is a run already going? Asked once when the row opens.
  useEffect(() => {
    let cancelled = false;
    bridge
      .invoke('inventory/quick-open', { status: true })
      .then((result) => {
        if (!cancelled && result.running) setRunning(true);
      })
      .catch(() => {
        /* an older launcher: nothing to pick up */
      });
    return () => {
      cancelled = true;
    };
  }, []);

  // The plan follows the scope, and is re-counted after every run.
  useEffect(() => {
    if (running) return;
    setArmed(false);
    setPlanning(true);
    let cancelled = false;
    bridge
      .invoke('inventory/quick-open', { scope, dryRun: true })
      .then((result) => {
        if (cancelled) return;
        setPlan(result);
        setPlanError(null);
        if (result.running) setRunning(true);
      })
      .catch((reason: unknown) => {
        if (cancelled) return;
        setPlan(null);
        setPlanError(reason instanceof Error ? reason.message : String(reason));
      })
      .finally(() => {
        if (!cancelled) setPlanning(false);
      });
    return () => {
      cancelled = true;
    };
  }, [scope, running, generation]);

  useBridgeEvent(
    'inventory.quick-open.progress',
    useCallback((payload: unknown) => {
      const p = payload as
        | { done?: number; total?: number; opened?: number; name?: string; insta?: QuickOpenInstaResult }
        | undefined;
      if (!p || typeof p.total !== 'number') return;
      setRunning(true);
      setProgress({ done: p.done ?? 0, total: p.total, opened: p.opened ?? 0, name: p.name ?? '', insta: p.insta });
    }, []),
  );
  useBridgeEvent(
    'inventory.quick-open.finished',
    useCallback(() => {
      setRunning(false);
      setProgress(null);
      setGeneration((n) => n + 1);
    }, []),
  );

  // 7 Oct 2026: true from the press until the launcher answers. The button
  // could be armed and pressed again in that gap.
  const [starting, setStarting] = useState(false);
  const start = () => {
    setStarting(true);
    bridge
      .invoke('inventory/quick-open', { scope, dryRun: false, insta: rulesToSend(insta) })
      .then((result) => {
        if (result.started) {
          setRunning(true);
          setProgress({ done: 0, total: result.count, opened: 0, name: '' });
        }
      })
      .catch((reason: unknown) => {
        setArmed(false);
        onError(reason instanceof Error ? reason.message : String(reason));
      })
      .finally(() => setStarting(false));
  };

  const count = plan?.count ?? 0;
  const skipped = plan?.skipped;
  const skippedParts: string[] = [];
  if (skipped?.locked) skippedParts.push(t('itm.qo.skippedLocked').replace('{n}', String(skipped.locked)));
  if (skipped?.tradeLocked) {
    skippedParts.push(t('itm.qo.skippedTradeLocked').replace('{n}', String(skipped.tradeLocked)));
  }
  if (skipped?.unbacked) skippedParts.push(t('itm.qo.skippedUnbacked').replace('{n}', String(skipped.unbacked)));
  if (skipped?.overLimit) skippedParts.push(t('itm.qo.skippedOverLimit').replace('{n}', skipped.overLimit.toLocaleString()));

  // "12x Chroma 3 Case, 3x Antwerp 2022 Legends Sticker Capsule, +4"
  const kinds = plan?.kinds ?? [];
  const shownKinds = kinds.slice(0, 6).map((kind) => `${kind.count}x ${kind.name}`);
  if (kinds.length > 6) shownKinds.push(`+${kinds.length - 6}`);

  const disabled = busy || running || starting;

  return (
    <div className="quick-open">
      <div className="quick-open__row">
        <span className="quick-open__label">{t('itm.qo.title')}</span>
        <Select
          className="quick-open__scope"
          value={scope}
          options={scopeOptions}
          disabled={disabled}
          onChange={(next) => setScope(next as QuickOpenScope)}
        />
        <Button
          variant="primary"
          disabled={disabled || planning || !plan || count === 0}
          onClick={() => {
            if (!armed) {
              setArmed(true);
              return;
            }
            setArmed(false);
            start();
          }}
        >
          {armed && plan
            ? t('itm.qo.confirmN').replace('{n}', String(count))
            : plan && count > 0
              ? t('itm.qo.openN').replace('{n}', String(count))
              : t('itm.qo.open')}
        </Button>
        <Button disabled={busy} onClick={onClose}>{t('common.cancel')}</Button>
      </div>
      {/* Whole sentences, wrapped rather than cut with "..." (8 Oct 2026). */}
      <p className={`quick-open__plan${armed ? ' notice notice--warning' : ' row__meta row__meta--wrap'}`}>
        {running
          ? progress?.insta?.selling
            ? t('itm.qo.insta.selling')
                .replace('{sold}', String(progress.insta.sold))
                .replace('{n}', String(progress.insta.matched))
            : progress
            ? t('itm.qo.progress')
                .replace('{done}', String(Math.min(progress.done + 1, progress.total)))
                .replace('{total}', String(progress.total)) + (progress.name ? ` ${progress.name}` : '')
            : t('itm.qo.planning')
          : planError
            ? planError
            : planning && !plan
              ? t('itm.qo.planning')
              : plan
                ? count === 0
                  ? t('itm.qo.nothing')
                  : `${plan.message} ${shownKinds.join(', ')}${
                      plan.casesValue ? ` ${t('itm.qo.planWorth').replace('{value}', plan.casesValue)}` : ''
                    }`
                : t('itm.qo.planning')}
        {!running && skippedParts.length > 0 && (
          <span className="quick-open__skipped">
            {' '}
            {t('itm.qo.leftAlone').replace('{detail}', skippedParts.join(', '))}
          </span>
        )}
      </p>
      {running && progress && progress.total > 0 && (
        <progress className="quick-open__bar" max={progress.total} value={progress.done} />
      )}
      <QuickOpenInsta
        rules={insta}
        onChange={setInsta}
        currency={currency}
        symbol={symbol}
        disabled={running || starting}
      />
      <p className="quick-open__hint row__meta row__meta--wrap">{t('itm.qo.hint')}</p>
    </div>
  );
}
