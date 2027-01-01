// The filters.

import { useCallback, useState } from 'react';
import type { ReactNode } from 'react';

import { useT } from '../../i18n/i18n';
import type { MessageKey } from '../../i18n/catalog';
import { WEAR_BUCKETS } from '../../wear';
import { FilterPill, OptionRow, RangeInputs } from '../FilterPill';
import { ChoiceList, useChoices } from './ChoiceList';
import { NO_SKIN_FILTERS, STICKER_SLOTS, ageFine, floatFine, ownerFine, patternFine } from './skinFilters';
import type { SkinFilters, SkinKind } from './skinFilters';
import { useSkinWords } from './SkinName';

type PillId =
  | 'kind' | 'float' | 'special' | 'pattern' | 'stickers' | 'rarity' | 'collection' | 'tournament' | 'source' | 'owner' | 'age';

const KINDS: { value: SkinKind; label: MessageKey }[] = [
  { value: 'weapon', label: 'itm.type.weapons' },
  { value: 'knife', label: 'skindb.kind.knives' },
  { value: 'glove', label: 'lo.slot.gloves' },
];

/** The website's rarity names: gold is knives and gloves, contraband the M4A4 | Howl. */
const RARITIES: { value: string; label: MessageKey; colour: string }[] = [
  { value: 'gold', label: 'itm.rarity.gold', colour: 'var(--rarity-gold)' },
  { value: 'contraband', label: 'itm.rarity.contraband', colour: 'var(--rarity-contraband)' },
  { value: 'covert', label: 'itm.rarity.covert', colour: 'var(--rarity-covert)' },
  { value: 'classified', label: 'itm.rarity.classified', colour: 'var(--rarity-classified)' },
  { value: 'restricted', label: 'itm.rarity.restricted', colour: 'var(--rarity-restricted)' },
  { value: 'mil-spec', label: 'itm.rarity.milspec', colour: 'var(--rarity-milspec)' },
  { value: 'industrial', label: 'itm.rarity.industrial', colour: 'var(--rarity-industrial)' },
  { value: 'consumer', label: 'itm.rarity.consumer', colour: 'var(--rarity-consumer)' },
];

const shortSticker = (name: string) => name.replace(/^Sticker \| /u, '');

const span = (min: string, max: string, least: string, most: string): string | null =>
  min.trim() === '' && max.trim() === '' ? null : `${min.trim() || least} \u2013 ${max.trim() || most}`;

/** The website's filters as the launcher's pills, each with its own small pop-out. */
export function SkinFilterBar({ filters, onChange }: { filters: SkinFilters; onChange: (next: SkinFilters) => void }) {
  const t = useT();
  const words = useSkinWords();
  const [open, setOpen] = useState<PillId | null>(null);
  const [slot, setSlot] = useState(0);
  const close = useCallback(() => setOpen(null), []);
  const set = (part: Partial<SkinFilters>) => onChange({ ...filters, ...part });
  const pickOne = (part: Partial<SkinFilters>) => {
    set(part);
    close();
  };

  const collections = useChoices('collections', open === 'collection');
  const stickers = useChoices('stickers', open === 'stickers');
  const tournaments = useChoices('tournaments', open === 'tournament');
  const sources = useChoices('sources', open === 'source');

  const pill = (id: PillId, label: string, summary: string | null, clear: Partial<SkinFilters>, children: ReactNode, wide = false) => (
    <FilterPill
      id={id}
      label={label}
      summary={summary}
      active={summary !== null}
      open={open === id}
      onOpen={setOpen}
      onClose={close}
      onClear={() => set(clear)}
      clearLabel={t('itm.flt.clearOne')}
      wide={wide}
    >
      {children}
    </FilterPill>
  );

  const band = WEAR_BUCKETS.find((bucket) => filters.floatMin === String(bucket.min) && filters.floatMax === String(bucket.max));
  const kind = KINDS.find((entry) => entry.value === filters.kind);
  const rarity = RARITIES.find((entry) => entry.value === filters.rarity);
  const special = [
    filters.statTrak && 'StatTrak\u2122',
    filters.souvenir && 'Souvenir',
    filters.normal && t('skindb.special.normal'),
  ].filter((word): word is string => Boolean(word));
  const chosenStickers = filters.stickers.filter(Boolean);
  const stickerSummary =
    chosenStickers.length === 0
      ? null
      : `${shortSticker(chosenStickers[0] ?? '')}${chosenStickers.length > 1 ? ` +${chosenStickers.length - 1}` : ''}`;
  const nameOf = (list: { choices: { value: string; label: string }[] | null }, value: string) =>
    list.choices?.find((choice) => choice.value === value)?.label ?? value;
  const any = JSON.stringify(filters) !== JSON.stringify(NO_SKIN_FILTERS);

  return (
    <div className="fbar" role="toolbar" aria-label={t('itm.flt.button')}>
      {pill('kind', t('itm.flt.type'), kind ? t(kind.label) : null, { kind: '' }, (
        <div className="fbar__list">
          {KINDS.map((entry) => (
            <OptionRow
              key={entry.value}
              radio
              on={filters.kind === entry.value}
              onClick={() => pickOne({ kind: filters.kind === entry.value ? '' : entry.value })}
            >
              {t(entry.label)}
            </OptionRow>
          ))}
        </div>
      ))}

      {pill('rarity', t('itm.flt.rarity'), rarity ? t(rarity.label) : null, { rarity: '' }, (
        <div className="fbar__list">
          {RARITIES.map((entry) => (
            <OptionRow
              key={entry.value}
              radio
              swatch={entry.colour}
              on={filters.rarity === entry.value}
              onClick={() => pickOne({ rarity: filters.rarity === entry.value ? '' : entry.value })}
            >
              {t(entry.label)}
            </OptionRow>
          ))}
        </div>
      ))}

      {pill(
        'float',
        t('itm.flt.float'),
        band ? band.short : span(filters.floatMin, filters.floatMax, '0', '1'),
        { floatMin: '', floatMax: '' },
        <div className="fbar__section">
          <div className="fbar__wears">
            {WEAR_BUCKETS.map((bucket) => {
              const on = bucket === band;
              return (
                <button
                  key={bucket.id}
                  type="button"
                  className={`fbar__wear${on ? ' fbar__wear--on' : ''}`}
                  aria-pressed={on}
                  title={t(bucket.labelKey)}
                  onClick={() =>
                    set(on ? { floatMin: '', floatMax: '' } : { floatMin: String(bucket.min), floatMax: String(bucket.max) })
                  }
                >
                  <span className="fbar__wear-short">{bucket.short}</span>
                  <span className="fbar__wear-range">{bucket.min.toFixed(2)}</span>
                </button>
              );
            })}
          </div>
          <RangeInputs
            min={filters.floatMin}
            max={filters.floatMax}
            minPlaceholder="0.00"
            maxPlaceholder="1.00"
            onMin={(floatMin) => set({ floatMin })}
            onMax={(floatMax) => set({ floatMax })}
            t={t}
          />
          {!floatFine(filters) && <p className="fbar__warn">{t('itm.flt.checkRanges')}</p>}
        </div>,
        true,
      )}

      {pill(
        'special',
        t('skindb.special'),
        special.length > 0 ? special.join(', ') : null,
        { statTrak: false, souvenir: false, normal: false },
        <div className="fbar__list">
          <OptionRow on={filters.statTrak} onClick={() => set({ statTrak: !filters.statTrak })}>
            {'StatTrak\u2122'}
          </OptionRow>
          <OptionRow on={filters.souvenir} onClick={() => set({ souvenir: !filters.souvenir })}>
            Souvenir
          </OptionRow>
          <OptionRow on={filters.normal} onClick={() => set({ normal: !filters.normal })}>
            {t('skindb.special.normal')}
          </OptionRow>
        </div>,
      )}

      {pill(
        'collection',
        t('itm.flt.collection'),
        filters.collection || null,
        { collection: '' },
        <div className="fbar__section">
          <ChoiceList
            {...collections}
            value={filters.collection}
            onPick={(collection) => pickOne({ collection })}
            placeholder={t('itm.clr.findCollection')}
          />
        </div>,
        true,
      )}

      {pill(
        'stickers',
        t('itm.type.stickers'),
        stickerSummary,
        { stickers: [] },
        <div className="fbar__section">
          <div className="skindb__slots" role="group" aria-label={t('itm.type.stickers')}>
            {Array.from({ length: STICKER_SLOTS }, (_, index) => {
              const name = filters.stickers[index] ?? '';
              return (
                <button
                  key={index}
                  type="button"
                  className={`fbar__wear${slot === index ? ' fbar__wear--on' : ''}`}
                  aria-pressed={slot === index}
                  title={name ? shortSticker(name) : undefined}
                  onClick={() => setSlot(index)}
                >
                  <span className="fbar__wear-short">{index + 1}</span>
                  <span className="skindb__slot-name">{name ? shortSticker(name) : '\u2013'}</span>
                </button>
              );
            })}
          </div>
          <ChoiceList
            {...stickers}
            value={filters.stickers[slot] ?? ''}
            onPick={(name) => {
              const next = Array.from({ length: STICKER_SLOTS }, (_, index) => filters.stickers[index] ?? '');
              next[slot] = name;
              set({ stickers: next.some(Boolean) ? next : [] });
            }}
            placeholder={t('skindb.findSticker')}
          />
        </div>,
        true,
      )}

      {pill('pattern', t('studio.charmPattern'), filters.pattern.trim() || null, { pattern: '' }, (
        <div className="fbar__section">
          <label className="fbar__range-field">
            <input
              className="fbar__num"
              inputMode="numeric"
              placeholder="0 – 1000"
              aria-label={t('studio.charmPattern')}
              autoFocus
              value={filters.pattern}
              onChange={(event) => set({ pattern: event.target.value })}
            />
          </label>
          {!patternFine(filters) && <p className="fbar__warn">{t('skindb.wholeNumber')}</p>}
        </div>
      ))}

      {pill(
        'tournament',
        t('skindb.tournament'),
        filters.tournament === '' ? null : nameOf(tournaments, filters.tournament),
        { tournament: '' },
        <div className="fbar__section">
          <ChoiceList
            {...tournaments}
            value={filters.tournament}
            onPick={(tournament) => pickOne({ tournament })}
            placeholder={t('skindb.findTournament')}
          />
        </div>,
        true,
      )}

      {pill(
        'source',
        t('skindb.source'),
        filters.source === '' ? null : words.source(filters.source, nameOf(sources, filters.source)),
        { source: '' },
        <div className="fbar__list">
          {(sources.choices ?? []).map((choice) => (
            <OptionRow
              key={choice.value}
              radio
              on={filters.source === choice.value}
              onClick={() => pickOne({ source: filters.source === choice.value ? '' : choice.value })}
            >
              {words.source(choice.value, choice.label)}
            </OptionRow>
          ))}
          {sources.failed && <p className="fbar__warn">{t('skindb.choicesFailed')}</p>}
          {!sources.failed && sources.choices === null && (
            <span className="fbar__spinner" role="status" aria-label={t('skindb.loading')} />
          )}
        </div>,
      )}

      {pill('age', t('skindb.age'), span(filters.ageMin, filters.ageMax, '0', '\u221e'), { ageMin: '', ageMax: '' }, (
        <div className="fbar__section">
          <p className="fbar__cap">{t('skindb.ageHint')}</p>
          <RangeInputs
            min={filters.ageMin}
            max={filters.ageMax}
            minPlaceholder="0"
            maxPlaceholder={'\u221e'}
            onMin={(ageMin) => set({ ageMin })}
            onMax={(ageMax) => set({ ageMax })}
            t={t}
          />
          {!ageFine(filters) && <p className="fbar__warn">{t('itm.flt.checkRanges')}</p>}
        </div>
      ))}

      {pill('owner', t('skindb.owner'), filters.owner.trim() || null, { owner: '' }, (
        <div className="fbar__section">
          <p className="fbar__cap">{t('skindb.ownerHint')}</p>
          <label className="fbar__range-field">
            <input
              className="fbar__num"
              inputMode="numeric"
              placeholder="7656119…"
              aria-label={t('skindb.ownerHint')}
              autoFocus
              value={filters.owner}
              onChange={(event) => set({ owner: event.target.value })}
            />
          </label>
          {!ownerFine(filters) && <p className="fbar__warn">{t('skindb.ownerWrong')}</p>}
        </div>
      ))}

      {any && (
        <span className="fbar__end">
          <button type="button" className="fbar__clear" onClick={() => onChange(NO_SKIN_FILTERS)}>
            {t('itm.flt.clearAll')}
          </button>
        </span>
      )}
    </div>
  );
}
