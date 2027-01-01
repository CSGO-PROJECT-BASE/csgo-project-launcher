import { createContext, useContext, useEffect, useMemo, useState } from 'react';
import type { ReactNode } from 'react';

import { bridge } from '../bridge/bridge';
import { setConnectionWords } from '../connectionWords';
import type { BridgeStatus } from '../bridge/types';
import { LANGUAGES } from './catalog';
import type { LanguageCode, MessageKey } from './catalog';
// English is the fallback for every other language, so it is always bundled.
// Every other language is its own small file, fetched only when a player
// actually uses it -- see the i18n plugin in vite.config.ts. Before this, all
// ten languages (about half of the launcher's script) were read and parsed on
// every start, by every player, to show one of them.
import ENGLISH from 'virtual:i18n/en';
import LANGUAGE_LOADERS from 'virtual:i18n/loaders';

/**
 * The launcher's translation and formatting layer.
 *
 * THREE THINGS, and they are separate on purpose:
 *
 *   language  which words are shown. Defaults to the language Windows is set
 *             to, overridable in Settings, persisted.
 *   currency  which currency prices are shown in. Defaults to the currency of
 *             the Windows REGION -- a different setting from the language, and
 *             one that disagrees with it constantly: an English-language
 *             Windows in Ireland is euros. Also overridable and persisted.
 *   locale    the BCP-47 tag Intl is given, for number, date and currency
 *             formatting. Derived from the language.
 *
 * BOTH DEFAULTS COME FROM THE MACHINE, resolved natively (see
 * locale_defaults.hpp) rather than from an IP lookup: the machine already knows
 * and asking it sends nothing anywhere.
 *
 * "FOLLOW MY SYSTEM" IS A REAL STATE. An empty stored value means "keep
 * following", and is stored as empty rather than resolved to whatever the
 * machine said on the day the player clicked -- so somebody who moves country
 * or changes their Windows language keeps following it. That is why `language`
 * and `systemLanguage` are separate fields here rather than one resolved
 * string.
 */

export interface I18n {
  /** The language actually in effect, after the system default is applied. */
  language: LanguageCode;
  /** What is STORED. Empty means "follow the system". */
  storedLanguage: string;
  /** The currency actually in effect. */
  currency: string;
  /** What is stored. Empty means "follow the system". */
  storedCurrency: string;
  /** The BCP-47 tag Intl is given. */
  locale: string;

  /** Translate. Falls back to English, then to the key. */
  t: (key: MessageKey) => string;
  /** Translate a count: the right plural form for `n` in this language, `{n}` still to fill. */
  count: (base: PluralBase, n: number) => string;
  /** Format a money amount in the chosen currency. */
  money: (amount: number) => string;
  /** Format a plain number with the locale's own grouping and digits. */
  number: (value: number, options?: Intl.NumberFormatOptions) => string;

  setLanguage: (code: string) => void;
  setCurrency: (code: string) => void;
}

const FALLBACK: LanguageCode = 'en';

function isKnownLanguage(code: string): code is LanguageCode {
  return LANGUAGES.some((language) => language.code === code);
}

/**
 * One key, one language.
 *
 * Falls back to English rather than to the key. A player whose language is
 * missing one string should see that string in English -- which they may well
 * read -- not `shop.kind.capsule`, which nobody reads. The key is only ever
 * shown when English is missing too, which means the catalog is broken and
 * saying so plainly is the right outcome.
 */
export function translate(key: MessageKey, language: LanguageCode): string {
  return TABLES[language]?.[key] ?? ENGLISH[key] ?? key;
}

/**
 * The start of a key that comes in plural forms: `auc.count` when the catalog
 * has `auc.count.other` (24 Dec 2026). Each such key has its forms side by
 * side, named as Intl.PluralRules names them: `.one`, `.two`, `.few`,
 * `.many` and `.other`.
 */
export type PluralBase = MessageKey extends infer K ? (K extends `${infer B}.other` ? B : never) : never;

/** Plural rules, built once per language: building one costs more than using it. */
const PLURAL_RULES = new Map<string, Intl.PluralRules>();
function pluralForm(language: LanguageCode, n: number): string {
  let rules = PLURAL_RULES.get(language);
  if (!rules) {
    try {
      rules = new Intl.PluralRules(language);
    } catch {
      rules = new Intl.PluralRules('en');
    }
    PLURAL_RULES.set(language, rules);
  }
  return rules.select(n);
}

/**
 * The words for a count, in the form that language uses for that number
 * (24 Dec 2026, "1 cases" on the play streak card). English has two forms,
 * Russian three, Arabic five, Chinese one. The `{n}` is left in for the
 * caller to fill, as with every other key. A form a key does not have falls
 * back to `.other`.
 */
export function translateCount(base: PluralBase, n: number, language: LanguageCode): string {
  const formed = `${base}.${pluralForm(language, n)}`;
  const key = (formed in ENGLISH ? formed : `${base}.other`) as MessageKey;
  return translate(key, language);
}

/** One language's words: key -> text. A key it does not carry falls back to English. */
type Table = Readonly<Partial<Record<string, string>>>;

/** The languages loaded so far. English is always here. */
const TABLES: Partial<Record<LanguageCode, Table>> = { [FALLBACK]: ENGLISH };
const LOADING: Partial<Record<LanguageCode, Promise<void>>> = {};

/**
 * Fetches one language's file, once. A failed fetch is forgotten so the next
 * attempt tries again; until then the words stay in the language already shown.
 */
function loadLanguage(code: LanguageCode): Promise<void> {
  if (TABLES[code]) return Promise.resolve();
  const loader = (LANGUAGE_LOADERS as Partial<Record<string, () => Promise<{ default: Table }>>>)[code];
  if (!loader) return Promise.reject(new Error(`No words for language '${code}'.`));
  let pending = LOADING[code];
  if (!pending) {
    pending = loader().then(
      (module) => {
        TABLES[code] = module.default;
      },
      (error: unknown) => {
        delete LOADING[code];
        throw error;
      },
    );
    LOADING[code] = pending;
  }
  return pending;
}

/**
 * Number formatters, kept by language and options (7 Oct 2026). One used to
 * be built for every single number drawn, and building one is far dearer
 * than using it.
 */
const NUMBER_FORMATS = new Map<string, Intl.NumberFormat>();
function numberFormat(locale: string, options?: Intl.NumberFormatOptions): Intl.NumberFormat {
  const key = options === undefined ? locale : `${locale} ${JSON.stringify(options)}`;
  let format = NUMBER_FORMATS.get(key);
  if (!format) {
    format = new Intl.NumberFormat(locale, options);
    NUMBER_FORMATS.set(key, format);
  }
  return format;
}

const I18nContext = createContext<I18n | null>(null);

/** The identity fallback, for a tree with no provider (tests, `npm run dev`). */
const NEUTRAL: I18n = {
  language: FALLBACK,
  storedLanguage: '',
  currency: 'USD',
  storedCurrency: '',
  locale: 'en',
  t: (key) => translate(key, FALLBACK),
  count: (base, n) => translateCount(base, n, FALLBACK),
  money: (amount) => String(amount),
  number: (value) => String(value),
  setLanguage: () => {},
  setCurrency: () => {},
};

export function useI18n(): I18n {
  return useContext(I18nContext) ?? NEUTRAL;
}

/** Just the count translator (24 Dec 2026): `count('auc.count', n).replace('{n}', ...)`. */
export function useCount(): (base: PluralBase, n: number) => string {
  return useI18n().count;
}

/** The common case: just the translator. */
export function useT(): (key: MessageKey) => string {
  return useI18n().t;
}

export function I18nProvider({
  status,
  children,
}: {
  status: BridgeStatus;
  children: ReactNode;
}) {
  const [storedLanguage, setStoredLanguage] = useState('');
  const [storedCurrency, setStoredCurrency] = useState('');
  const [systemLanguage, setSystemLanguage] = useState<string>(FALLBACK);
  const [systemCurrency, setSystemCurrency] = useState('USD');

  useEffect(() => {
    if (status !== 'ready') return;
    let cancelled = false;
    bridge
      .invoke('settings/get')
      .then((result) => {
        if (cancelled) return;
        setStoredLanguage(result.language ?? '');
        setStoredCurrency(result.currency ?? '');
        setSystemLanguage(result.systemLanguage || FALLBACK);
        setSystemCurrency(result.systemCurrency || 'USD');
      })
      .catch(() => {
        // Outside the launcher there is no machine to ask. English and USD
        // are the neutral answer, and the UI is fully usable in it.
      });
    return () => {
      cancelled = true;
    };
  }, [status]);

  const wanted = storedLanguage || systemLanguage;
  // A language Windows reports that the catalog does not carry -- Polish,
  // Japanese -- resolves to English rather than to a page of raw keys.
  const target: LanguageCode = isKnownLanguage(wanted) ? wanted : FALLBACK;
  // The language on screen. It becomes `target` once that language's words
  // have arrived (a few milliseconds, from the launcher's own folder); until
  // then the words already showing stay, so nothing flashes as raw keys.
  const [shown, setShown] = useState<LanguageCode>(FALLBACK);
  const language: LanguageCode = TABLES[target] ? target : shown;
  useEffect(() => {
    if (TABLES[target]) {
      setShown(target);
      return;
    }
    let live = true;
    loadLanguage(target).then(
      () => {
        if (live) setShown(target);
      },
      (error: unknown) => {
        console.warn(`[i18n] could not load language '${target}':`, error);
      },
    );
    return () => {
      live = false;
    };
  }, [target]);

  const value = useMemo<I18n>(() => {
    const currency = storedCurrency || systemCurrency || 'USD';
    const locale = language;

    // Built once per language/currency rather than per call: constructing an
    // Intl.NumberFormat is the expensive part, and formatting with an existing
    // one is nearly free. A price list re-creating one per row is the classic
    // way to make a grid janky.
    //
    // Built inside a try: the constructor THROWS for a currency code that is
    // not three letters (a hand-edited settings file saying "EURO", say).
    // This runs while drawing the provider that wraps the whole launcher, so
    // an uncaught throw here blanked every screen on every start. Without a
    // formatter, money() below writes the plain number and the code.
    let moneyFormat: Intl.NumberFormat | null = null;
    try {
      moneyFormat = new Intl.NumberFormat(locale, {
        style: 'currency',
        currency,
        // Whole units. Community prices are round numbers and a trailing ".00"
        // on every one of them is noise -- but a currency that genuinely needs
        // minor units for a fractional amount still gets them.
        maximumFractionDigits: 2,
        minimumFractionDigits: 0,
      });
    } catch {
      moneyFormat = null;
    }

    return {
      language,
      storedLanguage,
      currency,
      storedCurrency,
      locale,
      t: (key) => translate(key, language),
      count: (base, n) => translateCount(base, n, language),
      money: (amount) => {
        try {
          if (moneyFormat === null) return `${amount} ${currency}`;
          return moneyFormat.format(amount);
        } catch {
          // An invalid currency code from a locale nobody anticipated must
          // not blank a price. The number is still the truth.
          return `${amount} ${currency}`;
        }
      },
      number: (input, options) => numberFormat(locale, options).format(input),
      setLanguage: (code) => {
        setStoredLanguage(code);
        void bridge.invoke('settings/locale', { language: code }).catch((error: unknown) => {
          console.warn('[i18n] could not save language:', error);
        });
      },
      setCurrency: (code) => {
        setStoredCurrency(code);
        void bridge.invoke('settings/locale', { currency: code }).catch((error: unknown) => {
          console.warn('[i18n] could not save currency:', error);
        });
      },
    };
  }, [language, storedLanguage, storedCurrency, systemCurrency]);

  // The words bridge.ts uses when nothing answers (28 Dec 2026).
  useEffect(() => setConnectionWords(value.t), [value]);

  // `lang` on the document is what makes the browser hyphenate, quote and
  // select fonts correctly; `dir` is what makes Arabic lay out right-to-left.
  // Both are set here rather than in index.html because both change at runtime.
  useEffect(() => {
    document.documentElement.lang = value.language;
    document.documentElement.dir = value.language === 'ar' ? 'rtl' : 'ltr';
  }, [value.language]);

  return <I18nContext.Provider value={value}>{children}</I18nContext.Provider>;
}
