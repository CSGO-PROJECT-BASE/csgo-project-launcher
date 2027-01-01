// Offers in, sent and past, settings and Looking for.

import { useCallback, useEffect, useMemo, useRef, useState } from 'react';

import { Panel } from '../components/Panel';
import { Avatar } from '../components/Avatar';
import { PlayerLink } from '../components/PlayerLink';
import { Presence } from '../components/Presence';
import { Button } from '../components/Button';
import { Select } from '../components/Select';
import { ItemCard, cardArtKeys, formatCents } from '../components/ItemCard';
import { StorageUnitContents } from '../components/StorageUnitPopover';
import { canInspectItem, useItemInspect } from '../components/itemPreview/useInspect';
import { bridge } from '../bridge/bridge';
import { useFriends, useTrades } from '../bridge/useBridge';
import { useItemImages } from './inventoryImages';
import { TradeCompose, fillSlots } from './TradeCompose';
import { useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import { WEAR_BUCKETS, wearNamesForT, wearRange } from '../wear';
import type { WearBucket } from '../wear';
import type {
  BlockedPlayer,
  BridgeStatus,
  CatalogDefinition,
  MoneyFormat,
  PlayerMatch,
  TradeItem,
  TradeOffer,
  TradeWant,
  TradeWantMatch,
} from '../bridge/types';
import './TradeCenter.css';

interface TradeCenterProps {
  status: BridgeStatus;
  /**
   * One offer to scroll to and mark, or undefined for the plain list.
   *
   * Set when the player arrived here by pressing View on a trade
   * notification. A panel with six pending offers in it is not an answer to
   * "look at THIS one", and making them hunt for it is how the notification
   * stops being worth pressing.
   *
   * An id that is not in the list is not an error: the offer may have been
   * accepted or withdrawn between the notification being drawn and the click.
   * The list simply renders with nothing marked.
   */
  focusTradeId?: string;
}

/**
 * The Trades page (overhauled 2026-09-14).
 *
 * Four tabs -- Received, Sent, History, Looking for -- and a settings strip
 * (who may send you offers, the reverse Looking-for view, the players you
 * blocked). Trading is not gated on friendship; any registered player works.
 *
 * Every rule lives on the community host: an offer expires there, a block is
 * enforced there, a not-for-trade mark is refused there. This page draws the
 * countdown, hides what the host would refuse, and asks one more time before
 * an Accept -- the one button on the page that moves items and money.
 *
 * An offer can carry MONEY as well as items. It is drawn as its own tile
 * beside the items rather than folded into the totals, because the two are
 * different kinds of number: the item figure is what a price sheet reckons a
 * skin is worth and moves as lookups land, while the cash is an exact amount
 * that will leave a wallet. Nothing is held while an offer is pending -- both
 * wallets move at the instant it is accepted, or not at all.
 */

type TradeTab = 'new' | 'received' | 'sent' | 'history' | 'looking';

/** cs::TradeRow::status, in the words a player would use. */
const STATUS_LABELS: Record<number, MessageKey> = {
  1: 'trd.status.completed',
  2: 'trd.status.cancelled',
  3: 'trd.status.declined',
  4: 'trd.status.expired',
  5: 'trd.status.countered',
};

/** Option lists hold catalogue keys; the label is translated when drawn. */
interface KeyedOption {
  value: string;
  label: MessageKey;
}

function translateOptions(options: KeyedOption[], t: (key: MessageKey) => string) {
  return options.map((option) => ({ value: option.value, label: t(option.label) }));
}

const HISTORY_FILTERS: KeyedOption[] = [
  { value: 'all', label: 'trd.filter.all' },
  { value: '1', label: 'trd.status.completed' },
  { value: '2', label: 'trd.status.cancelled' },
  { value: '3', label: 'trd.status.declined' },
  { value: '4', label: 'trd.status.expired' },
  { value: '5', label: 'trd.status.countered' },
];

const OFFERS_FROM_OPTIONS: KeyedOption[] = [
  { value: '0', label: 'trd.offersFrom.anyone' },
  { value: '1', label: 'trd.offersFrom.friends' },
  { value: '2', label: 'trd.offersFrom.nobody' },
];

const STATTRAK_OPTIONS: KeyedOption[] = [
  { value: '-1', label: 'trd.statTrak.any' },
  { value: '1', label: 'trd.statTrak.only' },
  { value: '0', label: 'trd.statTrak.none' },
];

/** The full wear names, for the bucket buttons' tooltips. */
const WEAR_NAMES: Record<WearBucket['id'], MessageKey> = {
  FN: 'trd.wear.fn',
  MW: 'trd.wear.mw',
  FT: 'trd.wear.ft',
  WW: 'trd.wear.ww',
  BS: 'trd.wear.bs',
};

/**
 * The wears a Looking-for entry covers, by their full names ("Factory New,
 * Minimal Wear") since 8 Oct 2026 -- "FN · MW" is shorthand most players
 * do not read.
 */
function wearText(min: number, max: number, t: (key: MessageKey) => string): string {
  return wearNamesForT(min, max, t);
}

function formatWhen(seconds: number): string {
  if (!seconds) return '';
  return new Date(seconds * 1000).toLocaleDateString(undefined, {
    day: 'numeric',
    month: 'short',
    year: 'numeric',
  });
}

/**
 * Seconds since the epoch, re-read once a minute for the whole page: one
 * interval, however many cards are showing a countdown.
 */
function useNow(): number {
  const [now, setNow] = useState(() => Math.floor(Date.now() / 1000));
  useEffect(() => {
    const timer = window.setInterval(() => setNow(Math.floor(Date.now() / 1000)), 60_000);
    return () => window.clearInterval(timer);
  }, []);
  return now;
}

/** "6d 23h", "3h 12m", "12m" -- or null once it has passed. */
function formatRemaining(expiresAt: number, now: number, t: (key: MessageKey) => string): string | null {
  const left = expiresAt - now;
  if (left <= 0) return null;
  const days = Math.floor(left / 86_400);
  const hours = Math.floor((left % 86_400) / 3_600);
  const minutes = Math.floor((left % 3_600) / 60);
  const d = t('time.daysShort');
  const h = t('time.hoursShort');
  const m = t('time.minutesShort');
  if (days > 0) return `${days}${d} ${hours}${h}`;
  if (hours > 0) return `${hours}${h} ${minutes}${m}`;
  return `${Math.max(minutes, 1)}${m}`;
}

/**
 * The money on one side of an offer, as a tile the size of a card.
 *
 * A tile rather than a line of text, and it sits in the same row as the items,
 * because money in a trade IS one of the things being handed over. Putting it
 * in the header would have made "you give" mean the items and the amount above
 * them mean something the eye has to reassemble.
 */
function MoneyTile({ amount }: { amount: string }) {
  const t = useT();
  return (
    <div className="offer__money" title={t('trd.money.hint')}>
      <span className="overline offer__money-label">{t('trd.money')}</span>
      <span className="offer__money-amount">{amount}</span>
    </div>
  );
}

/**
 * Every art key one side of an offer draws: its cards, and the cards INSIDE
 * any storage unit on it, which are drawn the moment the unit is expanded.
 */
function offerArtKeys(items: TradeItem[]): string[] {
  return items.flatMap((item) => [...cardArtKeys(item), ...(item.contents ?? []).flatMap(cardArtKeys)]);
}

/**
 * A storage unit on an offer: its card, and under it what it HELD when the
 * offer was made. The contents are the host's snapshot, not the live unit --
 * the receiver accepts what they were shown, and if the unit has changed
 * since, the trade is already cancelling itself. Collapsed by default because
 * a unit can hold dozens of items and an offer row is meant to be scanned;
 * the toggle says how many and what they are worth, so nothing is hidden.
 * `open` forces it open -- the confirm modal shows everything.
 */
function UnitInOffer({
  item,
  images,
  currency,
  forceOpen = false,
}: {
  item: TradeItem;
  images: Map<string, string>;
  currency: MoneyFormat | undefined;
  forceOpen?: boolean;
}) {
  const t = useT();
  const [open, setOpen] = useState(false);
  const shown = forceOpen || open;
  const contents = item.contents ?? [];
  const priced = contents.every((inside) => inside.priceKnown && inside.priceCents !== null);
  const total = contents.reduce((sum, inside) => sum + (inside.priceCents ?? 0), 0);
  return (
    <>
      <div className="offer__unit">
        <ItemCard item={item} images={images} variant="row" />
        {!forceOpen && (
          <button
            type="button"
            className="offer__unit-toggle"
            aria-expanded={open}
            onClick={() => setOpen((value) => !value)}
          >
            {t(open ? 'trd.unit.hide' : 'trd.unit.show').replace('{n}', String(contents.length))}
            {contents.length > 0 && ` · ${priced ? formatCents(total, currency) : t('trd.pricing')}`}
          </button>
        )}
      </div>
      {shown && (
        <div className="offer__unit-contents">
          <StorageUnitContents
            source={{ kind: 'snapshot', items: contents, unitName: item.name, money: currency }}
            images={images}
            requestImages={() => undefined}
            scrollable
          />
        </div>
      )}
    </>
  );
}

/** One side of an offer: its cards, its money, or the word for neither. */
function OfferSide({
  items,
  money,
  moneyCents,
  images,
  empty,
  currency,
  expandUnits = false,
  onInspect,
}: {
  items: TradeItem[];
  money: string;
  moneyCents: number;
  images: Map<string, string>;
  empty: string;
  currency: MoneyFormat | undefined;
  expandUnits?: boolean;
  /** Opens the 3D preview of one of the items (any card the viewer can turn over). */
  onInspect?: (item: TradeItem) => void;
}) {
  if (items.length === 0 && moneyCents <= 0) {
    return <span className="offer__nothing">{empty}</span>;
  }
  // A list of sideways cards (8 Oct 2026), not a grid of upright ones: in a
  // side half the page wide the grid fitted one card per line, and an offer
  // of four items ran to three screens.
  return (
    <div className="offer__items">
      {moneyCents > 0 && <MoneyTile amount={money} />}
      {items.map((item) =>
        item.contents !== undefined ? (
          <UnitInOffer key={item.dbItemId} item={item} images={images} currency={currency} forceOpen={expandUnits} />
        ) : (
          <ItemCard
            key={item.dbItemId}
            item={item}
            images={images}
            variant="row"
            onInspect={onInspect && canInspectItem(item) ? () => onInspect(item) : undefined}
          />
        ),
      )}
    </div>
  );
}

/**
 * The label above one side: what the items are reckoned at, and separately the
 * cash. Two figures rather than one sum, for the reason in the file header.
 */
function SideLabel({
  lead,
  itemCents,
  moneyCents,
  money,
  currency,
}: {
  lead: string;
  itemCents: number;
  moneyCents: number;
  /** The cash line, already formatted by the launcher. */
  money: string;
  /** The display currency, for the item total this label adds up. */
  currency: MoneyFormat | undefined;
}) {
  const t = useT();
  // Ordinary capitals and three pieces that each keep their words together
  // (8 Oct 2026). In capitals as one string it wrapped wherever the width
  // ran out, which left "CASH" alone on a line under its amount.
  return (
    <span className="offer__label">
      <span className="offer__label-lead">{lead}</span>
      {itemCents > 0 && (
        <span className="offer__label-part">
          {t('trd.side.inItems').replace('{amount}', formatCents(itemCents, currency))}
        </span>
      )}
      {moneyCents > 0 && (
        <span className="offer__label-part offer__label-money">{t('trd.side.cash').replace('{amount}', money)}</span>
      )}
    </span>
  );
}

/** The countdown line on a pending card. */
function ExpiryLine({ offer, now }: { offer: TradeOffer; now: number }) {
  const t = useT();
  if (!offer.expiresAt) return null;
  const remaining = formatRemaining(offer.expiresAt, now, t);
  if (remaining === null) {
    return <span className="offer__expiry offer__expiry--gone">{t('trd.status.expired')}</span>;
  }
  const soon = offer.expiresAt - now < 86_400;
  return (
    <span
      className={`offer__expiry${soon ? ' offer__expiry--soon' : ''}`}
      title={t('trd.expiresOn').replace('{date}', formatWhen(offer.expiresAt))}
    >
      {t('trd.expiresIn').replace('{time}', remaining)}
    </span>
  );
}

function OfferRow({
  offer,
  images,
  currency,
  busy,
  focused,
  now,
  onAccept,
  onDecline,
  onCounter,
  onInspect,
}: {
  offer: TradeOffer;
  images: Map<string, string>;
  currency: MoneyFormat | undefined;
  busy: boolean;
  /** This is the offer the player came here to look at. */
  focused: boolean;
  now: number;
  onAccept: (offer: TradeOffer) => void;
  onDecline: (id: string) => void;
  onCounter: (offer: TradeOffer) => void;
  onInspect: (item: TradeItem) => void;
}) {
  const t = useT();
  const row = useRef<HTMLLIElement>(null);

  // Scroll it into view once, when it becomes the focused row. `block:
  // 'center'` rather than 'start' because an offer is tall and a row aligned
  // to the top of the viewport puts its own Accept button off the bottom of
  // it -- which is the button the player came here to press.
  useEffect(() => {
    if (!focused) return;
    row.current?.scrollIntoView({ behavior: 'smooth', block: 'center' });
  }, [focused]);

  // The host refuses an expired accept regardless; greying the button just
  // saves the click and the sentence that follows it.
  const expired = offer.expiresAt > 0 && offer.expiresAt <= now;

  return (
    <li className={`offer${focused ? ' offer--focused' : ''}${expired ? ' offer--expired' : ''}`} ref={row}>
      <header className="offer__head">
        <span className="offer__who">
          {fillSlots(t(offer.incoming ? 'trd.offer.from' : 'trd.offer.to'), {
            name: <PlayerLink className="offer__partner" steamId={offer.withSteamId} persona={offer.with} />,
          })}
          {offer.counterOf && (
            <span className="offer__counter-tag" title={t('trd.offer.inAnswerTo').replace('{id}', String(offer.counterOf))}>
              {t(offer.incoming ? 'trd.offer.counterToYours' : 'trd.offer.yourCounter')}
            </span>
          )}
        </span>
        <ExpiryLine offer={offer} now={now} />
        <span className="offer__when">{formatWhen(offer.createdAt)}</span>
      </header>

      {offer.note && (
        <p className="offer__note">
          <span className="overline offer__note-label">{t(offer.incoming ? 'trd.note.theyWrote' : 'trd.note.youWrote')}</span>
          {offer.note}
        </p>
      )}

      <div className="offer__sides">
        <div className="offer__side">
          <SideLabel
            lead={t('trd.youGive')}
            itemCents={offer.givingCents}
            moneyCents={offer.givingMoneyCents}
            money={offer.givingMoney}
            currency={currency}
          />
          <OfferSide
            items={offer.giving}
            money={offer.givingMoney}
            moneyCents={offer.givingMoneyCents}
            images={images}
            empty={t('trd.nothing')}
            currency={currency}
            onInspect={onInspect}
          />
        </div>

        <span className="offer__arrow" aria-hidden="true">
          &rarr;
        </span>

        <div className="offer__side">
          <SideLabel
            lead={t('trd.youGet')}
            itemCents={offer.gettingCents}
            moneyCents={offer.gettingMoneyCents}
            money={offer.gettingMoney}
            currency={currency}
          />
          <OfferSide
            items={offer.getting}
            money={offer.gettingMoney}
            moneyCents={offer.gettingMoneyCents}
            images={images}
            empty={t('trd.nothing')}
            currency={currency}
            onInspect={onInspect}
          />
        </div>
      </div>

      {/* Said plainly on the one screen where somebody is about to press a
          button that spends money. The wallet has not moved yet, and the whole
          amount moves the moment it does. */}
      {(offer.givingMoneyCents > 0 || offer.gettingMoneyCents > 0) && (
        <p className="offer__money-note">
          {offer.givingMoneyCents > 0
            ? t('trd.moneyNote.leavesOnComplete').replace('{amount}', offer.givingMoney)
            : t('trd.moneyNote.arrivesOnComplete').replace('{amount}', offer.gettingMoney)}
        </p>
      )}

      <footer className="offer__actions">
        {/* Only the receiver may accept or counter. The host re-checks; this
            is what stops the page offering an action that would be refused. */}
        {offer.incoming && (
          <>
            <Button variant="primary" disabled={busy || expired} onClick={() => onAccept(offer)}>
              {t('common.accept')}
            </Button>
            <Button disabled={busy || expired} onClick={() => onCounter(offer)}>
              {t('trd.counter')}
            </Button>
          </>
        )}
        <Button variant="danger" disabled={busy} onClick={() => onDecline(offer.tradeId)}>
          {t(offer.incoming ? 'common.decline' : 'common.cancel')}
        </Button>
      </footer>
    </li>
  );
}

/**
 * The one more question before an Accept.
 *
 * Not a second host-side state: the host executes the moment Confirm is
 * pressed, exactly as Accept did. This is the summary a player reads with
 * their finger off the button -- both sides in full, storage units OPENED
 * (nothing folded away at the moment of decision), the note, the money
 * sentence, and a line when the reckoned values are far apart. The values
 * are the price sheet's guess, and the line says so.
 */
function ConfirmTradeModal({
  offer,
  images,
  currency,
  busy,
  error,
  onConfirm,
  onBack,
  onInspect,
}: {
  offer: TradeOffer;
  images: Map<string, string>;
  currency: MoneyFormat | undefined;
  busy: boolean;
  error: string | null;
  onConfirm: () => void;
  onBack: () => void;
  onInspect: (item: TradeItem) => void;
}) {
  const t = useT();
  // Escape closes, as any dialog should; the scrim click does not, because a
  // stray click on the one screen that moves a knife should do nothing.
  useEffect(() => {
    const onKey = (event: KeyboardEvent) => {
      if (event.key === 'Escape' && !busy) onBack();
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, [busy, onBack]);

  const giveTotal = offer.givingCents + offer.givingMoneyCents;
  const getTotal = offer.gettingCents + offer.gettingMoneyCents;
  const gap =
    giveTotal > 0 && getTotal > 0 && (giveTotal > getTotal * 2 || getTotal > giveTotal * 2)
      ? giveTotal - getTotal
      : giveTotal > 0 && getTotal === 0
        ? giveTotal
        : 0;

  return (
    <div className="confirm-trade" role="dialog" aria-modal="true" aria-label={t('trd.confirm.title')}>
      <div className="confirm-trade__card">
        <p className="overline confirm-trade__eyebrow">{t('trd.confirm.title')}</p>
        <h2 className="confirm-trade__title">
          {fillSlots(t('trd.tradeWith'), { name: <PlayerLink steamId={offer.withSteamId} persona={offer.with} /> })}
        </h2>
        <p className="confirm-trade__lede">{t('trd.confirm.lede')}</p>

        {offer.note && (
          <p className="offer__note confirm-trade__note">
            <span className="overline offer__note-label">{t('trd.note.theyWrote')}</span>
            {offer.note}
          </p>
        )}

        <div className="offer__sides confirm-trade__sides">
          <div className="offer__side">
            <SideLabel
              lead={t('trd.youGive')}
              itemCents={offer.givingCents}
              moneyCents={offer.givingMoneyCents}
              money={offer.givingMoney}
              currency={currency}
            />
            <OfferSide
              items={offer.giving}
              money={offer.givingMoney}
              moneyCents={offer.givingMoneyCents}
              images={images}
              empty={t('trd.nothing')}
              currency={currency}
              expandUnits
              onInspect={onInspect}
            />
          </div>
          <span className="offer__arrow" aria-hidden="true">
            &rarr;
          </span>
          <div className="offer__side">
            <SideLabel
              lead={t('trd.youGet')}
              itemCents={offer.gettingCents}
              moneyCents={offer.gettingMoneyCents}
              money={offer.gettingMoney}
              currency={currency}
            />
            <OfferSide
              items={offer.getting}
              money={offer.gettingMoney}
              moneyCents={offer.gettingMoneyCents}
              images={images}
              empty={t('trd.nothing')}
              currency={currency}
              expandUnits
              onInspect={onInspect}
            />
          </div>
        </div>

        {(offer.givingMoneyCents > 0 || offer.gettingMoneyCents > 0) && (
          <p className="offer__money-note">
            {offer.givingMoneyCents > 0
              ? t('trd.moneyNote.leavesOnConfirm').replace('{amount}', offer.givingMoney)
              : t('trd.moneyNote.arrivesOnConfirm').replace('{amount}', offer.gettingMoney)}
          </p>
        )}

        {gap !== 0 && (
          <p className="notice notice--warning confirm-trade__gap">
            {gap > 0
              ? t('trd.gap.givingMore').replace('{amount}', formatCents(gap, currency))
              : t('trd.gap.gettingMore').replace('{amount}', formatCents(-gap, currency))}
          </p>
        )}

        {error && <p className="notice notice--warning">{error}</p>}

        <div className="confirm-trade__actions">
          <Button disabled={busy} onClick={onBack}>
            {t('trd.back')}
          </Button>
          <Button variant="primary" disabled={busy} onClick={onConfirm}>
            {t('trd.confirm.title')}
          </Button>
        </div>
      </div>
    </div>
  );
}

/** What a Send offer button on the Looking-for tab opens. */
interface ComposeTarget {
  steamId: string;
  persona: string;
  preselectGive?: number[];
  preselectReceive?: number[];
  initialGiveCents?: number;
  initialReceiveCents?: number;
  initialNote?: string;
  counterOf?: string;
}

/**
 * The settings strip: who may send you offers, the reverse Looking-for view,
 * and the players you blocked. Reads on open; every change saves at once.
 */
function TradeSettings({ onChanged }: { onChanged: () => void }) {
  const t = useT();
  const [offersFrom, setOffersFrom] = useState('0');
  const [reverseView, setReverseView] = useState(false);
  const [blocks, setBlocks] = useState<BlockedPlayer[] | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [busy, setBusy] = useState(false);

  const read = useCallback(() => {
    bridge
      .invoke('trade/settings')
      .then((settings) => {
        setOffersFrom(String(settings.offersFrom));
        setReverseView(settings.reverseView);
        setError(null);
      })
      .catch((reason: unknown) => setError(reason instanceof Error ? reason.message : String(reason)));
    bridge
      .invoke('trade/blocks')
      .then((result) => setBlocks(result.blocks))
      .catch((reason: unknown) => {
        setBlocks([]);
        setError(reason instanceof Error ? reason.message : String(reason));
      });
  }, []);

  useEffect(read, [read]);

  const save = useCallback(
    (nextOffersFrom: string, nextReverse: boolean) => {
      setBusy(true);
      setOffersFrom(nextOffersFrom);
      setReverseView(nextReverse);
      bridge
        .invoke('trade/settings-set', { offersFrom: Number(nextOffersFrom), reverseView: nextReverse })
        .then(() => {
          setError(null);
          onChanged();
        })
        .catch((reason: unknown) => {
          setError(reason instanceof Error ? reason.message : String(reason));
          read();
        })
        .finally(() => setBusy(false));
    },
    [onChanged, read],
  );

  const unblock = useCallback(
    (steamId: string) => {
      setBusy(true);
      bridge
        .invoke('trade/unblock', { steamId })
        .then(() => {
          setError(null);
          onChanged();
        })
        .catch((reason: unknown) => setError(reason instanceof Error ? reason.message : String(reason)))
        .finally(() => {
          setBusy(false);
          read();
        });
    },
    [onChanged, read],
  );

  return (
    <div className="trade-settings">
      <div className="trade-settings__row">
        <label className="trade-settings__field">
          <span className="overline">{t('trd.settings.offersFrom')}</span>
          <Select
            value={offersFrom}
            options={translateOptions(OFFERS_FROM_OPTIONS, t)}
            disabled={busy}
            onChange={(value) => save(value, reverseView)}
            aria-label={t('trd.settings.offersFrom')}
          />
        </label>
        <button
          type="button"
          className={`toggle${reverseView ? ' toggle--on' : ''}`}
          disabled={busy}
          aria-pressed={reverseView}
          onClick={() => save(offersFrom, !reverseView)}
          title={t('trd.settings.reverseViewHint')}
        >
          {t('trd.settings.reverseView')}
        </button>
      </div>

      <div className="trade-settings__blocks">
        <span className="overline">{t('trd.settings.blocked')}</span>
        {blocks === null ? (
          <p className="empty-state__detail">{t('trd.loading')}</p>
        ) : blocks.length === 0 ? (
          <p className="empty-state__detail">{t('trd.settings.noBlocks')}</p>
        ) : (
          <ul className="trade-settings__block-list">
            {blocks.map((block) => (
              <li key={block.steamId} className="trade-settings__block">
                <PlayerLink steamId={block.steamId} persona={block.persona} />
                <span className="offer__when">{formatWhen(block.createdAt)}</span>
                <Button disabled={busy} onClick={() => unblock(block.steamId)}>
                  {t('trd.unblock')}
                </Button>
              </li>
            ))}
          </ul>
        )}
      </div>
      {error && <p className="notice notice--warning">{error}</p>}
    </div>
  );
}

/**
 * The Looking-for board.
 *
 * Add a skin (catalog search, wear buckets, StatTrak), see who owns one right
 * now, press Send offer. The host does every filter -- blocks, the owner's
 * offers-from setting, not-for-trade marks, items already in an offer -- so a
 * match is always somebody the door would let you offer. Refreshed on open
 * and on the button, never on a timer: it is the most expensive read on the
 * page.
 */
function LookingFor({
  images,
  requestImages,
  onCompose,
  collapsed,
  onToggleCollapsed,
}: {
  images: Map<string, string>;
  requestImages: (keys: string[]) => void;
  onCompose: (target: ComposeTarget) => void;
  /**
   * Which wants are folded up. Owned by the page, not this tab: the tab
   * unmounts when the player looks at Received and comes back, and a fold
   * that undid itself on every visit was not a fold.
   */
  collapsed: ReadonlySet<string>;
  onToggleCollapsed: (wantId: string) => void;
}) {
  const t = useT();
  const { inspect, element: inspector } = useItemInspect();
  const [wants, setWants] = useState<TradeWant[] | null>(null);
  const [matches, setMatches] = useState<TradeWantMatch[]>([]);
  const [wanted, setWanted] = useState<TradeWantMatch[]>([]);
  const [loading, setLoading] = useState(false);
  const [error, setError] = useState<string | null>(null);
  const [notice, setNotice] = useState<string | null>(null);

  // The add row.
  const [query, setQuery] = useState('');
  const [hits, setHits] = useState<CatalogDefinition[]>([]);
  const [picked, setPicked] = useState<CatalogDefinition | null>(null);
  const [ticked, setTicked] = useState<ReadonlySet<WearBucket['id']>>(new Set());
  const [statTrak, setStatTrak] = useState('-1');
  const [adding, setAdding] = useState(false);

  // The not-for-trade list, drawn from your own tradeable items.
  const [mine, setMine] = useState<TradeItem[] | null>(null);
  const [noOffers, setNoOffers] = useState<ReadonlySet<number>>(new Set());

  // Reads the wanted list.
  const refresh = useCallback(() => {
    setLoading(true);
    Promise.all([bridge.invoke('trade/wants'), bridge.invoke('trade/want-matches')])
      .then(([wantsResult, matchResult]) => {
        setWants(wantsResult.wants);
        setMatches(matchResult.matches);
        setWanted(matchResult.wanted);
        setError(null);
      })
      .catch((reason: unknown) => {
        setWants((previous) => previous ?? []);
        setError(reason instanceof Error ? reason.message : String(reason));
      })
      .finally(() => setLoading(false));
    bridge
      .invoke('trade/no-offers')
      .then((result) => setNoOffers(new Set(result.itemIds)))
      .catch(() => setNoOffers(new Set()));
    bridge
      .invoke('trade/mine')
      .then((result) => setMine(result.items))
      .catch(() => setMine([]));
  }, []);

  useEffect(refresh, [refresh]);

  // Artwork for the matches and the not-for-trade cards.
  useEffect(() => {
    const keys = [
      ...matches.flatMap((match) => cardArtKeys(match.item)),
      ...wanted.flatMap((match) => cardArtKeys(match.item)),
      ...(mine ?? []).filter((item) => noOffers.has(item.dbItemId)).flatMap(cardArtKeys),
    ];
    if (keys.length > 0) requestImages(keys);
  }, [matches, wanted, mine, noOffers, requestImages]);

  // The catalog search, debounced: a keystroke is not a host round trip.
  useEffect(() => {
    const trimmed = query.trim();
    if (trimmed.length < 2) {
      setHits([]);
      return;
    }
    let cancelled = false;
    const timer = window.setTimeout(() => {
      bridge
        .invoke('trade/definition-search', { query: trimmed })
        .then((result) => {
          if (!cancelled) setHits(result.definitions);
        })
        .catch(() => {
          if (!cancelled) setHits([]);
        });
    }, 250);
    return () => {
      cancelled = true;
      window.clearTimeout(timer);
    };
  }, [query]);

  const range = wearRange(ticked);

  // Adds something to the wanted list.
  const add = useCallback(() => {
    if (!picked || range === null) return;
    setAdding(true);
    setNotice(null);
    bridge
      .invoke('trade/want-add', {
        definitionId: picked.definitionId,
        wearMin: range.min,
        wearMax: range.max,
        statTrak: Number(statTrak),
      })
      .then((result) => {
        setNotice(result.message);
        setPicked(null);
        setQuery('');
        setTicked(new Set());
        setStatTrak('-1');
        refresh();
      })
      .catch((reason: unknown) => setNotice(reason instanceof Error ? reason.message : String(reason)))
      .finally(() => setAdding(false));
  }, [picked, range, statTrak, refresh]);

  const remove = useCallback(
    (wantId: string) => {
      bridge
        .invoke('trade/want-remove', { wantId })
        .then(refresh)
        .catch((reason: unknown) => setNotice(reason instanceof Error ? reason.message : String(reason)));
    },
    [refresh],
  );

  const unmark = useCallback(
    (dbItemId: number) => {
      const next = new Set(noOffers);
      next.delete(dbItemId);
      setNoOffers(next);
      bridge
        .invoke('trade/no-offers-set', { itemIds: [...next] })
        .catch((reason: unknown) => {
          // 7 Oct 2026: the save failed, so the mark is put back. The tile
          // used to vanish as if the item were tradable again when it was not.
          setNoOffers((current) => new Set(current).add(dbItemId));
          setNotice(reason instanceof Error ? reason.message : String(reason));
        });
    },
    [noOffers],
  );

  const byWant = useMemo(() => {
    const map = new Map<string, TradeWantMatch[]>();
    for (const match of matches) {
      const list = map.get(match.wantId) ?? [];
      list.push(match);
      map.set(match.wantId, list);
    }
    // Online owners first, then by float: the host ordered by last seen, and
    // the launcher knows the live status.
    for (const list of map.values()) {
      list.sort((a, b) => Number(b.online) - Number(a.online) || (a.item.floatValue ?? 1) - (b.item.floatValue ?? 1));
    }
    return map;
  }, [matches]);

  const notForTrade = useMemo(() => (mine ?? []).filter((item) => noOffers.has(item.dbItemId)), [mine, noOffers]);

  return (
    <div className="looking">
      <Panel
        title={t('trd.looking.addTitle')}
        subtitle={t('trd.looking.addSubtitle')}
      >
        <div className="looking__add">
          <div className="looking__search">
            <input
              className="field"
              type="text"
              value={picked ? picked.name : query}
              placeholder={t('trd.looking.searchPlaceholder')}
              spellCheck={false}
              autoComplete="off"
              onChange={(event) => {
                setPicked(null);
                setQuery(event.target.value);
              }}
              aria-label={t('trd.looking.searchLabel')}
            />
            {!picked && hits.length > 0 && (
              <ul className="looking__hits" role="listbox">
                {hits.map((hit) => (
                  <li key={hit.definitionId}>
                    <button type="button" className="looking__hit" onClick={() => setPicked(hit)}>
                      {hit.name}
                    </button>
                  </li>
                ))}
              </ul>
            )}
          </div>
          <div className="looking__wear" role="group" aria-label={t('trd.wear')}>
            {WEAR_BUCKETS.map((bucket) => (
              <button
                key={bucket.id}
                type="button"
                className={`toggle${ticked.has(bucket.id) ? ' toggle--on' : ''}`}
                aria-pressed={ticked.has(bucket.id)}
                onClick={() =>
                  setTicked((previous) => {
                    const next = new Set(previous);
                    if (!next.delete(bucket.id)) next.add(bucket.id);
                    return next;
                  })
                }
              >
                {/* The full name (8 Oct 2026); "FN MW FT WW BS" meant nothing
                    to a player who does not already trade. */}
                {t(WEAR_NAMES[bucket.id])}
              </button>
            ))}
          </div>
          <Select
            value={statTrak}
            options={translateOptions(STATTRAK_OPTIONS, t)}
            onChange={setStatTrak}
            aria-label="StatTrak"
          />
          <Button variant="primary" disabled={adding || !picked || range === null} onClick={add}>
            {t('trd.add')}
          </Button>
        </div>
        <p className="empty-state__detail">
          {/* "Pick" rather than "tick" (8 Oct 2026): the wears are buttons. */}
          {range === null
            ? t('trd.looking.wearGapPick')
            : ticked.size === 0 || ticked.size === WEAR_BUCKETS.length
              ? t('trd.looking.anyWearPicked')
              : t('trd.looking.matching').replace('{wear}', wearText(range.min, range.max, t))}
        </p>
        {notice && <p className="notice">{notice}</p>}
      </Panel>

      <Panel
        title={t('trd.lookingFor')}
        subtitle={t('trd.looking.subtitle')}
        actions={
          <Button disabled={loading} onClick={refresh}>
            {t(loading ? 'trd.refreshing' : 'trd.refresh')}
          </Button>
        }
      >
        {error && <p className="notice notice--warning">{error}</p>}
        {wants === null ? (
          <p className="empty-state__detail">{t('trd.loading')}</p>
        ) : wants.length === 0 ? (
          <p className="empty-state__detail">{t('trd.looking.empty')}</p>
        ) : (
          <ul className="wants">
            {wants.map((want) => {
              const owners = byWant.get(want.wantId) ?? [];
              const open = !collapsed.has(want.wantId);
              return (
                <li key={want.wantId} className={`want${open ? '' : ' want--closed'}`}>
                  <header className="want__head">
                    {/* The whole title is the fold control, so there is one
                        thing to press; Remove stays its own button outside it. */}
                    <button
                      type="button"
                      className="want__fold"
                      aria-expanded={open}
                      onClick={() => onToggleCollapsed(want.wantId)}
                    >
                      <span className="want__chevron" aria-hidden="true">
                        {open ? '\u25BE' : '\u25B8'}
                      </span>
                      <span className="want__name">{want.name}</span>
                      <span className="want__criteria">
                        {wearText(want.wearMin, want.wearMax, t)}
                        {want.statTrak === 1 && ' · StatTrak'}
                        {want.statTrak === 0 && ` · ${t('trd.want.noStatTrak')}`}
                      </span>
                      <span className="want__count">
                        {owners.length === 0 ? t('trd.want.nobody') : t('trd.want.owners').replace('{n}', String(owners.length))}
                      </span>
                    </button>
                    <Button onClick={() => remove(want.wantId)}>{t('trd.remove')}</Button>
                  </header>
                  {open && owners.length > 0 && (
                    <div className="owners card-grid card-grid--compact">
                      {owners.map((match) => (
                        <div key={`${match.steamId}:${match.item.dbItemId}`} className="owner">
                          {/* The same shape as the Not-for-trade tiles below:
                              the compact backpack card with its action under
                              it -- plus who holds it and whether they are
                              online, on the line above. */}
                          <div className="owner__who">
                            <PlayerLink className="owner__name" steamId={match.steamId} persona={match.persona} />
                            <Presence label={match.presence} />
                          </div>
                          <ItemCard
                            item={match.item}
                            images={images}
                            variant="compact"
                            onInspect={canInspectItem(match.item) ? () => inspect(match.item) : undefined}
                          />
                          <Button
                            variant="primary"
                            onClick={() =>
                              onCompose({
                                steamId: match.steamId,
                                persona: match.persona,
                                preselectReceive: [match.item.dbItemId],
                              })
                            }
                          >
                            {t('trd.sendOffer')}
                          </Button>
                        </div>
                      ))}
                    </div>
                  )}
                </li>
              );
            })}
          </ul>
        )}
      </Panel>

      {wanted.length > 0 && (
        <Panel title={t('trd.wanted.title')} subtitle={t('trd.wanted.subtitle')}>
          <div className="owners card-grid card-grid--compact">
            {wanted.map((match) => (
              <div key={`${match.wantId}:${match.item.dbItemId}`} className="owner">
                <div className="owner__who">
                  <PlayerLink className="owner__name" steamId={match.steamId} persona={match.persona} />
                  <Presence label={match.presence} />
                </div>
                <ItemCard
                  item={match.item}
                  images={images}
                  variant="compact"
                  onInspect={canInspectItem(match.item) ? () => inspect(match.item) : undefined}
                />
                <Button
                  variant="primary"
                  onClick={() =>
                    onCompose({
                      steamId: match.steamId,
                      persona: match.persona,
                      preselectGive: [match.item.dbItemId],
                    })
                  }
                >
                  {t('trd.sendOffer')}
                </Button>
              </div>
            ))}
          </div>
        </Panel>
      )}

      <Panel
        title={t('trd.nft.title')}
        subtitle={t('trd.nft.subtitle')}
      >
        {mine === null ? (
          <p className="empty-state__detail">{t('trd.loading')}</p>
        ) : notForTrade.length === 0 ? (
          <p className="empty-state__detail">{t('trd.nft.empty')}</p>
        ) : (
          <div className="card-grid card-grid--compact">
            {notForTrade.map((item) => (
              <div key={item.dbItemId} className="looking__nf">
                <ItemCard
                  item={{ ...item, noOffers: true }}
                  images={images}
                  variant="compact"
                  onInspect={canInspectItem(item) ? () => inspect(item) : undefined}
                />
                <Button onClick={() => unmark(item.dbItemId)}>{t('trd.nft.allow')}</Button>
              </div>
            ))}
          </div>
        )}
      </Panel>
      {inspector}
    </div>
  );
}

/**
 * The New trade tab (8 Oct 2026): start an offer to anybody from here.
 *
 * Before this, an offer could only be started from a player row on the
 * Friends page or a profile. Trading does not need friendship, so the Trades
 * page now has its own player search, plus your friends underneath so the
 * people you trade with most are one press away.
 *
 * The search is the same friends/search call the Friends page makes, run as
 * you type (after two letters, with a short pause so it is not every key).
 * Your own account is left out of the results -- you cannot trade yourself.
 * The host still decides whether an offer may be sent (blocks, bans), and
 * the composer shows whatever it answers.
 */
function NewTrade({ status, onPick }: { status: BridgeStatus; onPick: (target: ComposeTarget) => void }) {
  const t = useT();
  const { roster } = useFriends(status);
  const [query, setQuery] = useState('');
  const [results, setResults] = useState<PlayerMatch[] | null>(null);
  const [searching, setSearching] = useState(false);
  const [problem, setProblem] = useState<string | null>(null);
  const latestQuery = useRef(query);
  latestQuery.current = query;

  // Finds players.
  const runSearch = useCallback((text: string) => {
    const trimmed = text.trim();
    if (!trimmed) {
      setResults(null);
      return;
    }
    setSearching(true);
    setProblem(null);
    bridge
      .invoke('friends/search', { query: trimmed })
      .then((result) => {
        // A slower earlier search must not overwrite a newer one's results.
        if (latestQuery.current.trim() !== trimmed) return;
        setResults(result.players);
      })
      .catch((reason: unknown) => {
        if (latestQuery.current.trim() !== trimmed) return;
        setResults(null);
        setProblem(reason instanceof Error ? reason.message : String(reason));
      })
      .finally(() => {
        if (latestQuery.current.trim() === trimmed) setSearching(false);
      });
  }, []);

  useEffect(() => {
    const trimmed = query.trim();
    if (trimmed.length < 2) {
      setResults(null);
      setSearching(false);
      return;
    }
    const timer = window.setTimeout(() => runSearch(trimmed), 350);
    return () => window.clearTimeout(timer);
  }, [query, runSearch]);

  const self = roster?.steamId;
  const found = useMemo(
    () => (results === null ? null : results.filter((player) => player.steamId !== self)),
    [results, self],
  );
  // Online friends first, then by name, so the likeliest partner is on top.
  const friends = useMemo(
    () =>
      [...(roster?.friends ?? [])].sort(
        (a, b) =>
          Number(b.online) - Number(a.online) ||
          (a.persona || a.steamId).localeCompare(b.persona || b.steamId),
      ),
    [roster],
  );

  const pick = (steamId: string, persona: string) => onPick({ steamId, persona: persona || steamId });

  return (
    <div className="trade-new">
      <p className="overline trade-new__label">{t('trd.new.searchTitle')}</p>
      <p className="trade-new__hint">{t('trd.new.searchHint')}</p>
      <form
        className="trade-new__search"
        onSubmit={(event) => {
          event.preventDefault();
          runSearch(query);
        }}
      >
        <input
          className="field"
          type="text"
          value={query}
          placeholder={t('soc.friends.usernamePlaceholder')}
          spellCheck={false}
          autoComplete="off"
          autoFocus
          onChange={(event) => setQuery(event.target.value)}
        />
        <Button type="submit" variant="primary" disabled={searching || !query.trim()}>
          {searching ? t('soc.friends.searching') : t('soc.friends.search')}
        </Button>
      </form>

      {found !== null && found.length === 0 && !searching && (
        <p className="empty-state__detail trade-new__empty">{t('soc.friends.noMatch')}</p>
      )}
      {found !== null && found.length > 0 && (
        <ul className="rows trade-new__rows">
          {found.map((player) => (
            <li className="row" key={player.steamId}>
              <Avatar steamId={player.steamId} persona={player.persona} tone="secondary" />
              <div className="row__text">
                <PlayerLink className="row__name" steamId={player.steamId} persona={player.persona} />
              </div>
              <div className="row__actions">
                <Button variant="primary" onClick={() => pick(player.steamId, player.persona)}>
                  {t('trd.new.start')}
                </Button>
              </div>
            </li>
          ))}
        </ul>
      )}
      {problem && <p className="notice notice--warning">{problem}</p>}

      <p className="overline trade-new__label trade-new__label--friends">{t('trd.new.friends')}</p>
      {friends.length === 0 ? (
        <p className="empty-state__detail">{t('trd.new.noFriends')}</p>
      ) : (
        <ul className="rows rows--scroll trade-new__rows">
          {friends.map((friend) => (
            <li className="row" key={friend.steamId}>
              <Avatar steamId={friend.steamId} persona={friend.persona} tone="accent" />
              <div className="row__text">
                <PlayerLink className="row__name" steamId={friend.steamId} persona={friend.persona} />
                <Presence label={friend.presence} />
              </div>
              <div className="row__actions">
                <Button onClick={() => pick(friend.steamId, friend.persona)}>{t('trd.new.start')}</Button>
              </div>
            </li>
          ))}
        </ul>
      )}
    </div>
  );
}

// The Trades page.
export function TradeCenter({ status, focusTradeId }: TradeCenterProps) {
  const t = useT();
  const { trades, error, refresh } = useTrades(status);
  const { images, request } = useItemImages();
  const now = useNow();
  const [busy, setBusy] = useState(false);
  const [notice, setNotice] = useState<string | null>(null);
  const [tab, setTab] = useState<TradeTab>('received');
  const [historyFilter, setHistoryFilter] = useState('all');
  const [settingsOpen, setSettingsOpen] = useState(false);
  const [confirming, setConfirming] = useState<TradeOffer | null>(null);
  const [confirmError, setConfirmError] = useState<string | null>(null);
  const [composing, setComposing] = useState<ComposeTarget | null>(null);
  // The 3D preview of any item on this page: an offer's cards, the history's,
  // the confirmation's. Somebody else's item opens by name, float, pattern
  // and stickers, which is all the host's rows carry and all the viewer needs.
  const { inspect, element: inspector } = useItemInspect();
  // Which Looking-for entries are folded up. Here rather than in the tab so
  // the fold survives a trip to another tab (the tab unmounts).
  const [collapsedWants, setCollapsedWants] = useState<ReadonlySet<string>>(new Set());
  const toggleCollapsedWant = useCallback((wantId: string) => {
    setCollapsedWants((previous) => {
      const next = new Set(previous);
      if (!next.delete(wantId)) next.add(wantId);
      return next;
    });
  }, []);

  const pending = trades?.pending ?? [];
  const history = trades?.history ?? [];
  const received = useMemo(() => pending.filter((offer) => offer.incoming), [pending]);
  const sent = useMemo(() => pending.filter((offer) => !offer.incoming), [pending]);
  const shownHistory = useMemo(
    () => (historyFilter === 'all' ? history : history.filter((offer) => String(offer.status) === historyFilter)),
    [history, historyFilter],
  );

  // A notification's View lands on the tab the offer is on.
  // 7 Oct 2026: once per notification. This used to run again every time the
  // offer list was read again (after a decline, or when somebody else's offer
  // arrived), which threw a player who had moved to Sent, History or Looking
  // for back onto the first tab for as long as that offer was still open.
  const focusHandled = useRef<string | undefined>(undefined);
  useEffect(() => {
    if (focusTradeId === undefined) {
      focusHandled.current = undefined;
      return;
    }
    if (focusHandled.current === focusTradeId) return;
    const target = pending.find((offer) => offer.tradeId === focusTradeId);
    if (target) {
      focusHandled.current = focusTradeId;
      setTab(target.incoming ? 'received' : 'sent');
    }
  }, [focusTradeId, pending]);

  // Artwork for whatever is actually on screen, and sticker art alongside the
  // items, which is what a card draws.
  const visibleKeys = useMemo(() => {
    const shown = tab === 'received' ? received : tab === 'sent' ? sent : tab === 'history' ? shownHistory : [];
    return shown.flatMap((offer) => offerArtKeys([...offer.giving, ...offer.getting]));
  }, [tab, received, sent, shownHistory]);

  useEffect(() => {
    if (visibleKeys.length > 0) request(visibleKeys);
  }, [visibleKeys, request]);

  const decline = useCallback(
    (tradeId: string) => {
      setBusy(true);
      setNotice(null);
      bridge
        .invoke('trade/decline', { tradeId })
        .then((result) => setNotice(result.message))
        .catch((reason: unknown) => {
          setNotice(reason instanceof Error ? reason.message : String(reason));
        })
        .finally(() => {
          setBusy(false);
          // Both lists move together: an offer just declined has left pending
          // and joined history.
          refresh();
        });
    },
    [refresh],
  );

  const confirmAccept = useCallback(() => {
    if (confirming === null) return;
    setBusy(true);
    setConfirmError(null);
    bridge
      .invoke('trade/accept', { tradeId: confirming.tradeId })
      .then((result) => {
        setNotice(result.message);
        setConfirming(null);
      })
      .catch((reason: unknown) => {
        // The refusal stays IN the modal, over the summary it refers to.
        setConfirmError(reason instanceof Error ? reason.message : String(reason));
      })
      .finally(() => {
        setBusy(false);
        refresh();
      });
  }, [confirming, refresh]);

  // A counter mirrors the original: what they offered is what you would
  // receive, what they asked for is what you would give.
  const counter = useCallback((offer: TradeOffer) => {
    setComposing({
      steamId: offer.withSteamId,
      persona: offer.with,
      preselectGive: offer.giving.map((item) => item.dbItemId),
      preselectReceive: offer.getting.map((item) => item.dbItemId),
      initialGiveCents: offer.givingMoneyCents,
      initialReceiveCents: offer.gettingMoneyCents,
      initialNote: '',
      counterOf: offer.tradeId,
    });
  }, []);

  if (trades !== null && !trades.available) {
    return (
      <Panel title={t('nav.trades')}>
        <p className="empty-state__detail">{t('trd.unavailable')}</p>
      </Panel>
    );
  }

  if (composing !== null) {
    return (
      <TradeCompose
        steamId={composing.steamId}
        persona={composing.persona}
        preselectGive={composing.preselectGive}
        preselectReceive={composing.preselectReceive}
        initialGiveCents={composing.initialGiveCents}
        initialReceiveCents={composing.initialReceiveCents}
        initialNote={composing.initialNote}
        counterOf={composing.counterOf}
        onClose={() => {
          setComposing(null);
          refresh();
        }}
      />
    );
  }

  const tabs: { id: TradeTab; label: string; count?: number }[] = [
    { id: 'new', label: t('trd.tab.new') },
    { id: 'received', label: t('trd.tab.received'), count: received.length },
    { id: 'sent', label: t('trd.tab.sent'), count: sent.length },
    { id: 'history', label: t('trd.tab.history'), count: history.length },
    { id: 'looking', label: t('trd.lookingFor') },
  ];

  return (
    <>
      <Panel
        title={t('nav.trades')}
        subtitle={t('trd.subtitle')}
        actions={
          <button
            type="button"
            className={`toggle${settingsOpen ? ' toggle--on' : ''}`}
            aria-expanded={settingsOpen}
            onClick={() => setSettingsOpen((value) => !value)}
          >
            {t('trd.settings.title')}
          </button>
        }
      >
        {settingsOpen && <TradeSettings onChanged={refresh} />}
        <nav className="tabs trade-tabs" aria-label={t('nav.trades')}>
          {tabs.map((entry) => (
            <button
              key={entry.id}
              type="button"
              className={`tab${tab === entry.id ? ' tab--current' : ''}`}
              aria-current={tab === entry.id ? 'page' : undefined}
              onClick={() => setTab(entry.id)}
            >
              {entry.label}
              {entry.count !== undefined && entry.count > 0 && <span className="trade-tabs__count">{entry.count}</span>}
            </button>
          ))}
        </nav>

        {tab === 'new' && <NewTrade status={status} onPick={setComposing} />}

        {tab === 'received' &&
          (received.length === 0 ? (
            <p className="empty-state__detail">{t('trd.received.empty')}</p>
          ) : (
            <ul className="offers">
              {received.map((offer) => (
                <OfferRow
                  key={offer.tradeId}
                  offer={offer}
                  images={images}
                  currency={trades?.money}
                  busy={busy}
                  now={now}
                  focused={focusTradeId !== undefined && offer.tradeId === focusTradeId}
                  onAccept={(target) => {
                    setConfirmError(null);
                    setConfirming(target);
                  }}
                  onDecline={decline}
                  onCounter={counter}
                  onInspect={inspect}
                />
              ))}
            </ul>
          ))}

        {tab === 'sent' &&
          (sent.length === 0 ? (
            <p className="empty-state__detail">{t('trd.sent.empty')}</p>
          ) : (
            <ul className="offers">
              {sent.map((offer) => (
                <OfferRow
                  key={offer.tradeId}
                  offer={offer}
                  images={images}
                  currency={trades?.money}
                  busy={busy}
                  now={now}
                  focused={focusTradeId !== undefined && offer.tradeId === focusTradeId}
                  onAccept={() => undefined}
                  onDecline={decline}
                  onCounter={() => undefined}
                  onInspect={inspect}
                />
              ))}
            </ul>
          ))}

        {tab === 'history' && (
          <>
            <div className="trade-history__bar">
              <Select
                value={historyFilter}
                options={translateOptions(HISTORY_FILTERS, t)}
                onChange={setHistoryFilter}
                aria-label={t('trd.history.filterLabel')}
              />
            </div>
            {shownHistory.length === 0 ? (
              <p className="empty-state__detail">{t('trd.history.empty')}</p>
            ) : (
              <ul className="offers offers--history">
                {shownHistory.map((offer) => (
                  <li className="offer offer--past" key={offer.tradeId}>
                    <header className="offer__head">
                      <span
                        className={`offer__status offer__status--${offer.status === 1 ? 'done' : 'closed'}`}
                      >
                        {t(STATUS_LABELS[offer.status] ?? 'trd.status.closed')}
                      </span>
                      <span className="offer__who">
                        {fillSlots(t(offer.incoming ? 'trd.history.from' : 'trd.history.to'), {
                          name: (
                            <PlayerLink className="offer__partner" steamId={offer.withSteamId} persona={offer.with} />
                          ),
                        })}
                        {offer.counterOf && (
                          <span className="offer__counter-tag">
                            {t(offer.incoming ? 'trd.history.theirCounter' : 'trd.history.yourCounter')}
                          </span>
                        )}
                      </span>
                      <span className="offer__when">{formatWhen(offer.resolvedAt || offer.createdAt)}</span>
                    </header>
                    {/* A trade that ended itself says why -- "Cancelled" alone
                        reads as somebody's decision, and here nobody made one. */}
                    {offer.cancelReason && <p className="offer__reason">{offer.cancelReason}</p>}
                    {offer.note && (
                      <p className="offer__note">
                        <span className="overline offer__note-label">{t(offer.incoming ? 'trd.note.theyWrote' : 'trd.note.youWrote')}</span>
                        {offer.note}
                      </p>
                    )}
                    {/* Labelled like Received and Sent (8 Oct 2026); the two
                        sides used to sit here with nothing saying which was which. */}
                    <div className="offer__sides offer__sides--compact">
                      <div className="offer__side">
                        <SideLabel
                          lead={t('trd.youGive')}
                          itemCents={offer.givingCents}
                          moneyCents={offer.givingMoneyCents}
                          money={offer.givingMoney}
                          currency={trades?.money}
                        />
                        <OfferSide
                          items={offer.giving}
                          money={offer.givingMoney}
                          moneyCents={offer.givingMoneyCents}
                          images={images}
                          empty="—"
                          currency={trades?.money}
                          onInspect={inspect}
                        />
                      </div>
                      <span className="offer__arrow" aria-hidden="true">
                        &rarr;
                      </span>
                      <div className="offer__side">
                        <SideLabel
                          lead={t('trd.youGet')}
                          itemCents={offer.gettingCents}
                          moneyCents={offer.gettingMoneyCents}
                          money={offer.gettingMoney}
                          currency={trades?.money}
                        />
                        <OfferSide
                          items={offer.getting}
                          money={offer.gettingMoney}
                          moneyCents={offer.gettingMoneyCents}
                          images={images}
                          empty="—"
                          currency={trades?.money}
                          onInspect={inspect}
                        />
                      </div>
                    </div>
                  </li>
                ))}
              </ul>
            )}
          </>
        )}

        {notice && <p className="notice">{notice}</p>}
        {error && <p className="notice notice--warning">{error}</p>}
      </Panel>

      {tab === 'looking' && (
        <LookingFor
          images={images}
          requestImages={request}
          onCompose={setComposing}
          collapsed={collapsedWants}
          onToggleCollapsed={toggleCollapsedWant}
        />
      )}

      {confirming && (
        <ConfirmTradeModal
          offer={confirming}
          images={images}
          currency={trades?.money}
          busy={busy}
          error={confirmError}
          onConfirm={confirmAccept}
          onBack={() => setConfirming(null)}
          onInspect={inspect}
        />
      )}
      {inspector}
    </>
  );
}
