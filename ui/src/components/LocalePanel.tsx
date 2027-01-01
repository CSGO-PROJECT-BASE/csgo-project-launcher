import { useMemo } from 'react';

import { Panel } from './Panel';
import { Select } from './Select';
import { useI18n } from '../i18n/i18n';
import { LANGUAGES } from '../i18n/catalog';
import type { LanguageCode } from '../i18n/catalog';
import './LocalePanel.css';

/**
 * Language and currency.
 *
 * TWO SETTINGS, NOT ONE, and that is the whole design of this panel. They are
 * different questions with different right answers, and they disagree
 * constantly: an English-language Windows in Ireland wants English and euros;
 * a Spanish-language Windows in the United States wants Spanish and dollars.
 * Deriving one from the other gets one of those wrong every time.
 *
 * "FOLLOW MY SYSTEM" IS THE DEFAULT AND IS A REAL OPTION -- not a synonym for
 * English. Choosing it stores an EMPTY value, so a player who moves country or
 * changes their Windows language keeps following it. Storing "the value the
 * machine said today" instead would silently freeze the choice on the day they
 * opened this page.
 *
 * The language list comes from the generated catalog, so a language added to
 * tools/i18n_catalog.json appears here with no change to this file -- and one
 * that is not in the catalog never appears, which is what stops the picker
 * offering a language that would render as a page of raw keys.
 */

/**
 * The currencies offered.
 *
 * A short, curated list rather than all 180 ISO 4217 codes: a dropdown of 180
 * is not a choice anybody makes, and the community is priced for a handful of
 * regions. Anything the player's Windows reports that is not here still WORKS
 * -- it is their default and it formats correctly; it simply is not in the
 * list, and "Follow my system" is how they keep it.
 */
const CURRENCIES = [
  'USD', 'EUR', 'GBP', 'CAD', 'AUD', 'BRL', 'RUB', 'TRY', 'PLN', 'SEK', 'NOK', 'JPY', 'CNY',
] as const;

/**
 * Each language in its own words. A picker that lists "German" to somebody who
 * switched to Arabic by accident is a picker they cannot read their way back
 * out of; "Deutsch" and "العربية" read the same in every language. Falls back
 * to the catalog's English name for a language added before this table learns it.
 */
const NATIVE_NAMES: Partial<Record<LanguageCode, string>> = {
  ar: 'العربية',
  zh: '中文',
  en: 'English',
  fr: 'Français',
  de: 'Deutsch',
  it: 'Italiano',
  pt: 'Português',
  ru: 'Русский',
  es: 'Español',
  tr: 'Türkçe',
};

function nativeName(code: LanguageCode, fallback: string): string {
  return NATIVE_NAMES[code] ?? fallback;
}

// Language and currency.
export function LocalePanel() {
  const { t, language, storedLanguage, storedCurrency, setLanguage, setCurrency, money } =
    useI18n();
  const languageOptions = useMemo(
    () => [
      // The empty value IS "follow my system" -- see the note above.
      { value: '', label: t('settings.followSystem') },
      ...LANGUAGES.map((entry) => ({ value: entry.code, label: nativeName(entry.code, entry.name) })),
    ],
    [t],
  );
  const currencyOptions = useMemo(
    () => [
      { value: '', label: t('settings.followSystem') },
      ...CURRENCIES.map((code) => ({ value: code, label: code })),
    ],
    [t],
  );

  return (
    <Panel id="settings-language" title={t('settings.language.section')} subtitle={t('settings.language.description')}>
      <div className="locale">
        <label className="locale__field">
          <span className="overline">{t('settings.language.dropdown')}</span>
          <Select
            className="locale__select"
            value={storedLanguage}
            options={languageOptions}
            aria-label={t('settings.language.dropdown')}
            onChange={setLanguage}
          />
          {storedLanguage === '' && (
            <span className="locale__hint">
              {t('settings.language.current')}: {nativeName(language, LANGUAGES.find((l) => l.code === language)?.name ?? language)}
            </span>
          )}
        </label>

        <label className="locale__field">
          <span className="overline">{t('settings.currency.section')}</span>
          <Select
            className="locale__select"
            value={storedCurrency}
            options={currencyOptions}
            aria-label={t('settings.currency.section')}
            onChange={setCurrency}
          />
          {/* A worked example rather than the code alone. "EUR" tells somebody
              nothing about whether they will see €1,234.56 or 1.234,56 €, and
              that difference is the entire point of the setting. The example
              has pennies of its own (8 Oct 2026): 1234.5 came out as
              "£1,234.5", because money() leaves off a trailing zero. */}
          <span className="locale__hint">
            {t('settings.currency.description')}{' '}
            {t('settings.currency.example').replace('{amount}', money(1234.56))}
          </span>
        </label>
      </div>
    </Panel>
  );
}
