import type { ReactNode, RefObject } from 'react';

import { useI18n } from '../i18n/i18n';
import { Select } from './Select';
import { STICKER_KINDS } from './stickerKinds';
import type { StickerKind, StickerSort } from './stickerKinds';

/**
 * The sticker studio's right side (20 Dec 2026): picking a sticker, and
 * nothing else. The search and the filters stay at the top, the stickers have
 * all the height under them and the only scroll bar. The player's own come
 * first, then the shop's.
 */
export type StickerSource = 'all' | 'mine' | 'shop';

interface StudioPickerProps {
  search: string;
  onSearch: (text: string) => void;
  searchRef: RefObject<HTMLInputElement>;
  source: StickerSource;
  onSource: (source: StickerSource) => void;
  /** Only the player's own can be picked (a sticker for a slab). */
  mineOnly: boolean;
  kind: StickerKind | null;
  onKind: (kind: StickerKind | null) => void;
  sort: StickerSort;
  onSort: (sort: StickerSort) => void;
  /** The finished tiles, and how many stickers stand behind the player's own. */
  mine: readonly ReactNode[];
  shop: readonly ReactNode[];
  /** Something is typed or picked that the shop can be searched for. */
  shopAsked: boolean;
  shopSearching: boolean;
  shopMore: string | null;
  /** The player has no stickers at all. */
  none: boolean;
  /** Said over the stickers: what to do next, or why none can be added. */
  note: string | null;
}

const FINISH_WORDS: Partial<Record<StickerKind, string>> = { foil: 'Foil', holo: 'Holo', gold: 'Gold', glitter: 'Glitter' };

// The list of stickers and charms to pick from.
export function StudioPicker(props: StudioPickerProps) {
  const { t, number } = useI18n();
  const { search, onSearch, searchRef, source, onSource, mineOnly, kind, onKind, sort, onSort, mine, shop, note } = props;
  const showMine = mineOnly || source !== 'shop';
  const showShop = !mineOnly && source !== 'mine';
  const narrowed = search.trim() !== '' || kind !== null;
  // (a finish is written in English in every sticker's name, whatever the language)
  const kindWord = (one: StickerKind) => FINISH_WORDS[one] ?? (one === 'team' ? t('studio.kindTeam') : t('studio.kindPlayer'));
  return (
    <div className="studio__picker">
      <div className="studio__picker-top">
        {note && <p className="studio__note">{note}</p>}
        <div className="studio__search">
          <input
            ref={searchRef}
            className="field studio__search-input"
            type="text"
            value={search}
            placeholder={mineOnly ? t('studio.searchMine') : t('studio.traySearch')}
            aria-label={t('studio.traySearch')}
            spellCheck={false}
            autoComplete="off"
            onChange={(event) => onSearch(event.target.value)}
          />
          {search !== '' && (
            <button
              type="button"
              className="studio__search-clear"
              onClick={() => {
                onSearch('');
                searchRef.current?.focus();
              }}
              aria-label={t('studio.trayClear')}
              title={t('studio.trayClear')}
            >
              &#x2715;
            </button>
          )}
        </div>
        <div className="studio__picker-row">
          {!mineOnly && (
            <div className="studio__placing studio__sources" role="group" aria-label={t('studio.whose')}>
              {(['all', 'mine', 'shop'] as const).map((one) => (
                <button
                  key={one}
                  type="button"
                  className={`studio__placing-option${source === one ? ' studio__placing-option--on' : ''}`}
                  aria-pressed={source === one}
                  onClick={() => onSource(one)}
                >
                  {one === 'all' ? t('mt.filter.all') : one === 'mine' ? t('studio.mine') : t('nav.shop')}
                </button>
              ))}
            </div>
          )}
          <Select
            className="studio__sort"
            value={sort}
            aria-label={t('itm.sort.label')}
            align="end"
            onChange={(value) => onSort(value as StickerSort)}
            options={[
              { value: 'recent', label: t('itm.sort.dir.newest') },
              { value: 'name', label: t('itm.sort.name') },
              { value: 'priceDesc', label: t('auc.sort.priceDesc') },
              { value: 'priceAsc', label: t('auc.sort.priceAsc') },
            ]}
          />
        </div>
        <div className="studio__kinds" role="group" aria-label={t('studio.kinds')}>
          {STICKER_KINDS.map((one) => (
            <button
              key={one}
              type="button"
              className={`studio__kind${kind === one ? ' studio__kind--on' : ''}`}
              aria-pressed={kind === one}
              onClick={() => onKind(kind === one ? null : one)}
            >
              {kindWord(one)}
            </button>
          ))}
        </div>
      </div>

      <div className="studio__scroll">
        {showMine && (
          <>
            <h3 className="studio__group">
              {t('studio.tray')}
              <span className="studio__count">{number(mine.length)}</span>
            </h3>
            {mine.length > 0 ? (
              <ul className="studio__tray">{mine}</ul>
            ) : (
              <p className="studio__hint">{narrowed && !props.none ? t('studio.trayNoMatch') : t('studio.trayEmpty')}</p>
            )}
          </>
        )}
        {showShop && (
          <>
            <h3 className="studio__group studio__group--shop">
              {t('studio.shop')}
              {props.shopSearching && <span className="preview3d__spinner studio__group-spinner" aria-hidden="true" />}
            </h3>
            {!props.shopAsked ? (
              <p className="studio__hint">{t('studio.shopAsk')}</p>
            ) : shop.length > 0 ? (
              <>
                <ul className="studio__tray">{shop}</ul>
                {props.shopMore && <p className="studio__hint">{props.shopMore}</p>}
              </>
            ) : (
              !props.shopSearching && <p className="studio__hint">{t('studio.shopNone')}</p>
            )}
          </>
        )}
      </div>
    </div>
  );
}
