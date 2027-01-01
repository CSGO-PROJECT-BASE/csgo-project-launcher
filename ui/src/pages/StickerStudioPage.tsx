import { useEffect, useMemo, useState } from 'react';

import { Button } from '../components/Button';
import { ItemCard, cardArtKeys } from '../components/ItemCard';
import { Panel } from '../components/Panel';
import { StickerStudio, canStudio, studioTarget } from '../components/StickerStudio';
import { useInventory } from '../bridge/useBridge';
import type { BridgeStatus } from '../bridge/types';
import type { PageId } from '../components/Sidebar';
import { useI18n } from '../i18n/i18n';
import { useItemImages } from './inventoryImages';
import './StickerStudioPage.css';

/**
 * The sticker studio as a page of its own under SKINS (21 Oct 2026): every
 * gun the player owns that takes stickers, with a search of its own, and the
 * studio (StickerStudio) open over the one picked. The inventory's inspect
 * still opens the studio too; this is the way in that does not need the gun
 * found in the backpack first.
 *
 * The list is the whole backpack (no search sent to the launcher), and the
 * search here only narrows what is shown: the studio's tray of stickers is
 * read by the studio itself, so nothing typed here can empty it.
 */

interface StickerStudioPageProps {
  status: BridgeStatus;
  /** For the way out of an empty page (29 Nov 2026). */
  onNavigate?: (page: PageId) => void;
}

/** How many guns are drawn at once before "Show more". */
const PAGE = 96;

// The Sticker Studio page.
export function StickerStudioPage({ status, onNavigate }: StickerStudioPageProps) {
  const { t, currency } = useI18n();
  const { inventory, error, loading, refresh } = useInventory(status, 'recent', '', currency);
  const { images, request } = useItemImages();
  const [search, setSearch] = useState('');
  const [shownCount, setShownCount] = useState(PAGE);
  const [studio, setStudio] = useState<{ id: number; title: string; subtitle: string } | null>(null);
  const [notice, setNotice] = useState<string | null>(null);

  const guns = useMemo(() => (inventory?.items ?? []).filter(canStudio), [inventory]);
  const matching = useMemo(() => {
    const words = search.trim().toLowerCase().split(/\s+/).filter(Boolean);
    if (words.length === 0) return guns;
    return guns.filter((item) => {
      const text = `${item.name} ${item.nameTag} ${item.collection}`.toLowerCase();
      return words.every((word) => text.includes(word));
    });
  }, [guns, search]);
  // A new search starts from the top of the list again.
  useEffect(() => setShownCount(PAGE), [search]);
  const shown = useMemo(() => matching.slice(0, shownCount), [matching, shownCount]);

  // Artwork for what is on screen (and the stickers on those guns).
  useEffect(() => {
    const keys = shown.flatMap((item) => cardArtKeys(item)).filter((key) => key !== '');
    if (keys.length > 0) request(keys);
  }, [shown, request]);

  return (
    <div className="studio-page">
      <Panel title={t('studio.title')} subtitle={t('studio.pageSubtitle')}>
        <div className="studio-page__bar">
          <input
            className="field studio-page__search"
            type="text"
            value={search}
            placeholder={t('studio.pageSearch')}
            spellCheck={false}
            autoComplete="off"
            onChange={(event) => setSearch(event.target.value)}
          />
          <span className="studio-page__count">
            {matching.length === guns.length ? guns.length : `${matching.length} / ${guns.length}`}
          </span>
        </div>

        {notice && <p className="notice studio-page__notice">{notice}</p>}
        {error && <p className="notice notice--warning">{error}</p>}
        {loading && !inventory && <p className="row__meta">{t('common.loading')}</p>}

        {inventory && guns.length === 0 && (
          <div className="empty-state">
            <p className="row__meta studio-page__empty">{t('studio.pageEmpty')}</p>
            {onNavigate && (
              <div className="empty-state__actions">
                <Button onClick={() => onNavigate('shop')}>{t('empty.toShop')}</Button>
              </div>
            )}
          </div>
        )}
        {inventory && guns.length > 0 && matching.length === 0 && (
          <p className="row__meta studio-page__empty">{t('studio.pageNoMatch')}</p>
        )}

        {shown.length > 0 && (
          <ul className="studio-page__grid">
            {shown.map((item) => (
              <li key={item.id}>
                <ItemCard
                  item={item}
                  images={images}
                  variant="compact"
                  selected={studio?.id === item.id}
                  onToggle={() => setStudio(studioTarget(item))}
                />
              </li>
            ))}
          </ul>
        )}

        {matching.length > shown.length && (
          <div className="studio-page__more">
            <Button onClick={() => setShownCount((count) => count + PAGE)}>
              {t('studio.pageMore').replace('{n}', String(matching.length - shown.length))}
            </Button>
          </div>
        )}
      </Panel>

      {studio && (
        <StickerStudio
          itemId={studio.id}
          title={studio.title}
          subtitle={studio.subtitle}
          images={images}
          requestImages={request}
          onClose={() => setStudio(null)}
          onCrafted={(message) => {
            setNotice(message);
            refresh();
          }}
        />
      )}
    </div>
  );
}
