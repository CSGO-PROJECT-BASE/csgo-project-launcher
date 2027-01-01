import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import type { ReactNode } from 'react';

import { Button } from '../components/Button';
import { Panel } from '../components/Panel';
import { Select } from '../components/Select';
import { CaseContentsPopover, useCaseContentsHover } from '../components/CaseContentsPopover';
import { bridge } from '../bridge/bridge';
import { useItemImages } from './inventoryImages';
// Rarity -> the class that colours a card's edge. The inventory's own table.
import { rarityClass } from '../components/ItemCard';
import { rarityLabelKey } from './itemFilters';
import { useI18n } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import type {
  BridgeStatus,
  MoneyFormat,
  ShopCatalog,
  ShopFlashRound,
  ShopItem,
  ShopNameChange,
} from '../bridge/types';
import { formatMoney } from '../money';
import { seasonNameT } from '../season';
import { useProfileNav } from './profileNav';
import './Shop.css';

interface ShopProps {
  status: BridgeStatus;
  /**
   * Admin build + whitelisted (App.tsx). The shelf is the same for everyone;
   * this only adds the stocking-up conveniences an admin had on the old
   * admin shelf -- the quick buy on every card and a remembered quantity.
   * (Since 11 Nov 2026 everybody gets the 100 / 250 / 500 / 1,000 presets and
   * the 1,000 ceiling.)
   */
  admin?: boolean;
}

/**
 * The shop: every case, sticker capsule and souvenir package the price sheet
 * can value, at the sheet's own figure, plus whatever flash rounds are running
 * right now and the tools shelf.
 *
 * 6 Nov 2026: this is the admin shelf of 6 Oct made the shop itself. The
 * season's curated four-and-four, the per-player shelf with its refresh
 * tokens, the weekly unlock and the key surcharge are gone; what is left is
 * a catalogue with a search box, a kind filter, a sort, a "CS:GO era only"
 * switch (on by default) and pages of 48, with artwork requested only for
 * the page on screen.
 *
 * WHAT THE PAGE MAY AND MAY NOT DECIDE. It sends a NAME -- and, for a flash
 * round, that round's id -- and never a price. Prices, the stock claim, the
 * balance check, the debit and the grant all happen natively (see
 * shop/purchase) and on the host. The balance shown next to a button here is
 * for the player's benefit; it is not what stops an overdraft, and a page that
 * could set its own price would be a page that could set its own price. The
 * same goes for the "3 left" on a flash card: it is the last number the
 * launcher gave us, and the click is what finds out whether it is still true.
 *
 * THREE SECTIONS, IN THIS ORDER. Flash rounds first, and only while one is
 * live: they are the one thing on this page that ends, and under four hundred
 * cards nobody would scroll to find them. The catalogue next, because it is
 * what somebody came for. The tools -- a name tag, a storage unit -- last of
 * all, because nobody comes to a shop for a name tag and the row is always
 * there.
 *
 * The visual language is the inventory's, deliberately: the same rarity edge,
 * the same card proportions, the same artwork path (`items/images` by opaque
 * key). A case in the shop and the same case in your inventory are the same
 * object, and the two pages should not draw it two ways.
 */

type Kind = 'all' | 'case' | 'capsule' | 'souvenir';
type Sort = 'name' | 'priceAsc' | 'priceDesc';
const PAGE_SIZE = 48;

/** A rarity word from the launcher, translated when the catalogue knows it. */
function rarityText(rarity: string, t: (key: MessageKey) => string): string {
  const key = rarityLabelKey(rarity);
  return key ? t(key) : rarity;
}

const KIND_LABEL: Record<'case' | 'capsule' | 'tool' | 'souvenir', MessageKey> = {
  case: 'shop.kind.case',
  capsule: 'shop.kind.capsule',
  tool: 'shop.kind.tool',
  souvenir: 'shop.kind.souvenir',
};

/**
 * There is no price formatter on this page any more, and that is the change.
 *
 * A shop price used to be an integer in an internal currency with no exchange
 * rate, so this page put it through the locale's NUMBER formatter and wrote
 * "CR" after it. Prices are money now -- US cents from the same price sheet
 * the inventory grid quotes -- and the launcher sends every one of them
 * already converted into the player's currency and already written out. The
 * page renders `item.price`, and does not have an opinion about how money
 * looks.
 *
 * The two exceptions are in ConfirmDialog, which derives "after this purchase"
 * and "you are N short". Neither could have been precomputed, because both
 * depend on which card was clicked. Those go through formatMoney (see
 * ui/src/money.ts), which is a mirror of the launcher's own formatter for
 * exactly that reason.
 */

/** Whole days, hours, minutes and seconds in a span of seconds. */
function splitRemaining(seconds: number) {
  const clamped = Math.max(0, Math.floor(seconds));
  return {
    days: Math.floor(clamped / 86400),
    hours: Math.floor((clamped % 86400) / 3600),
    minutes: Math.floor((clamped % 3600) / 60),
    seconds: clamped % 60,
    total: clamped,
  };
}

const pad = (value: number) => String(value).padStart(2, '0');

/**
 * Seconds remaining until `deadline`, ticking once a second.
 *
 * IT COUNTS FROM THE LAUNCHER'S CLOCK, not this machine's. The catalog carries
 * the launcher's `now`; the offset between that and the browser's is measured
 * when the catalog arrives, and every tick afterwards is local arithmetic. A
 * player whose PC clock is an hour out sees the same countdown as everybody
 * else -- which matters, because the launcher is what will refuse a purchase
 * one second after a flash round closes.
 *
 * One interval per hook, cleared on unmount. The page has a handful of these,
 * not hundreds, so a shared ticker would be machinery for its own sake.
 */
function useCountdown(deadline: number, launcherNow: number): number {
  // Measured once per catalog, not per tick: re-measuring every second would
  // make the offset follow the browser clock it exists to ignore.
  const skew = useMemo(
    () => (launcherNow > 0 ? launcherNow - Math.floor(Date.now() / 1000) : 0),
    [launcherNow],
  );

  const compute = useCallback(
    () => deadline - (Math.floor(Date.now() / 1000) + skew),
    [deadline, skew],
  );
  const [remaining, setRemaining] = useState(compute);

  useEffect(() => {
    setRemaining(compute());
    const timer = window.setInterval(() => setRemaining(compute()), 1000);
    return () => window.clearInterval(timer);
  }, [compute]);

  return remaining;
}

/**
 * The season clock.
 *
 * Days are shown always, including at zero, because a countdown whose fields
 * appear and disappear moves the numbers next to them around every time it
 * crosses a boundary -- and this thing is on screen for as long as the shop is.
 */
function SeasonTimer({
  endsAt,
  now,
  season,
  name,
}: {
  endsAt: number;
  now: number;
  season: number;
  /**
   * The launcher's name for this season, which follows a rename.
   *
   * Falls back to deriving one from the number, for a launcher that predates
   * named seasons and does not send the field -- the same shape every other
   * carried-forward value on this bridge has.
   */
  name?: string;
}) {
  const { t } = useI18n();
  const remaining = useCountdown(endsAt, now);
  const parts = splitRemaining(remaining);
  const over = parts.total <= 0;

  return (
    <div className={`season-timer${over ? ' season-timer--over' : ''}`}>
      <div className="season-timer__head">
        <span className="overline season-timer__season">{name || seasonNameT(season, t)}</span>
        <span className="season-timer__label">
          {over ? t('itm.shop.seasonOver') : t('rewards.endsIn')}
        </span>
      </div>
      <div className="season-timer__clock" role="timer">
        {[
          // Units in words (8 Oct 2026); "DD HH MM SS" is a date format, not
          // something a player reads as days, hours, minutes and seconds.
          { value: parts.days, unit: 'itm.shop.clockDays' as MessageKey },
          { value: parts.hours, unit: 'itm.shop.clockHours' as MessageKey },
          { value: parts.minutes, unit: 'itm.shop.clockMins' as MessageKey },
          { value: parts.seconds, unit: 'itm.shop.clockSecs' as MessageKey },
        ].map((field) => (
          <span className="season-timer__field" key={field.unit}>
            <span className="season-timer__value">{pad(field.value)}</span>
            <span className="overline season-timer__unit">{t(field.unit)}</span>
          </span>
        ))}
      </div>
    </div>
  );
}

/**
 * The most units one purchase may buy, when the launcher has not said.
 *
 * The launcher sends the real ceiling with the catalogue (`maxBulk`: 1,000
 * for everybody since 11 Nov 2026 -- kMaxBulkPurchase / kMaxAdminBulkPurchase in
 * shop_commands.cpp) and clamps to it regardless of what arrives; this is
 * only the fallback for a launcher older than that field, so the stepper
 * cannot offer a number that would then be silently reduced.
 */
const MAX_BULK = 100;

/**
 * 18 Oct 2026: an admin's shelf remembers how many it last bought, so the box
 * (and the quick buy on every card) opens at that number instead of 1. Per
 * viewer, in this browser only; unreadable storage just means the ceiling.
 */
const QUANTITY_KEY = 'cs.adminShop.quantity';
// 11 Nov 2026: shown to everybody buying a container (not only admins), with
// the box still there to type any other number.
const QUANTITY_PRESETS = [100, 250, 500, 1000];

function rememberedQuantity(ceiling: number): number {
  try {
    const stored = Number(window.localStorage.getItem(QUANTITY_KEY));
    if (Number.isFinite(stored) && stored >= 1) return Math.min(Math.floor(stored), ceiling);
  } catch {
    // storage unavailable: the default below
  }
  return ceiling;
}

function rememberQuantity(count: number): void {
  try {
    window.localStorage.setItem(QUANTITY_KEY, String(count));
  } catch {
    // storage unavailable: remembered for this page only
  }
}

/**
 * The confirm step.
 *
 * A purchase spends a currency that takes weeks of missions to earn and cannot
 * be undone -- there is no sell-back. A one-click buy button on a grid of
 * cards is a misclick away from spending it, so the second click is the point
 * rather than friction.
 *
 * The balance AFTER is shown rather than the balance before, because "what
 * will I have left" is the question somebody is actually asking at this
 * moment.
 */
function ConfirmDialog({
  item,
  flash,
  balance,
  money,
  busy,
  error,
  quantity,
  onQuantity,
  onCancel,
  onConfirm,
  maxBulk = MAX_BULK,
  presets,
}: {
  item: ShopItem;
  flash: ShopFlashRound | null;
  balance: number;
  money: MoneyFormat;
  busy: boolean;
  error: string | null;
  quantity: number;
  onQuantity: (next: number) => void;
  onCancel: () => void;
  /** 7 Oct 2026: told how many the dialog is showing, so that is what is bought. */
  onConfirm: (count: number) => void;
  /** The most one purchase may buy: the launcher's ceiling for this account. */
  maxBulk?: number;
  /**
   * 18 Oct 2026: one-press quantities under the stepper, plus Max -- as many
   * as the ceiling allows. 11 Nov 2026: 100 / 250 / 500 / 1,000 for every
   * player buying a container, not only admins.
   */
  presets?: number[];
}) {
  const { t, number } = useI18n();

  /**
   * The ceiling on this particular purchase.
   *
   * Three limits, and the smallest wins: maxBulk (the launcher's own, and the
   * reason it exists is that one click should not empty a wallet), what the
   * balance can actually cover, and -- inside a flash round -- what is left of
   * the global stock. Capping the STEPPER rather than refusing afterwards is
   * the difference between a control that cannot be used wrongly and a dialog
   * that tells you off.
   *
   * At least 1 in every case, so a player who cannot afford one still sees the
   * "you are short" line below rather than a stepper pinned at zero with no
   * explanation.
   */
  const affordableUnits = item.priceCents > 0 ? Math.floor(balance / item.priceCents) : maxBulk;
  // A FLASH ROUND IS ONE PER PURCHASE. The stock is global and deliberately
  // small, and the whole shape of a round is a handful of units and a queue of
  // people wanting them -- one click taking ten of twelve turns that into a
  // race won by whoever types fastest. The launcher pins it to 1 as well; this
  // is what stops the control offering something that would be silently
  // reduced.
  const bulkAllowed = flash === null;
  const maxUnits = bulkAllowed ? Math.max(1, Math.min(maxBulk, affordableUnits)) : 1;
  const count = Math.max(1, Math.min(quantity, maxUnits));

  // Cents for the arithmetic, always. The formatted strings beside them are
  // the launcher's and are never parsed back into numbers.
  const lineTotal = item.priceCents * count;
  const affordable = balance >= lineTotal;
  const after = balance - lineTotal;
  const short = lineTotal - balance;

  // Escape cancels. A modal that can only be dismissed by finding its Cancel
  // button is a modal people click Confirm on to get rid of.
  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === 'Escape' && !busy) onCancel();
    };
    document.addEventListener('keydown', onKeyDown);
    return () => document.removeEventListener('keydown', onKeyDown);
  }, [busy, onCancel]);

  return (
    <div
      className="shop-modal"
      role="dialog"
      aria-modal="true"
      aria-label={t('itm.shop.confirmAria').replace('{name}', item.name)}
    >
      <div className={`shop-modal__card${flash ? ' shop-modal__card--flash' : ''}`}>
        <p className="overline">{flash ? t('itm.shop.confirmFlash') : t('shop.confirm')}</p>
        <h3 className="shop-modal__name">{item.name}</h3>

        {/* How many. A stepper with a typed field between its buttons, because
            both ways of asking are real: +/- for two or three, typing for
            fifty. The field is held to the same ceiling as the buttons rather
            than validated after the fact. */}
        {bulkAllowed && (
        <div className="shop-qty">
          <span className="overline shop-qty__label">{t('itm.shop.quantity')}</span>
          <div className="shop-qty__control">
            <button
              type="button"
              className="shop-qty__step"
              aria-label={t('itm.shop.fewer')}
              disabled={busy || count <= 1}
              onClick={() => onQuantity(count - 1)}
            >
              −
            </button>
            <input
              className="field shop-qty__input"
              type="text"
              inputMode="numeric"
              value={String(count)}
              aria-label={t('itm.shop.quantity')}
              spellCheck={false}
              autoComplete="off"
              disabled={busy}
              onChange={(event) => {
                // Digits only, and an empty box reads as 1 rather than as
                // NaN -- somebody clearing the field to type a new number
                // should not see the totals blank out mid-keystroke.
                const digits = event.target.value.replace(/[^0-9]/g, '');
                onQuantity(digits === '' ? 1 : Math.min(Number(digits), maxUnits));
              }}
            />
            <button
              type="button"
              className="shop-qty__step"
              aria-label={t('itm.shop.more')}
              disabled={busy || count >= maxUnits}
              onClick={() => onQuantity(count + 1)}
            >
              +
            </button>
          </div>
          <span className="shop-qty__cap">
            {/* Says WHICH limit is the binding one, because "max 4" with no
                reason reads as a bug when the shelf says 100. */}
            {maxUnits >= maxBulk
              ? t('itm.shop.upTo').replace('{n}', number(maxBulk))
              : t('itm.shop.covers').replace('{n}', number(maxUnits))}
          </span>
          {presets && presets.length > 0 && (
            <div className="shop-qty__presets">
              {presets.map((preset) => (
                <button
                  key={preset}
                  type="button"
                  className={`shop-qty__preset${count === Math.min(preset, maxUnits) ? ' shop-qty__preset--on' : ''}`}
                  disabled={busy || preset > maxUnits}
                  onClick={() => onQuantity(Math.min(preset, maxUnits))}
                >
                  {number(preset)}
                </button>
              ))}
              <button
                type="button"
                className={`shop-qty__preset${count === maxUnits ? ' shop-qty__preset--on' : ''}`}
                disabled={busy}
                onClick={() => onQuantity(maxUnits)}
              >
                {t('itm.shop.max')}
              </button>
            </div>
          )}
        </div>
        )}

        <dl className="shop-modal__ledger">
          <div>
            <dt className="overline">{t('shop.price')}</dt>
            <dd className="shop-modal__figure">
              {item.price}
              {count > 1 && <span className="shop-modal__each"> {t('itm.shop.each')}</span>}
            </dd>
          </div>
          {count > 1 && (
            <div>
              <dt className="overline">{t('itm.shop.total')}</dt>
              <dd className="shop-modal__figure">{formatMoney(lineTotal, money)}</dd>
            </div>
          )}
          <div>
            <dt className="overline">{t('shop.balance')}</dt>
            <dd className="shop-modal__figure">{formatMoney(balance, money)}</dd>
          </div>
          <div>
            <dt className="overline">{t('shop.after')}</dt>
            <dd className={`shop-modal__figure${affordable ? '' : ' shop-modal__figure--short'}`}>
              {formatMoney(after, money)}
            </dd>
          </div>
        </dl>

        {/* Said plainly at the moment of committing: the count is shared, and
            somebody else may take it first. Better here than as a surprise
            refusal after the click. */}
        {flash && (
          <p className="shop-modal__flash-note">
            {t('itm.shop.flashNote')
              .replace('{left}', number(flash.stockRemaining))
              .replace('{total}', number(flash.stockTotal))}
          </p>
        )}

        {!affordable && (
          <p className="notice notice--warning">
            {t('itm.shop.short').replace('{amount}', formatMoney(short, money))}
          </p>
        )}
        {error && <p className="notice notice--warning">{error}</p>}

        <div className="shop-modal__actions">
          <Button disabled={busy} onClick={onCancel}>
            {t('common.cancel')}
          </Button>
          <Button variant="primary" disabled={busy || !affordable} onClick={() => onConfirm(count)}>
            {busy
              ? t('itm.shop.purchasing')
              : count > 1
                ? t('itm.shop.buyN')
                    .replace('{n}', String(count))
                    .replace('{price}', formatMoney(lineTotal, money))
                : t('itm.shop.buyOne').replace('{price}', formatMoney(lineTotal, money))}
          </Button>
        </div>
      </div>
    </div>
  );
}

/**
 * A fresh request key for one Name Change purchase: 32 hex characters. The
 * host records it with the payment, so pressing the button again after a
 * dropped reply is answered with the first result rather than charged twice.
 */
function newRequestKey(): string {
  const bytes = new Uint8Array(16);
  crypto.getRandomValues(bytes);
  return Array.from(bytes, (b) => b.toString(16).padStart(2, '0')).join('');
}

/**
 * The Name Change card (27 Sep 2026). Names are locked once chosen, and this
 * is how a player changes theirs. Not an item -- nothing arrives in the
 * inventory -- so the plate shows the name itself rather than artwork.
 *
 * A player who has never chosen a name gets it free on their profile page,
 * so for them the card points there instead of selling anything.
 */
function NameChangeCard({
  offer,
  balance,
  onBuy,
  onOpenProfile,
}: {
  offer: ShopNameChange;
  balance: number;
  onBuy: () => void;
  onOpenProfile: () => void;
}) {
  const { t } = useI18n();
  const affordable = balance >= offer.priceCents;
  return (
    <article className="shop-card shop-card--name">
      <span className="shop-card__render shop-name__plate" aria-hidden="true">
        <span className="shop-name__current">{offer.currentName}</span>
        <span className="overline shop-card__kind">{t('shop.kind.service')}</span>
      </span>
      <span className="shop-card__name">{t('shop.name.title')}</span>
      <span className="shop-name__detail">
        {offer.nameChosen ? t('shop.name.detail') : t('shop.name.firstFree')}
      </span>
      <div className="shop-card__foot">
        <span className={`shop-card__price${affordable || !offer.nameChosen ? '' : ' shop-card__price--short'}`}>
          {offer.price}
        </span>
        {offer.nameChosen ? (
          <Button
            variant="primary"
            disabled={!affordable}
            title={affordable ? undefined : t('itm.shop.cantAfford')}
            onClick={onBuy}
          >
            {t('shop.buy')}
          </Button>
        ) : (
          <Button onClick={onOpenProfile}>{t('shop.name.openProfile')}</Button>
        )}
      </div>
    </article>
  );
}

/**
 * The Name Change confirm step: the new name, checked as it is typed against
 * the same rules the host applies (length, letters, digits and a few extras),
 * and what it costs against the balance. The host checks everything again,
 * including whether somebody else already has the name.
 */
function NameChangeDialog({
  offer,
  balance,
  money,
  busy,
  error,
  onCancel,
  onConfirm,
}: {
  offer: ShopNameChange;
  balance: number;
  money: MoneyFormat;
  busy: boolean;
  error: string | null;
  onCancel: () => void;
  onConfirm: (name: string) => void;
}) {
  const { t } = useI18n();
  const [draft, setDraft] = useState('');

  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === 'Escape' && !busy) onCancel();
    };
    document.addEventListener('keydown', onKeyDown);
    return () => document.removeEventListener('keydown', onKeyDown);
  }, [busy, onCancel]);

  const trimmed = draft.trim().replace(/\s+/g, ' ');
  const length = [...trimmed].length;
  const empty = trimmed === '';
  const same = trimmed === offer.currentName;
  const tooShort = !empty && length < offer.minLength;
  const tooLong = length > offer.maxLength;
  const badCharacters = [...trimmed].filter(
    (ch) => !/^[A-Za-z0-9]$/.test(ch) && !offer.allowedExtra.includes(ch),
  );
  const badCharacterList = [...new Set(badCharacters)].join(' ');
  const nameOk = !empty && !same && !tooShort && !tooLong && badCharacters.length === 0;

  const affordable = balance >= offer.priceCents;
  const after = balance - offer.priceCents;
  const short = offer.priceCents - balance;
  const canBuy = !busy && nameOk && affordable;

  const submit = () => {
    if (canBuy) onConfirm(trimmed);
  };

  const hintBad = tooShort || tooLong || badCharacters.length > 0 || same;
  const hint =
    badCharacters.length > 0
      ? t('prf.name.badChars').replace('{chars}', badCharacterList)
      : tooLong
        ? t('prf.name.tooLong').replace('{n}', String(offer.maxLength))
        : tooShort
          ? t('prf.name.tooShort').replace('{n}', String(offer.minLength))
          : same
            ? t('shop.name.same')
            : t('shop.name.rules')
                .replace('{min}', String(offer.minLength))
                .replace('{max}', String(offer.maxLength));

  return (
    <div className="shop-modal" role="dialog" aria-modal="true" aria-label={t('shop.name.title')}>
      <div className="shop-modal__card">
        <p className="overline">{t('shop.confirm')}</p>
        <h3 className="shop-modal__name">{t('shop.name.title')}</h3>

        <div className="shop-name__field">
          <span className="overline">{t('shop.name.current')}</span>
          <span className="shop-name__current-line">{offer.currentName}</span>
        </div>
        <label className="shop-name__field">
          <span className="overline">{t('shop.name.new')}</span>
          <input
            className="field"
            type="text"
            value={draft}
            maxLength={offer.maxLength + 8}
            spellCheck={false}
            autoComplete="off"
            autoFocus
            placeholder={t('shop.name.placeholder')}
            onChange={(event) => setDraft(event.target.value)}
            onKeyDown={(event) => {
              if (event.key === 'Enter') submit();
            }}
          />
        </label>
        <p className={`shop-name__hint${hintBad ? ' shop-name__hint--bad' : ''}`}>{hint}</p>

        <dl className="shop-modal__ledger">
          <div>
            <dt className="overline">{t('shop.price')}</dt>
            <dd className="shop-modal__figure">{offer.price}</dd>
          </div>
          <div>
            <dt className="overline">{t('shop.balance')}</dt>
            <dd className="shop-modal__figure">{formatMoney(balance, money)}</dd>
          </div>
          <div>
            <dt className="overline">{t('shop.after')}</dt>
            <dd className={`shop-modal__figure${affordable ? '' : ' shop-modal__figure--short'}`}>
              {formatMoney(after, money)}
            </dd>
          </div>
        </dl>

        <p className="shop-name__note">{t('shop.name.note')}</p>

        {!affordable && (
          <p className="notice notice--warning">
            {t('itm.shop.short').replace('{amount}', formatMoney(short, money))}
          </p>
        )}
        {error && <p className="notice notice--warning">{error}</p>}

        <div className="shop-modal__actions">
          <Button disabled={busy} onClick={onCancel}>
            {t('common.cancel')}
          </Button>
          <Button variant="primary" disabled={!canBuy} onClick={submit}>
            {busy ? t('shop.name.changing') : t('shop.name.buy').replace('{price}', offer.price)}
          </Button>
        </div>
      </div>
    </div>
  );
}

/** The artwork plate, shared by both card shapes. */
function CardArt({ image, badge }: { image: string | undefined; badge: string }) {
  const { t } = useI18n();
  const [artFailed, setArtFailed] = useState(false);
  const showArt = image !== undefined && image !== '' && !artFailed;
  return (
    <span className="shop-card__render">
      {showArt ? (
        <img
          className="shop-card__art"
          src={image}
          alt=""
          loading="lazy"
          draggable={false}
          onError={() => setArtFailed(true)}
        />
      ) : (
        /* A plate, not a broken image. Empty while the request is still in
           flight, so a slow resolve does not flash "No image" at somebody. */
        <span className="shop-card__art-placeholder">
          {image === undefined ? '' : t('itm.card.noImage')}
        </span>
      )}
      <span className="overline shop-card__kind">{badge}</span>
    </span>
  );
}

/**
 * An admin's quick buy: the remembered number, straight from the card, with
 * no dialog -- but still two presses, like Quick open's Open, because it
 * spends real wallet. The first press arms it for four seconds. English, like
 * every other admin control.
 */
function QuickBuy({
  count,
  disabled,
  onBuy,
}: {
  count: number;
  disabled: boolean;
  onBuy: () => void;
}) {
  const { number } = useI18n();
  const [armed, setArmed] = useState(false);
  useEffect(() => {
    if (!armed) return undefined;
    const timer = window.setTimeout(() => setArmed(false), 4000);
    return () => window.clearTimeout(timer);
  }, [armed]);
  useEffect(() => {
    if (disabled) setArmed(false);
  }, [disabled]);
  return (
    <Button
      variant={armed ? 'danger' : 'secondary'}
      disabled={disabled}
      title={armed ? 'Press again to buy' : `Buy ${number(count)} without opening the box`}
      onClick={() => {
        if (armed) {
          setArmed(false);
          onBuy();
        } else {
          setArmed(true);
        }
      }}
    >
      {armed ? `Confirm ${number(count)}?` : `×${number(count)}`}
    </Button>
  );
}

function ShopCard({
  item,
  image,
  balance,
  onBuy,
  footExtra,
  onPeek,
  onUnpeek,
}: {
  item: ShopItem;
  image: string | undefined;
  balance: number;
  onBuy: (item: ShopItem) => void;
  /** 18 Oct 2026: an extra control beside Buy (an admin's quick buy). */
  footExtra?: ReactNode;
  /** 22 Oct 2026: hovering a container shows what it can drop. */
  onPeek?: (name: string, card: HTMLElement) => void;
  onUnpeek?: () => void;
}) {
  const { t } = useI18n();
  const affordable = balance >= item.priceCents;
  const kind =
    item.kind === 'capsule' ? 'capsule' : item.kind === 'tool' ? 'tool' : item.kind === 'souvenir' ? 'souvenir' : 'case';

  return (
    <article
      className={`shop-card card--${rarityClass(item.rarity)}`}
      onPointerEnter={onPeek && item.kind !== 'tool' ? (event) => onPeek(item.name, event.currentTarget) : undefined}
      onPointerLeave={onUnpeek}
      onPointerDown={onUnpeek}
    >
      <CardArt image={image} badge={t(KIND_LABEL[kind])} />

      <span className="shop-card__name">{item.name}</span>
      <span className={`card__rarity card__rarity--${rarityClass(item.rarity)}`}>
        {rarityText(item.rarity, t)}
      </span>

      <div className="shop-card__foot">
        <span className={`shop-card__price${affordable ? '' : ' shop-card__price--short'}`}>
          {item.price}
        </span>
        <span className="shop-card__actions">
          {footExtra}
          <Button
            variant="primary"
            disabled={!affordable}
            title={affordable ? undefined : t('itm.shop.cantAfford')}
            onClick={() => onBuy(item)}
          >
            {t('shop.buy')}
          </Button>
        </span>
      </div>
    </article>
  );
}

/**
 * A flash round card.
 *
 * Three things a shelf card does not say, because all three are what makes this
 * one different: what is left of a GLOBAL count, what the price was, and how
 * long the round has to run. The countdown is per card because rounds do not
 * end together.
 */
function FlashCard({
  round,
  image,
  balance,
  launcherNow,
  onBuy,
  onPeek,
  onUnpeek,
}: {
  round: ShopFlashRound;
  image: string | undefined;
  balance: number;
  launcherNow: number;
  onBuy: (round: ShopFlashRound) => void;
  onPeek?: (name: string, card: HTMLElement) => void;
  onUnpeek?: () => void;
}) {
  const { t, number } = useI18n();
  const remaining = useCountdown(round.endsAt, launcherNow);
  const parts = splitRemaining(remaining);
  const affordable = balance >= round.priceCents;
  const soldOut = round.stockRemaining <= 0;
  const over = parts.total <= 0;
  const item = round.item;

  // The bar reads left-to-right as "taken", which is the direction the tension
  // runs. Percent of stock CLAIMED, not remaining.
  const claimed =
    round.stockTotal > 0 ? (round.stockTotal - round.stockRemaining) / round.stockTotal : 0;
  const scarce = round.stockTotal > 0 && round.stockRemaining / round.stockTotal <= 0.2;

  return (
    <article
      className={`shop-card shop-card--flash${over || soldOut ? ' shop-card--spent' : ''}`}
      onPointerEnter={onPeek && item.kind !== 'tool' ? (event) => onPeek(item.name, event.currentTarget) : undefined}
      onPointerLeave={onUnpeek}
      onPointerDown={onUnpeek}
    >
      <CardArt image={image} badge={t('itm.shop.flash')} />

      <span className="shop-card__name">{item.name}</span>
      <span className={`card__rarity card__rarity--${rarityClass(item.rarity)}`}>
        {rarityText(item.rarity, t)}
      </span>

      <div className="flash-card__stock">
        <div className="flash-card__bar" aria-hidden="true">
          <span
            className="flash-card__bar-fill"
            style={{ width: `${Math.round(claimed * 100)}%` }}
          />
        </div>
        <span className={`flash-card__left${scarce ? ' flash-card__left--scarce' : ''}`}>
          {soldOut
            ? t('itm.shop.soldOut')
            : t('itm.shop.left')
                .replace('{left}', number(round.stockRemaining))
                .replace('{total}', number(round.stockTotal))}
        </span>
      </div>

      <span className="flash-card__timer">
        {over ? (
          t('itm.shop.roundClosed')
        ) : (
          <>
            {t('itm.shop.endsIn')}{' '}
            <span className="flash-card__clock">
              {parts.days > 0 && `${parts.days}${t('time.daysShort')} `}
              {pad(parts.hours)}:{pad(parts.minutes)}:{pad(parts.seconds)}
            </span>
          </>
        )}
      </span>

      <div className="shop-card__foot">
        <span className={`shop-card__price${affordable ? '' : ' shop-card__price--short'}`}>
          {/* Only when there is a real shelf price to compare against. A flash
              round may sell something the shop does not otherwise stock, and a
              struck-through number nobody can check is a discount claim. */}
          {round.shelfPriceCents > round.priceCents && (
            <span className="flash-card__was">{round.shelfPrice}</span>
          )}
          {round.price}
        </span>
        <Button
          variant="danger"
          disabled={!affordable || soldOut || over}
          title={
            soldOut
              ? t('itm.shop.soldOut')
              : over
                ? t('itm.shop.roundEnded')
                : affordable
                  ? undefined
                  : t('itm.shop.cantAfford')
          }
          onClick={() => onBuy(round)}
        >
          {t('shop.buy')}
        </Button>
      </div>
    </article>
  );
}

/** What is being confirmed: a catalogue row, or the same row inside a flash round. */
type Pending = { item: ShopItem; flash: ShopFlashRound | null };

export function Shop({ status, admin = false }: ShopProps) {
  const { t, number } = useI18n();
  const [catalog, setCatalog] = useState<ShopCatalog | null>(null);
  const [error, setError] = useState<string | null>(null);
  // The catalogue's controls. "CS:GO era only" starts on: CS2-era containers
  // (Kilowatt Case and later) are sold, but they are not what this game is.
  const [query, setQuery] = useState('');
  const [kind, setKind] = useState<Kind>('all');
  const [sort, setSort] = useState<Sort>('name');
  const [csgoOnly, setCsgoOnly] = useState(true);
  const [page, setPage] = useState(0);
  const [confirming, setConfirming] = useState<Pending | null>(null);
  const [busy, setBusy] = useState(false);
  const [purchaseError, setPurchaseError] = useState<string | null>(null);
  const [receipt, setReceipt] = useState<string | null>(null);
  // An admin's quick buy failing shows on the shelf, under the receipt,
  // because there is no dialog open to show it in.
  const [quickError, setQuickError] = useState<string | null>(null);
  // Lives on the page rather than inside the dialog so it is reset by opening
  // one, not by the dialog's own mount: a second purchase of the same card
  // starts afresh rather than inheriting the last count. (An admin's starts
  // at the number they last bought.)
  const [quantity, setQuantity] = useState(1);
  const [lastQuantity, setLastQuantity] = useState(1);
  const { images, request } = useItemImages();
  // What a case can drop, on hover (22 Oct 2026).
  const contentsHover = useCaseContentsHover();
  const { openProfile } = useProfileNav();
  // The Name Change dialog. The request key is made when the dialog opens and
  // kept for every press inside it, so a retry after a lost reply is the same
  // purchase to the host, not a second one.
  const [naming, setNaming] = useState<string | null>(null);
  const [nameBusy, setNameBusy] = useState(false);
  const [nameError, setNameError] = useState<string | null>(null);

  // 7 Oct 2026: true once the shop has been read. One failed re-read (the
  // 30 second flash-round check, or the read after a purchase) used to throw
  // the shelf away and show "unavailable" -- and with the shelf gone the
  // 30 second check stopped too, so the page stayed like that until the
  // player left and came back. A shelf that has been shown now stays up.
  const loadedOnce = useRef(false);
  // 7 Oct 2026: two reads of the shop can come back the wrong way round (the
  // read after a purchase and the 30 second check, say). An answer asked for
  // earlier no longer replaces one asked for later, so the wallet and the
  // flash stock cannot step backwards.
  const loadOrder = useRef({ started: 0, shown: 0 });
  // 7 Oct 2026: the key of the purchase the confirm dialog is open for. Made
  // when the dialog opens (and again if the quantity is changed), and sent
  // unchanged if Buy is pressed again, so a purchase whose answer timed out
  // is not made a second time by trying again.
  const purchaseKey = useRef('');
  // When the re-read after a purchase finished. The inventory change that
  // same purchase causes arrives a moment later and used to read the whole
  // shelf a second time for the answer already on screen.
  const purchaseReadAt = useRef(0);
  const load = useCallback((afterPurchase = false) => {
    loadOrder.current.started += 1;
    const ticket = loadOrder.current.started;
    bridge
      .invoke('shop/catalog')
      .then((result) => {
        if (ticket < loadOrder.current.shown) return;
        loadOrder.current.shown = ticket;
        loadedOnce.current = true;
        if (afterPurchase) purchaseReadAt.current = Date.now();
        setCatalog(result);
        setError(null);
      })
      .catch((reason: unknown) => {
        if (loadedOnce.current || ticket < loadOrder.current.shown) return;
        setCatalog(null);
        setError(reason instanceof Error ? reason.message : String(reason));
      });
  }, []);

  useEffect(() => {
    if (status !== 'ready') return undefined;
    load();
    // Every price on this shelf is a string the launcher formatted at its own
    // rate, so a currency change is a re-read rather than a re-render. A
    // flash round scheduled or pulled (shop.changed) is a re-read too, and so
    // is a wallet change, which inventory.changed covers.
    const stopSettings = bridge.on('settings.changed', () => load());
    const stopShop = bridge.on('shop.changed', () => load());
    const stopInventory = bridge.on('inventory.changed', () => {
      // The first inventory change within 15 seconds of a purchase's own
      // re-read is that purchase arriving; the shelf already shows it.
      if (Date.now() - purchaseReadAt.current < 15000) {
        purchaseReadAt.current = 0;
        return;
      }
      load();
    });
    return () => {
      stopSettings();
      stopShop();
      stopInventory();
    };
  }, [status, load]);

  /**
   * Flash rounds go stale on their own -- one ends, another starts, somebody
   * else takes the last unit -- so the shelf is re-read on a slow timer while
   * any round is live. Thirty seconds: often enough that "2 left" is rarely a
   * lie for long, rare enough that it is not a poll worth calling a poll. The
   * click is still what decides; this only keeps the page honest between
   * clicks.
   */
  const hasFlash = (catalog?.flashRounds.length ?? 0) > 0;
  useEffect(() => {
    if (status !== 'ready' || !hasFlash) return undefined;
    // Not while the page is hidden behind a game (10 Nov 2026 sweep).
    const timer = window.setInterval(() => {
      if (document.visibilityState !== 'hidden') load();
    }, 30000);
    return () => window.clearInterval(timer);
  }, [status, hasFlash, load]);

  // The ceiling on one purchase, from the launcher (100, or 1,000 for an
  // admin); the fallback is for a launcher older than the field.
  const maxBulk = catalog?.maxBulk ?? MAX_BULK;

  // The catalogue as the controls leave it. Filtered and sorted once per
  // change, paged below; four hundred rows is nothing to a filter, and
  // artwork is what costs, so that is requested per page.
  const filtered = useMemo(() => {
    const needle = query.trim().toLowerCase();
    const list = (catalog?.items ?? []).filter((item) => {
      if (kind !== 'all' && item.kind !== kind) return false;
      if (csgoOnly && !item.csgoEra) return false;
      if (needle && !item.name.toLowerCase().includes(needle)) return false;
      return true;
    });
    list.sort((a, b) => {
      if (sort === 'priceAsc') return a.priceCents - b.priceCents || a.name.localeCompare(b.name);
      if (sort === 'priceDesc') return b.priceCents - a.priceCents || a.name.localeCompare(b.name);
      return a.name.localeCompare(b.name);
    });
    return list;
  }, [catalog, query, kind, sort, csgoOnly]);

  const pages = Math.max(1, Math.ceil(filtered.length / PAGE_SIZE));
  const current = Math.min(page, pages - 1);
  const shown = useMemo(
    () => filtered.slice(current * PAGE_SIZE, current * PAGE_SIZE + PAGE_SIZE),
    [filtered, current],
  );

  // Artwork for the page on screen, the flash rounds and the tools -- not
  // for the whole catalogue.
  const artKeys = useMemo(() => {
    const keys = shown.map((item) => item.artKey);
    for (const round of catalog?.flashRounds ?? []) {
      keys.push(round.item.artKey);
    }
    for (const tool of catalog?.tools ?? []) {
      keys.push(tool.artKey);
    }
    return keys.filter((key) => key !== '');
  }, [shown, catalog]);
  useEffect(() => {
    if (artKeys.length > 0) request(artKeys);
  }, [artKeys, request]);

  // One purchase, from the dialog or (admins, 18 Oct 2026) straight from a
  // card's quick buy. A dialog's failure shows in the dialog; a quick buy's
  // on the shelf, under the receipt.
  const runPurchase = useCallback(
    (pending: Pending, count: number, requestKey: string, fromDialog: boolean) => {
      setBusy(true);
      setPurchaseError(null);
      setQuickError(null);
      if (!fromDialog) setReceipt(null);
      bridge
        .invoke('shop/purchase', {
          name: pending.item.name,
          flashId: pending.flash?.flashId ?? '',
          // 7 Oct 2026: the number the dialog shows. The raw figure could be
          // higher than that after the balance dropped with the dialog open.
          quantity: count,
          requestKey,
          // 20 Dec 2026: the unit price on the card. The host refuses the buy
          // ("the price has changed") if its own price is higher.
          expectedCents: pending.flash ? pending.flash.priceCents : pending.item.priceCents,
        })
        .then((result) => {
          if (fromDialog) setConfirming(null);
          setReceipt(result.message);
          if (admin && pending.flash === null) {
            rememberQuantity(count);
            setLastQuantity(count);
          }
          // Re-read rather than decrementing the balance here: the launcher
          // owns the wallet AND the flash stock, and a local subtraction is a
          // second opinion about both.
          load(true);
        })
        .catch((reason: unknown) => {
          // Kept in the dialog rather than behind it: the player is looking
          // at the dialog, and closing it to show them why it failed would
          // lose the context they need to decide whether to try again. For a
          // flash round this is where "sold out" arrives, and it is the
          // host's word.
          const message = reason instanceof Error ? reason.message : String(reason);
          if (fromDialog) {
            setPurchaseError(message);
          } else {
            setQuickError(`${pending.item.name}: ${message}`);
          }
          load();
        })
        .finally(() => setBusy(false));
    },
    [admin, load],
  );

  const purchase = useCallback((count: number) => {
    if (confirming === null) return;
    if (purchaseKey.current === '') purchaseKey.current = newRequestKey();
    runPurchase(confirming, count, purchaseKey.current, true);
  }, [confirming, runPurchase]);

  const startNameChange = useCallback(() => {
    setNameError(null);
    setReceipt(null);
    setNaming(newRequestKey());
  }, []);

  // Buys a name change.
  const buyNameChange = useCallback(
    (name: string) => {
      if (naming === null) return;
      setNameBusy(true);
      setNameError(null);
      bridge
        .invoke('shop/name-change', { name, requestKey: naming })
        .then((result) => {
          setNaming(null);
          setReceipt(result.message);
          load();
        })
        .catch((reason: unknown) => {
          setNameError(reason instanceof Error ? reason.message : String(reason));
          load();
        })
        .finally(() => setNameBusy(false));
    },
    [naming, load],
  );

  const startPurchase = useCallback((item: ShopItem, flash: ShopFlashRound | null) => {
    setPurchaseError(null);
    setReceipt(null);
    // A player starts at one. An admin buying a container starts at the
    // number they last bought, held to the ceiling.
    setQuantity(admin && flash === null && item.kind !== 'tool' ? rememberedQuantity(maxBulk) : 1);
    purchaseKey.current = newRequestKey();
    setConfirming({ item, flash });
  }, [admin, maxBulk]);

  // An admin's remembered number, once the catalogue has said the ceiling.
  useEffect(() => {
    if (admin && catalog) setLastQuantity(rememberedQuantity(maxBulk));
  }, [admin, catalog, maxBulk]);

  if (status !== 'ready') {
    return (
      <Panel title={t('shop.title')}>
        <div className="empty-state">
          <p className="overline empty-state__title">{t('itm.common.notConnected')}</p>
          <p className="empty-state__detail">{t('itm.shop.notConnectedDetail')}</p>
        </div>
      </Panel>
    );
  }

  if (error !== null) {
    return (
      <Panel title={t('shop.title')}>
        <div className="empty-state">
          <p className="overline empty-state__title">{t('itm.shop.unavailable')}</p>
          <p className="empty-state__detail">{error}</p>
        </div>
      </Panel>
    );
  }

  if (catalog === null) {
    return (
      <Panel title={t('shop.title')}>
        <div className="empty-state">
          <p className="overline empty-state__title">{t('common.loading')}</p>
          <p className="empty-state__detail">{t('itm.shop.reading')}</p>
        </div>
      </Panel>
    );
  }

  if (!catalog.signedIn) {
    return (
      <Panel title={t('shop.title')}>
        <div className="empty-state">
          <p className="overline empty-state__title">{t('itm.common.notSignedIn')}</p>
          <p className="empty-state__detail">{t('itm.shop.notSignedInDetail')}</p>
        </div>
      </Panel>
    );
  }

  const imageFor = (item: ShopItem) => (item.artKey === '' ? '' : images.get(item.artKey));
  const nameOffer = catalog.nameChange?.available ? catalog.nameChange : null;
  const counts = catalog.counts ?? { cases: 0, capsules: 0, souvenirs: 0 };
  const kindOptions = [
    { value: 'all', label: t('shop.filter.all').replace('{n}', number(catalog.items.length)) },
    { value: 'case', label: t('shop.filter.cases').replace('{n}', number(counts.cases)) },
    { value: 'capsule', label: t('shop.filter.capsules').replace('{n}', number(counts.capsules)) },
    { value: 'souvenir', label: t('shop.filter.souvenirs').replace('{n}', number(counts.souvenirs)) },
  ];
  const sortOptions = [
    { value: 'name', label: t('shop.sort.name') },
    { value: 'priceAsc', label: t('shop.sort.priceAsc') },
    { value: 'priceDesc', label: t('shop.sort.priceDesc') },
  ];

  return (
    <>
      <Panel
        title={t('shop.title')}
        subtitle={t('shop.subtitle')}
        actions={
          <span className="shop__balance">{catalog.wallet}</span>
        }
      >
        <SeasonTimer
          season={catalog.season.number}
          name={catalog.season.displayName}
          endsAt={catalog.season.endsAt}
          now={catalog.season.now}
        />
        {receipt && <p className="notice notice--positive">{receipt}</p>}
        {quickError && <p className="notice notice--warning">{quickError}</p>}

        {/* First, and only when there is one. An empty red section teaches
            people to ignore the red; a live one above the catalogue is the
            one thing here that will not wait. */}
        {catalog.flashRounds.length > 0 && (
          <section className="shop-section shop-section--flash">
            <h3 className="shop-section__title shop-section__title--flash">{t('itm.shop.flashRounds')}</h3>
            <p className="shop-section__note shop-section__note--flash">
              {t('itm.shop.flashSectionNote')}
            </p>
            <div className="shop-grid">
              {catalog.flashRounds.map((round) => (
                <FlashCard
                  key={round.flashId}
                  round={round}
                  image={imageFor(round.item)}
                  balance={catalog.walletCents}
                  launcherNow={catalog.season.now}
                  onBuy={(chosen) => startPurchase(chosen.item, chosen)}
                  onPeek={contentsHover.enter}
                  onUnpeek={contentsHover.leave}
                />
              ))}
            </div>
          </section>
        )}

        {catalog.items.length === 0 ? (
          <div className="empty-state">
            <p className="overline empty-state__title">{t('itm.shop.nothing')}</p>
            <p className="empty-state__detail">{t('itm.shop.nothingDetail')}</p>
          </div>
        ) : (
          <section className="shop-section">
            <div className="shop-bar">
              <input
                className="field shop-bar__search"
                type="search"
                value={query}
                placeholder={t('shop.search')}
                aria-label={t('shop.search')}
                spellCheck={false}
                autoComplete="off"
                onChange={(event) => {
                  setQuery(event.target.value);
                  setPage(0);
                }}
              />
              <Select
                className="shop-bar__select"
                value={kind}
                options={kindOptions}
                onChange={(next) => {
                  setKind(next as Kind);
                  setPage(0);
                }}
              />
              <Select
                className="shop-bar__select"
                value={sort}
                options={sortOptions}
                onChange={(next) => setSort(next as Sort)}
              />
              <label className="shop-bar__toggle">
                <input
                  type="checkbox"
                  checked={csgoOnly}
                  onChange={(event) => {
                    setCsgoOnly(event.target.checked);
                    setPage(0);
                  }}
                />
                {t('shop.csgoOnly')}
              </label>
              <span className="shop-bar__count row__meta">
                {t('shop.showing')
                  .replace('{shown}', number(filtered.length))
                  .replace('{total}', number(catalog.items.length))}
              </span>
            </div>

            {shown.length === 0 ? (
              <div className="empty-state">
                <p className="overline empty-state__title">{t('shop.noMatch')}</p>
                <p className="empty-state__detail">{t('shop.noMatchDetail')}</p>
              </div>
            ) : (
              <div className="shop-grid">
                {shown.map((item) => {
                  // An admin's quick buy: the remembered number, or as many
                  // as the wallet covers when that is fewer.
                  const affordable =
                    item.priceCents > 0 ? Math.floor(catalog.walletCents / item.priceCents) : lastQuantity;
                  const quickCount = Math.min(lastQuantity, affordable);
                  return (
                    <ShopCard
                      key={item.name}
                      item={item}
                      image={imageFor(item)}
                      balance={catalog.walletCents}
                      footExtra={
                        admin ? (
                          <QuickBuy
                            count={Math.max(1, quickCount)}
                            disabled={busy || quickCount < 1}
                            onBuy={() => runPurchase({ item, flash: null }, quickCount, newRequestKey(), false)}
                          />
                        ) : undefined
                      }
                      onBuy={(chosen) => startPurchase(chosen, null)}
                      onPeek={contentsHover.enter}
                      onUnpeek={contentsHover.leave}
                    />
                  );
                })}
              </div>
            )}

            {pages > 1 && (
              <nav className="shop-pager" aria-label={t('itm.inv.pageOf').replace('{page}', String(current + 1)).replace('{pages}', String(pages))}>
                <Button disabled={current === 0} onClick={() => setPage(current - 1)}>
                  &lt; {t('itm.common.previous')}
                </Button>
                <span className="shop-pager__label">
                  {t('itm.inv.pageOf').replace('{page}', String(current + 1)).replace('{pages}', String(pages))}
                </span>
                <Button variant="primary" disabled={current + 1 >= pages} onClick={() => setPage(current + 1)}>
                  {t('itm.common.next')} &gt;
                </Button>
              </nav>
            )}
          </section>
        )}

        {/* The tools shelf: the last row. Fixed prices, always stocked. */}
        {(catalog.tools.length > 0 || nameOffer !== null) && (
          <section className="shop-section shop-section--tools">
            <h3 className="shop-section__title">{t('itm.shop.tools')}</h3>
            <div className="shop-grid">
              {catalog.tools.map((item) => (
                <ShopCard
                  key={item.name}
                  item={item}
                  image={imageFor(item)}
                  balance={catalog.walletCents}
                  onBuy={(chosen) => startPurchase(chosen, null)}
                />
              ))}
              {/* The Name Change: not an item, so its own card. */}
              {nameOffer !== null && (
                <NameChangeCard
                  offer={nameOffer}
                  balance={catalog.walletCents}
                  onBuy={startNameChange}
                  onOpenProfile={() => openProfile('')}
                />
              )}
            </div>
          </section>
        )}
      </Panel>

      {contentsHover.peek && (
        <CaseContentsPopover
          key={contentsHover.peek.name}
          name={contentsHover.peek.name}
          anchor={contentsHover.peek.anchor}
          images={images}
          requestImages={request}
        />
      )}

      {confirming && (
        <ConfirmDialog
          item={confirming.item}
          flash={confirming.flash}
          balance={catalog.walletCents}
          money={catalog.money}
          busy={busy}
          error={purchaseError}
          quantity={quantity}
          maxBulk={maxBulk}
          presets={confirming.flash === null && confirming.item.kind !== 'tool' ? QUANTITY_PRESETS : undefined}
          onQuantity={(next) => {
            // A different number is a different purchase, so it gets its own key.
            if (next !== quantity) purchaseKey.current = newRequestKey();
            setQuantity(next);
          }}
          onCancel={() => setConfirming(null)}
          onConfirm={purchase}
        />
      )}

      {naming !== null && nameOffer !== null && (
        <NameChangeDialog
          offer={nameOffer}
          balance={catalog.walletCents}
          money={catalog.money}
          busy={nameBusy}
          error={nameError}
          onCancel={() => setNaming(null)}
          onConfirm={buyNameChange}
        />
      )}
    </>
  );
}
