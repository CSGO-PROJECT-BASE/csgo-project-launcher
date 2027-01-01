/**
 * What a typed amount of money means (29 Dec 2026).
 *
 * Half of our players write twelve and a half as "12,50", the other half as
 * "12.50". The old reading dropped every comma, so "12,50" became 1,250, and
 * some boxes turned the first comma into a point, so "1,250" became 1.25.
 *
 * The rule, the same for a comma and a point:
 *   one or two digits after the last sign are the pence:  12,50  12.5  0,99
 *   both signs: the last one starts the pence, the other must stand in front
 *   of whole groups of three:                              1,250.00  1.250,00
 *   the same sign more than once: groups of three:         1,250,000
 *   ONE sign with three digits after it (1,250 or 1.250) can be read two ways.
 *   It is refused, never guessed; the box says how to type it. In a currency
 *   without pence (yen) it can only be a thousand.
 * Everything else is refused too. A space may only stand between groups.
 */

const GROUPS = /^[1-9]\d{0,2}(?:([.,\s])\d{3})(?:\1\d{3})*$/;

/** The amount in whole units (12.5), or null when it is not one we can be sure of. Blank is 0. */
export function readTypedMoney(text: string, symbol: string, decimals: number): number | null {
  let typed = text.trim();
  // The currency's sign, in front or behind ("12.50 €"), once.
  for (const sign of [symbol.trim(), '$']) {
    if (sign === '') continue;
    if (typed.startsWith(sign)) typed = typed.slice(sign.length).trim();
    else if (typed.endsWith(sign)) typed = typed.slice(0, -sign.length).trim();
    else continue;
    break;
  }
  if (typed === '') return 0;

  let whole = typed;
  let pence = '';
  const last = Math.max(typed.lastIndexOf('.'), typed.lastIndexOf(','));
  if (last >= 0) {
    const after = typed.slice(last + 1);
    const before = typed.slice(0, last);
    if (!/^\d*$/.test(after)) return null;
    const signsBefore = /[.,]/.test(before);
    if (after.length <= 2 && !before.includes(typed.charAt(last))) {
      whole = before;
      pence = after;
      if (whole === '' && pence === '') return null;
    } else if (after.length !== 3 || !(signsBefore || decimals === 0)) {
      return null; // "1,250" with pence in the currency, "12.3456"
    }
  }
  if (pence.length > decimals) return null;
  if (whole !== '' && !/^\d+$/.test(whole) && !GROUPS.test(whole)) return null;

  const units = Number(`${whole.replace(/[.,\s]/g, '') || '0'}.${pence || '0'}`);
  return Number.isSafeInteger(Math.round(units * 100)) ? units : null;
}

/** For a box that holds units and may be empty: null for blank, NaN for an amount we can't be sure of. */
export function typedUnitsOrNaN(text: string, symbol: string, currency: string): number | null {
  if (text.trim() === '') return null;
  return readTypedMoney(text, symbol || signOf(currency), decimalsOf(currency)) ?? Number.NaN;
}

/** The signs of supported_currencies in inventory_pricing.cpp, for a caller that only knows the code. */
const SIGNS: Record<string, string> = { USD: '$', EUR: '€', GBP: '£', JPY: '¥', CAD: 'C$', AUD: 'A$', CNY: '¥' };

export function signOf(currency: string): string {
  return SIGNS[currency] ?? '';
}

/** The launcher's own table (supported_currencies in inventory_pricing.cpp): only yen has no pence. */
export function decimalsOf(currency: string): number {
  return currency === 'JPY' ? 0 : 2;
}
