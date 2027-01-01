import { useCallback, useEffect, useState } from 'react';

import { Button } from './Button';
import { MoneyRead, moneyUnclear, unitsFormat } from './MoneyRead';
import { SettingSwitch } from './SettingSwitch';
import { RARITY_ORDER, rarityLabelKey } from '../pages/itemFilters';
import type { QuickOpenInstaRules } from '../bridge/types';
import { useI18n } from '../i18n/i18n';
import { withTypedLimit } from '../instaPriceLimit';
import { decimalsOf, readTypedMoney } from '../typedMoney';
import './InventoryFilterPanel.css';
import './QuickOpenInsta.css';

/**
 * The insta filter (19 Oct 2026): the quick open's "sell the junk straight
 * back" rules. With it on, the launcher quick sells whatever the run opened
 * that matches -- the same quote-then-sell as the Quick sell dialog, in
 * chunks the host accepts -- the moment the run ends, and the results card
 * says what went for how much. The launcher applies the rules
 * (quick_open_commands.cpp, inventory/quick-open); this only edits and stores them.
 *
 * Kept in this browser's storage, so the rules are there next time; the run
 * is sent them with every start.
 */

const STORAGE_KEY = 'cs.quickOpen.insta';

export const DEFAULT_INSTA: QuickOpenInstaRules = {
  enabled: false,
  rarities: ['Consumer', 'Industrial', 'Mil-Spec'],
  skins: true,
  stickers: false,
  maxPrice: 0,
  keepStatTrak: true,
  keepSouvenir: true,
  keepFloatUnder: 0,
  minRatePercent: 0,
};

function num(value: unknown, fallback: number, min: number, max: number): number {
  return typeof value === 'number' && Number.isFinite(value) ? Math.min(max, Math.max(min, value)) : fallback;
}

// Reads what the player picked for opening many cases.
export function readInstaRules(): QuickOpenInstaRules {
  try {
    const raw = localStorage.getItem(STORAGE_KEY);
    if (!raw) return DEFAULT_INSTA;
    const p = JSON.parse(raw) as Partial<QuickOpenInstaRules>;
    const bool = (value: unknown, fallback: boolean) => (typeof value === 'boolean' ? value : fallback);
    return {
      // The box starts empty again after a restart, so an unclear limit must not come back as "no limit".
      enabled: bool(p.enabled, DEFAULT_INSTA.enabled) && p.priceUnclear !== true,
      rarities: Array.isArray(p.rarities)
        ? p.rarities.filter((r): r is string => typeof r === 'string' && RARITY_ORDER.includes(r))
        : DEFAULT_INSTA.rarities,
      skins: bool(p.skins, DEFAULT_INSTA.skins),
      stickers: bool(p.stickers, DEFAULT_INSTA.stickers),
      maxPrice: num(p.maxPrice, 0, 0, 1e9),
      keepStatTrak: bool(p.keepStatTrak, DEFAULT_INSTA.keepStatTrak),
      keepSouvenir: bool(p.keepSouvenir, DEFAULT_INSTA.keepSouvenir),
      keepFloatUnder: num(p.keepFloatUnder, 0, 0, 1),
      minRatePercent: num(p.minRatePercent, 0, 0, 100),
    };
  } catch {
    return DEFAULT_INSTA;
  }
}

export function storeInstaRules(rules: QuickOpenInstaRules): void {
  try {
    localStorage.setItem(STORAGE_KEY, JSON.stringify(rules));
  } catch {
    /* storage blocked: the rules last until the page reloads */
  }
}

/** Whether the rules can sell anything at all. */
export function instaActive(rules: QuickOpenInstaRules): boolean {
  return rules.enabled && !rules.priceUnclear && rules.rarities.length > 0 && (rules.skins || rules.stickers);
}

function readNumber(raw: string): number | null {
  if (raw.trim() === '') return 0;
  const parsed = Number(raw.replace(',', '.'));
  return Number.isFinite(parsed) && parsed >= 0 ? parsed : null;
}

/** A typed number box: the text as typed, the number when it parses. `parse` stays the same function. */
function useNumberText(
  value: number,
  parse: (raw: string) => number | null = readNumber,
): [string, (text: string) => number | null, (text: string) => void] {
  const [text, setText] = useState(value > 0 ? String(value) : '');
  useEffect(() => {
    setText((current) => (current.trim() !== '' && parse(current) === value ? current : value > 0 ? String(value) : ''));
  }, [value, parse]);
  return [text, parse, setText];
}

export function QuickOpenInsta({
  rules,
  onChange,
  symbol,
  currency,
  disabled,
}: {
  rules: QuickOpenInstaRules;
  onChange: (next: QuickOpenInstaRules) => void;
  symbol: string;
  currency: string;
  disabled: boolean;
}) {
  const { t, language } = useI18n();
  const [editing, setEditing] = useState(false);
  const readPrice = useCallback((raw: string) => readTypedMoney(raw, symbol, decimalsOf(currency)), [symbol, currency]);
  const [priceText, parsePrice, setPriceText] = useNumberText(rules.maxPrice, readPrice);
  const [floatText, parseFloatText, setFloatText] = useNumberText(rules.keepFloatUnder);
  const [rateText, parseRate, setRateText] = useNumberText(rules.minRatePercent);

  const set = <K extends keyof QuickOpenInstaRules>(key: K, value: QuickOpenInstaRules[K]) =>
    onChange({ ...rules, [key]: value });
  const toggleRarity = (rarity: string) =>
    set(
      'rarities',
      rules.rarities.includes(rarity)
        ? rules.rarities.filter((r) => r !== rarity)
        : RARITY_ORDER.filter((r) => r === rarity || rules.rarities.includes(r)),
    );

  const rarityText = (rarity: string) => {
    const key = rarityLabelKey(rarity);
    return key ? t(key) : rarity;
  };

  // "Sells Consumer, Industrial, Mil-Spec skins worth up to £0.50. Keeps StatTrak™, Souvenir."
  const summary = (() => {
    if (!rules.enabled) return t('itm.qo.insta.off');
    if (rules.priceUnclear) return moneyUnclear(language, decimalsOf(currency));
    if (!instaActive(rules)) return t('itm.qo.insta.nothingPicked');
    const kinds =
      rules.skins && rules.stickers
        ? t('itm.qo.insta.kindBoth')
        : rules.stickers
          ? t('itm.qo.insta.kindStickers')
          : t('itm.qo.insta.kindSkins');
    let text = t('itm.qo.insta.sells')
      .replace('{rarities}', rules.rarities.map(rarityText).join(', '))
      .replace('{kinds}', kinds);
    if (rules.maxPrice > 0) {
      text += ` ${t('itm.qo.insta.under').replace('{price}', `${symbol}${rules.maxPrice}`)}`;
    }
    text += '.';
    const keeps: string[] = [];
    if (rules.keepStatTrak) keeps.push('StatTrak™');
    if (rules.keepSouvenir) keeps.push(t('am.souvenir'));
    if (rules.keepFloatUnder > 0) keeps.push(t('itm.qo.insta.floatsUnder').replace('{n}', String(rules.keepFloatUnder)));
    if (keeps.length > 0) text += ` ${t('itm.qo.insta.keeps').replace('{list}', keeps.join(', '))}`;
    if (rules.minRatePercent > 0) {
      text += ` ${t('itm.qo.insta.floorShort').replace('{n}', String(rules.minRatePercent))}`;
    }
    return text;
  })();

  return (
    <div className={`qo-insta${rules.enabled ? ' qo-insta--on' : ''}`}>
      <div className="qo-insta__head">
        <SettingSwitch
          label={t('itm.qo.insta.title')}
          hint={summary}
          checked={rules.enabled}
          disabled={disabled}
          onChange={(next) => {
            set('enabled', next);
            if (next && !instaActive({ ...rules, enabled: true })) setEditing(true);
          }}
        />
        <Button disabled={disabled} aria-expanded={editing} onClick={() => setEditing((open) => !open)}>
          {editing ? t('itm.qo.insta.done') : t('itm.qo.insta.edit')} {editing ? '▴' : '▾'}
        </Button>
      </div>

      {editing && (
        <div className="qo-insta__rules">
          <div className="qo-insta__group">
            <span className="overline inv-filters__label">{t('itm.qo.insta.rarities')}</span>
            <div className="inv-filters__chips">
              {RARITY_ORDER.map((rarity) => {
                const on = rules.rarities.includes(rarity);
                return (
                  <button
                    key={rarity}
                    type="button"
                    disabled={disabled}
                    className={`inv-filters__chip inv-filters__chip--rarity${on ? ' inv-filters__chip--on' : ''}`}
                    data-rarity={rarity}
                    aria-pressed={on}
                    onClick={() => toggleRarity(rarity)}
                  >
                    {rarityText(rarity)}
                  </button>
                );
              })}
            </div>
          </div>

          <div className="qo-insta__group qo-insta__group--row">
            <span className="overline inv-filters__label">{t('itm.qo.insta.kinds')}</span>
            <label className="qo-insta__check">
              <input type="checkbox" checked={rules.skins} disabled={disabled} onChange={(e) => set('skins', e.target.checked)} />
              {t('itm.qo.insta.skins')}
            </label>
            <label className="qo-insta__check">
              <input type="checkbox" checked={rules.stickers} disabled={disabled} onChange={(e) => set('stickers', e.target.checked)} />
              {t('itm.qo.insta.stickers')}
            </label>
          </div>

          <div className="qo-insta__group qo-insta__group--row">
            <label className="qo-insta__field">
              <span className="overline inv-filters__label">{t('itm.qo.insta.maxPrice')}</span>
              <span className="row__meta">{symbol}</span>
              <input
                className="field qo-insta__num"
                inputMode="decimal"
                placeholder="∞"
                value={priceText}
                disabled={disabled}
                onChange={(e) => {
                  setPriceText(e.target.value);
                  onChange(withTypedLimit(rules, parsePrice(e.target.value)));
                }}
              />
              <span className="row__meta">{currency}</span>
            </label>
            <MoneyRead text={priceText} format={unitsFormat(symbol, currency)} />
            <label className="qo-insta__field">
              <span className="overline inv-filters__label">{t('itm.qo.insta.keepFloat')}</span>
              <input
                className="field qo-insta__num"
                inputMode="decimal"
                placeholder="0.00"
                value={floatText}
                disabled={disabled}
                onChange={(e) => {
                  setFloatText(e.target.value);
                  const parsed = parseFloatText(e.target.value);
                  if (parsed !== null && parsed <= 1) set('keepFloatUnder', parsed);
                }}
              />
            </label>
          </div>

          <div className="qo-insta__group qo-insta__group--row">
            <label className="qo-insta__check">
              <input type="checkbox" checked={rules.keepStatTrak} disabled={disabled} onChange={(e) => set('keepStatTrak', e.target.checked)} />
              {t('itm.qo.insta.keepStatTrak')}
            </label>
            <label className="qo-insta__check">
              <input type="checkbox" checked={rules.keepSouvenir} disabled={disabled} onChange={(e) => set('keepSouvenir', e.target.checked)} />
              {t('itm.qo.insta.keepSouvenir')}
            </label>
          </div>

          <div className="qo-insta__group qo-insta__group--row">
            <label className="qo-insta__field">
              <span className="overline inv-filters__label">{t('itm.qo.insta.minRate')}</span>
              <input
                className="field qo-insta__num"
                inputMode="decimal"
                placeholder="0"
                value={rateText}
                disabled={disabled}
                onChange={(e) => {
                  setRateText(e.target.value);
                  const parsed = parseRate(e.target.value);
                  if (parsed !== null && parsed <= 100) set('minRatePercent', parsed);
                }}
              />
              <span className="row__meta">%</span>
            </label>
            <Button disabled={disabled} onClick={() => onChange({ ...DEFAULT_INSTA, enabled: rules.enabled })}>
              {t('itm.qo.insta.reset')}
            </Button>
          </div>
          <p className="row__meta row__meta--wrap qo-insta__note">{t('itm.qo.insta.rateNote')}</p>
        </div>
      )}
    </div>
  );
}
