import { formatMoney, parseMoney } from '../money';
import type { MoneyFormat } from '../money';
import { MONEY_READ_WORDS } from '../moneyReadWords';
import { decimalsOf } from '../typedMoney';
import { useI18n } from '../i18n/i18n';
import type { LanguageCode } from '../i18n/catalog';

/** An amount typed and sent in its own currency, not in wallet cents. */
export function unitsFormat(symbol: string, currency: string): MoneyFormat {
  return { code: currency, symbol, rateFromUsd: 1, decimals: decimalsOf(currency) };
}

/** "We can't be sure how much this is. Type it like 1250.00" */
export function moneyUnclear(language: LanguageCode, decimals: number): string {
  return MONEY_READ_WORDS[language].unclear.replace('{example}', () => (decimals === 0 ? '1250' : '1250.00'));
}

/**
 * The amount as we understood it, under every box where money is typed
 * (29 Dec 2026), so it is seen before it is sent. Says how to type it when we
 * can't be sure (typedMoney.ts). Nothing while the box is empty.
 */
export function MoneyRead({
  text,
  format,
  english = false,
}: {
  text: string;
  format: MoneyFormat;
  /** Admin pages are English only. */
  english?: boolean;
}) {
  const { language } = useI18n();
  if (text.trim() === '') return null;
  const shown = english ? 'en' : language;
  const cents = parseMoney(text, format);
  // Functions, so a "$" in an amount is never read as a pattern.
  return (
    <span className={cents === null ? 'notice notice--warning' : 'row__meta row__meta--wrap'} role="status">
      {cents === null
        ? moneyUnclear(shown, format.decimals)
        : MONEY_READ_WORDS[shown].read.replace('{amount}', () => formatMoney(cents, format))}
    </span>
  );
}
