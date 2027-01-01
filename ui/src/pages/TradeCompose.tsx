import { Fragment, useCallback, useEffect, useMemo, useState } from 'react';
import type { ReactNode } from 'react';

import { Panel } from '../components/Panel';
import { Button } from '../components/Button';
import { ItemCard, cardArtKeys, formatCents } from '../components/ItemCard';
import { ItemFilterBar } from '../components/ItemFilterBar';
import { canInspectItem, useItemInspect } from '../components/itemPreview/useInspect';
import { DEFAULT_ITEM_FILTERS, applyItemFilters } from './itemFilters';
import type { ItemFilters } from './itemFilters';
import { bridge } from '../bridge/bridge';
import { useItemImages } from './inventoryImages';
import { MoneyRead } from '../components/MoneyRead';
import { formatMoney, parseMoney } from '../money';
import type { MoneyFormat, TradeItem } from '../bridge/types';
import { useT } from '../i18n/i18n';
import './TradeCompose.css';

/** The most characters a note may carry; the host counts too. */
export const TRADE_NOTE_MAX = 200;

/**
 * A translated sentence with React nodes (a player link, a bold number) in its
 * {slots}. The sentence stays ONE catalogue string, so each language can put
 * the name or the number wherever its grammar wants it.
 */
export function fillSlots(template: string, slots: Record<string, ReactNode>): ReactNode {
  return template.split(/(\{\w+\})/).map((part, index) => {
    const name = /^\{(\w+)\}$/.exec(part)?.[1];
    return name !== undefined && name in slots ? <Fragment key={index}>{slots[name]}</Fragment> : part;
  });
}

interface TradeComposeProps {
  steamId: string;
  persona: string;
  onClose: () => void;
  /**
   * Items to start with already ticked, by host item id: yours on the giving
   * side, theirs on the receiving side. Used by the Looking-for board ("Send
   * offer" for one item) and by a counter offer (the original, mirrored). An
   * id that is no longer in the list -- traded away since -- is left out and
   * the notice line says so; the composer never opens silently short.
   */
  preselectGive?: number[];
  preselectReceive?: number[];
  /** Cash to start with, in US cents, on each side. */
  initialGiveCents?: number;
  initialReceiveCents?: number;
  initialNote?: string;
  /**
   * Set when this offer is a COUNTER to one you received: the trade id of the
   * original. The host resolves the original as "countered" in the same
   * transaction that creates this one, so the items it reserved are free to
   * appear here -- and usually do, on the other side.
   */
  counterOf?: string;
}

/**
 * Ported from GraphicalClient::draw_trade -- the offer composer.
 *
 * Both inventories side by side, pick what each side gives, watch the totals.
 * Ownership is re-checked when the trade EXECUTES, not when it is composed, so
 * the totals here are a guide and the host is the authority. That is why the
 * send button reports whatever the host says rather than pre-judging it.
 *
 * Items are named by database id throughout: a trade names items in the shared
 * inventory, and a local id means nothing to the other side.
 *
 * MONEY works the same way as an item, and for the same reason. Either side
 * may put cash in; nothing is taken from a wallet here, and the balances move
 * -- atomically, with the items -- only when the offer is accepted. So the
 * wallet shown here is a ceiling on what you may PROMISE rather than a running
 * balance, and a cancelled offer has nothing to give back.
 *
 * Items are drawn with the same card the backpack uses. They used to be 46x32
 * chips, which could not show a float, a pattern or a sticker -- so the one
 * screen where knowing exactly WHICH item you are looking at decides whether
 * you have been cheated was the screen that described an item least.
 */

/**
 * Until trade/mine has answered, the page has no display currency. The money
 * field is parsed as US dollars in that window -- which is what the wallet is
 * denominated in -- and an amount typed before the currency lands is held as
 * "not yet" (see moneyBad below) rather than sent under the wrong symbol.
 */
const USD: MoneyFormat = { code: 'USD', symbol: '$', rateFromUsd: 1, decimals: 2 };

/**
 * One side's items, loaded once.
 *
 * Keeps the WHOLE answer rather than plucking `items` out of it, because
 * trade/mine also carries your wallet and asking a second time for it would be
 * a second pass over the same inventory -- and two answers that could disagree
 * about what you can afford.
 *
 * A null result is "still loading"; an empty items array is "nothing to
 * trade". The page draws different words for each, so they cannot share a
 * value.
 */
function useSide<T extends { items: TradeItem[] }>(load: () => Promise<T>, deps: unknown[]) {
  const [result, setResult] = useState<T | null>(null);
  const [error, setError] = useState<string | null>(null);

  useEffect(() => {
    let cancelled = false;
    setResult(null);
    setError(null);
    load()
      .then((value) => {
        if (!cancelled) setResult(value);
      })
      .catch((reason: unknown) => {
        if (!cancelled) setError(reason instanceof Error ? reason.message : String(reason));
      });
    return () => {
      cancelled = true;
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, deps);

  return { items: result === null ? null : result.items, result, error };
}

function Side({
  title,
  items,
  error,
  filter,
  onFilter,
  selected,
  onToggle,
  images,
  tone,
  money,
  onMoney,
  moneyLabel,
  moneyHint,
  moneyBad,
  currency,
  onInspect,
}: {
  title: string;
  items: TradeItem[] | null;
  error: string | null;
  filter: ItemFilters;
  onFilter: (value: ItemFilters) => void;
  selected: ReadonlySet<number>;
  onToggle: (dbItemId: number) => void;
  images: Map<string, string>;
  tone: 'mine' | 'theirs';
  money: string;
  onMoney: (value: string) => void;
  moneyLabel: string;
  moneyHint: string;
  moneyBad: boolean;
  /** The display currency the amounts on this side are written in. */
  currency: MoneyFormat | null;
  /** Opens the 3D preview of one of the cards; sits beside the pick, not in it. */
  onInspect: (item: TradeItem) => void;
}) {
  const t = useT();
  // M39: the same search / sort / type / rarity as the public inventory page.
  const shown = useMemo(() => (items === null ? [] : applyItemFilters(items, filter)), [items, filter]);

  // A storage unit is worth what is inside it, and offering one offers all of
  // it -- so the running total counts the contents, the way the inventory
  // grid's own total does. A unit still pricing its contents counts what is
  // settled; the card itself says "pricing…" until it is not.
  const total = useMemo(
    () =>
      (items ?? [])
        .filter((item) => selected.has(item.dbItemId))
        .reduce((sum, item) => sum + (item.priceCents ?? 0) + (item.storedValueCents ?? 0), 0),
    [items, selected],
  );

  return (
    // The running count sits UNDER the title (8 Oct 2026). Beside it, it
    // squeezed "You want from <name>" onto two lines once something was
    // picked, and that side's filters dropped lower than the other side's.
    <Panel
      title={title}
      className={`side side--${tone}`}
      subtitle={
        t('trd.compose.selected').replace('{n}', String(selected.size)) +
        (total > 0 ? ` · ${formatCents(total, currency)}` : '')
      }
    >
      <div className="side__controls">
        <ItemFilterBar value={filter} onChange={onFilter} variant="compact" placeholder={t('trd.compose.filterPlaceholder')} />
        {/* Money sits with this side's own controls rather than down by the
            send button, because it belongs to a SIDE: "you give $5" is a fact
            about your half of the trade in the same way the items are. */}
        <label className="side__money">
          <span className="overline side__money-label">{moneyLabel}</span>
          <span className={`side__money-field${moneyBad ? ' side__money-field--bad' : ''}`}>
            <span className="side__money-mark" aria-hidden="true">
              {currency?.symbol ?? '$'}
            </span>
            <input
              className="field side__money-input"
              type="text"
              inputMode="decimal"
              value={money}
              placeholder="0.00"
              spellCheck={false}
              autoComplete="off"
              aria-label={moneyLabel}
              onChange={(event) => onMoney(event.target.value)}
            />
          </span>
          <span className={`side__money-hint${moneyBad ? ' side__money-hint--bad' : ''}`}>
            {moneyHint}
          </span>
          <MoneyRead text={money} format={currency ?? USD} />
        </label>
      </div>

      {error ? (
        <p className="notice notice--warning">{error}</p>
      ) : items === null ? (
        <p className="empty-state__detail">{t('trd.compose.loadingItems')}</p>
      ) : shown.length === 0 ? (
        <p className="empty-state__detail">
          {items.length === 0 ? t('trd.compose.noItems') : t('trd.compose.noMatch')}
        </p>
      ) : (
        <div className="side__items card-grid card-grid--compact">
          {shown.map((item) => (
            <ItemCard
              key={item.dbItemId}
              item={item}
              images={images}
              selected={selected.has(item.dbItemId)}
              onToggle={() => onToggle(item.dbItemId)}
              onInspect={canInspectItem(item) ? () => onInspect(item) : undefined}
            />
          ))}
        </div>
      )}
    </Panel>
  );
}

export function TradeCompose({
  steamId,
  persona,
  onClose,
  preselectGive,
  preselectReceive,
  initialGiveCents = 0,
  initialReceiveCents = 0,
  initialNote = '',
  counterOf,
}: TradeComposeProps) {
  const t = useT();
  const { images, request } = useItemImages();
  // Who the sentences name. The Steam id when they have no display name, as
  // the title always did: every sentence below has a {name} in it, and a
  // pronoun cannot stand in for one in every language.
  const who = persona || steamId;

  const mine = useSide(() => bridge.invoke('trade/mine'), [steamId]);
  const theirs = useSide(() => bridge.invoke('trade/partner', { steamId }), [steamId]);

  const [give, setGive] = useState<ReadonlySet<number>>(new Set());
  const [receive, setReceive] = useState<ReadonlySet<number>>(new Set());
  const { inspect, element: inspector } = useItemInspect();
  const [myFilter, setMyFilter] = useState<ItemFilters>(DEFAULT_ITEM_FILTERS);
  const [theirFilter, setTheirFilter] = useState<ItemFilters>(DEFAULT_ITEM_FILTERS);
  const [giveMoney, setGiveMoney] = useState('');
  const [receiveMoney, setReceiveMoney] = useState('');
  const [note, setNote] = useState(initialNote.slice(0, TRADE_NOTE_MAX));
  const [busy, setBusy] = useState(false);
  const [notice, setNotice] = useState<string | null>(null);
  const [sent, setSent] = useState(false);
  // Whether the pre-ticked items and cash have been applied. Once, when the
  // lists land; a later refresh of the same lists must not re-tick what the
  // player has since unticked.
  const [seeded, setSeeded] = useState({ give: false, receive: false, money: false });

  // Straight out of the answer that listed your items, so the ceiling on the
  // cash field and the items beside it came from one read of one inventory.
  // null until it lands, or if the call failed -- and a null ceiling is no
  // ceiling, which costs nothing: the host re-checks the balance either way.
  const walletCents = mine.result?.walletCents ?? null;
  // The display currency, from the same answer. Both sides are drawn by one
  // launcher with one setting, so the partner's items are written in it too.
  const currency = mine.result?.money ?? theirs.result?.money ?? null;

  useEffect(() => {
    // Item art AND one key per applied sticker -- what a card actually draws.
    const keys = [...(mine.items ?? []), ...(theirs.items ?? [])].flatMap(cardArtKeys);
    if (keys.length > 0) request(keys);
  }, [mine.items, theirs.items, request]);

  // Seed one side from its preselect list the first time its items land.
  // Anything asked for that is not in the list is reported, not dropped
  // quietly: on a counter that means "they no longer have it" and the player
  // should know before they send.
  useEffect(() => {
    if (seeded.give || mine.items === null) return;
    setSeeded((previous) => ({ ...previous, give: true }));
    if (!preselectGive || preselectGive.length === 0) return;
    const present = new Set(mine.items.map((item) => item.dbItemId));
    const kept = preselectGive.filter((id) => present.has(id));
    setGive(new Set(kept));
    if (kept.length < preselectGive.length) {
      setNotice(t('trd.compose.missingMine').replace('{n}', String(preselectGive.length - kept.length)));
    }
  }, [mine.items, preselectGive, seeded.give, t]);

  useEffect(() => {
    if (seeded.receive || theirs.items === null) return;
    setSeeded((previous) => ({ ...previous, receive: true }));
    if (!preselectReceive || preselectReceive.length === 0) return;
    const present = new Set(theirs.items.map((item) => item.dbItemId));
    const kept = preselectReceive.filter((id) => present.has(id));
    setReceive(new Set(kept));
    if (kept.length < preselectReceive.length) {
      setNotice(
        t('trd.compose.missingTheirs')
          .replace('{name}', who)
          .replace('{n}', String(preselectReceive.length - kept.length)),
      );
    }
  }, [theirs.items, preselectReceive, seeded.receive, who, t]);

  // The cash lines, once the display currency is known: written the way the
  // launcher prints money, minus the symbol the field already shows.
  useEffect(() => {
    if (seeded.money || currency === null) return;
    setSeeded((previous) => ({ ...previous, money: true }));
    const plain = (cents: number) => {
      const text = formatMoney(cents, currency);
      return text.startsWith(currency.symbol) ? text.slice(currency.symbol.length) : text;
    };
    if (initialGiveCents > 0) setGiveMoney(plain(initialGiveCents));
    if (initialReceiveCents > 0) setReceiveMoney(plain(initialReceiveCents));
  }, [currency, initialGiveCents, initialReceiveCents, seeded.money]);

  // Typed in the display currency, held as wallet cents: the host takes cents
  // and the conversion is the launcher's own rate, mirrored in money.ts.
  const giveCents = parseMoney(giveMoney, currency ?? USD);
  const receiveCents = parseMoney(receiveMoney, currency ?? USD);
  // An amount typed before the currency has landed is not wrong, but it is
  // not yet known to be right either: hold it until it can be read back.
  const currencyPending = currency === null;
  const giveBad =
    giveCents === null ||
    (currencyPending && giveCents > 0) ||
    (walletCents !== null && giveCents > walletCents);
  const receiveBad = receiveCents === null || (currencyPending && receiveCents > 0);

  const toggle = useCallback(
    (setter: (updater: (previous: ReadonlySet<number>) => ReadonlySet<number>) => void) =>
      (dbItemId: number) => {
        setNotice(null);
        setter((previous) => {
          const next = new Set(previous);
          if (!next.delete(dbItemId)) next.add(dbItemId);
          return next;
        });
      },
    [],
  );

  // Whether a storage unit is on either side -- the composer drew the cards,
  // so it knows. Only chooses the verb the launcher asks the host with; the
  // host expands units itself (see the trade/create contract).
  const carriesUnits = useMemo(() => {
    const isUnit = (item: TradeItem) => item.storedCount !== undefined;
    return (
      (mine.items ?? []).some((item) => give.has(item.dbItemId) && isUnit(item)) ||
      (theirs.items ?? []).some((item) => receive.has(item.dbItemId) && isUnit(item))
    );
  }, [mine.items, theirs.items, give, receive]);

  // Sends the offer.
  const send = useCallback(() => {
    if (giveCents === null || receiveCents === null) return;
    setBusy(true);
    setNotice(null);
    bridge
      .invoke('trade/create', {
        steamId,
        give: [...give],
        receive: [...receive],
        giveCents,
        receiveCents,
        carriesUnits,
        note: note.trim(),
        counterOf,
      })
      .then((result) => {
        setNotice(result.message);
        setSent(true);
      })
      .catch((reason: unknown) => {
        setNotice(reason instanceof Error ? reason.message : String(reason));
      })
      .finally(() => setBusy(false));
  }, [steamId, give, receive, giveCents, receiveCents, carriesUnits, note, counterOf]);

  const countering = counterOf !== undefined && counterOf !== '';

  const nothingOffered =
    give.size === 0 && receive.size === 0 && (giveCents ?? 0) === 0 && (receiveCents ?? 0) === 0;

  return (
    <>
      <Panel
        title={t(countering ? 'trd.compose.counterTitle' : 'trd.tradeWith').replace('{name}', who)}
        subtitle={
          countering
            ? t('trd.compose.counterSubtitle')
            : t('trd.compose.subtitle')
        }
        actions={<Button onClick={onClose}>{t('trd.back')}</Button>}
      >
        {sent ? (
          <div className="empty-state">
            <p className="overline empty-state__title">{t(countering ? 'trd.compose.counterSent' : 'trd.compose.sent')}</p>
            <p className="empty-state__detail">{t('trd.compose.sentDetail').replace('{name}', who)}</p>
          </div>
        ) : (
          <div className="compose__send">
            <span className="compose__summary">
              {fillSlots(t('trd.compose.summary'), {
                give: (
                  <>
                    <strong>{give.size}</strong>
                    {(giveCents ?? 0) > 0 && (
                      <>
                        {' + '}
                        <strong className="compose__money">{formatCents(giveCents ?? 0, currency)}</strong>
                      </>
                    )}
                  </>
                ),
                get: (
                  <>
                    <strong>{receive.size}</strong>
                    {(receiveCents ?? 0) > 0 && (
                      <>
                        {' + '}
                        <strong className="compose__money">{formatCents(receiveCents ?? 0, currency)}</strong>
                      </>
                    )}
                  </>
                ),
              })}
            </span>
            <Button
              variant="primary"
              disabled={busy || nothingOffered || giveBad || receiveBad}
              onClick={send}
            >
              {t(countering ? 'trd.compose.sendCounter' : 'trd.sendOffer')}
            </Button>
          </div>
        )}
        {/* The note: one line they read before the items. Counted, because
            the host counts and a refusal for length after composing an
            offer is the wrong moment to learn the limit. */}
        {!sent && (
          <label className="compose__note">
            <span className="overline compose__note-label">
              {t('trd.compose.noteTo').replace('{name}', who)} <span className="compose__note-count">{note.length}/{TRADE_NOTE_MAX}</span>
            </span>
            <textarea
              className="field compose__note-field"
              value={note}
              maxLength={TRADE_NOTE_MAX}
              rows={2}
              placeholder={t('trd.compose.notePlaceholder')}
              spellCheck={false}
              onChange={(event) => setNote(event.target.value.slice(0, TRADE_NOTE_MAX))}
            />
          </label>
        )}
        {notice && <p className={`notice${sent ? '' : ' notice--warning'}`}>{notice}</p>}
      </Panel>

      {!sent && (
        <div className="compose">
          <Side
            title={t('trd.youGive')}
            items={mine.items}
            error={mine.error}
            filter={myFilter}
            onFilter={setMyFilter}
            selected={give}
            onToggle={toggle(setGive)}
            images={images}
            tone="mine"
            money={giveMoney}
            onMoney={setGiveMoney}
            moneyLabel={t('trd.compose.moneyAdd')}
            moneyHint={
              giveCents === null
                ? t('trd.compose.badAmount')
                : walletCents === null || mine.result === null
                  ? t('trd.compose.walletUnavailable')
                  : giveCents > walletCents
                    ? t('trd.compose.walletShort').replace('{amount}', mine.result.wallet)
                    : t('trd.compose.wallet').replace('{amount}', mine.result.wallet)
            }
            moneyBad={giveBad}
            currency={currency}
            onInspect={inspect}
          />
          <Side
            title={t('trd.compose.wantFrom').replace('{name}', who)}
            items={theirs.items}
            error={theirs.error}
            filter={theirFilter}
            onFilter={setTheirFilter}
            selected={receive}
            onToggle={toggle(setReceive)}
            images={images}
            tone="theirs"
            money={receiveMoney}
            onMoney={setReceiveMoney}
            moneyLabel={t('trd.compose.moneyAsk')}
            moneyHint={
              receiveCents === null
                ? t('trd.compose.badAmount')
                : // Deliberately NOT their balance. What somebody else can pay
                  // is between them and the host, which checks it at the moment
                  // they accept; printing it here would turn every trade screen
                  // into a way to read a stranger's wallet.
                  t('trd.compose.theySee')
            }
            moneyBad={receiveBad}
            currency={currency}
            onInspect={inspect}
          />
        </div>
      )}
      {inspector}
    </>
  );
}
