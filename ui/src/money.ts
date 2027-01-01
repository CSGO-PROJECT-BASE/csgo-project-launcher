/**
 * Money formatting, mirrored from the launcher.
 *
 * THIS IS A MIRROR OF format_currency_value IN src/inventory_pricing.cpp, and
 * it exists for exactly one job: the handful of amounts this page DERIVES and
 * the launcher therefore could not have sent. The shop's confirm dialog works
 * out what is left after a purchase and how much somebody is short; no command
 * could precompute either, because both depend on which card was clicked.
 *
 * Every amount the launcher CAN send arrives already formatted, and those are
 * rendered as they came. Do not reach for this to reformat one of those.
 *
 * Kept line-by-line faithful rather than "close enough". Intl.NumberFormat
 * would be the obvious choice and is the wrong one here: it applies locale
 * grouping and symbol placement rules that the launcher's own formatter does
 * not, so the same amount would be written one way on a card and another way
 * in the dialog above it. Matching the launcher exactly -- comma grouping,
 * symbol always a prefix -- is the whole point.
 */

import { readTypedMoney } from './typedMoney';

/** The launcher's own description of the player's display currency. */
export interface MoneyFormat {
  code: string;
  symbol: string;
  /** US dollars -> this currency. The launcher's rate, not a live quote. */
  rateFromUsd: number;
  /** 2 for most currencies, 0 for yen. */
  decimals: number;
}

/**
 * `usdCents` in `format`'s currency.
 *
 * Negative clamps to zero, as the launcher's does: there is no amount of money
 * in this launcher that is meaningfully below nothing, and a "-£3.00" on a
 * shop card is a bug wearing a minus sign.
 */
export function formatMoney(usdCents: number, format: MoneyFormat): string {
  const cents = usdCents < 0 ? 0 : usdCents;
  const units = (cents / 100) * format.rateFromUsd;
  const scale = Math.pow(10, format.decimals);
  const scaled = Math.round(units * scale);
  const integerPart = Math.trunc(scaled / scale);
  const fractionalPart = Math.abs(scaled % scale);

  // Three-digit grouping with a comma, because that is what the launcher
  // does. See the note above about why this is not Intl.NumberFormat.
  const digits = String(integerPart);
  let grouped = '';
  for (let index = 0; index < digits.length; index += 1) {
    if (index > 0 && (digits.length - index) % 3 === 0) grouped += ',';
    grouped += digits[index];
  }

  if (format.decimals === 0) return format.symbol + grouped;
  return `${format.symbol}${grouped}.${String(fractionalPart).padStart(format.decimals, '0')}`;
}

/**
 * An amount typed in `format`'s currency -> US cents, or null when it is not
 * an amount.
 *
 * The inverse of formatMoney, for the one field a player TYPES money into (a
 * trade's cash line). The wallet is denominated in US cents, the player thinks
 * in the currency the launcher shows them, and the launcher converts admin
 * top-ups the same way: units x 100 / rateFromUsd, rounded to the cent, so
 * "£25.00" on a rate that does not divide cannot come back a penny short.
 *
 * Takes what the launcher prints, so a total pasted back in parses. How a comma
 * or a point is read, and what is refused, is in typedMoney.ts (29 Dec 2026).
 * An empty field is zero, not an error.
 */
export function parseMoney(text: string, format: MoneyFormat): number | null {
  const units = readTypedMoney(text, format.symbol, format.decimals);
  if (units === null || !(format.rateFromUsd > 0)) return null;
  return Math.round((units * 100) / format.rateFromUsd);
}
