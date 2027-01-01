import { useEffect } from 'react';

import type { SkinDatabaseRow } from '../../bridge/types';
import { useT } from '../../i18n/i18n';
import { useItemSearchNav } from '../../pages/itemSearchNav';
import { useProfileNav } from '../../pages/profileNav';
import { formatFloat } from '../../wear';
import { Avatar } from '../Avatar';
import { Button } from '../Button';
import { rarityClass } from '../ItemCard';
import { OwnershipStrip } from '../itemPreview/OwnershipStrip';
import { FloatBar, SkinName, useSkinWords } from './SkinName';
import { SkinPicture } from './SkinPicture';

/** Everything known about one skin, and the places in the launcher it can take you. */
export function SkinDetail({
  skin,
  mine,
  images,
  request,
  onInspect,
  onOffer,
  onClose,
}: {
  skin: SkinDatabaseRow;
  /** The signed-in player owns it. */
  mine: boolean;
  images: ReadonlyMap<string, string>;
  request: (keys: string[]) => void;
  onInspect: () => void;
  onOffer: () => void;
  onClose: () => void;
}) {
  const t = useT();
  const words = useSkinWords();
  const { openProfile, openPlayerInventory } = useProfileNav();
  const { findInAuctions, findInInventory } = useItemSearchNav();

  useEffect(() => {
    const onKey = (event: KeyboardEvent) => {
      if (event.key === 'Escape') onClose();
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, [onClose]);

  // One line of facts.
  const fact = (label: string, value: string | null) =>
    value ? (
      <div className="skindb-detail__fact">
        <dt>{label}</dt>
        <dd>{value}</dd>
      </div>
    ) : null;

  return (
    <div className="dialog-overlay" data-no-drag onMouseDown={(event) => event.target === event.currentTarget && onClose()}>
      <section
        className={`dialog dialog--lg skindb-detail ${skin.rarity && rarityClass(skin.rarity)}`}
        role="dialog"
        aria-modal="true"
        aria-label={skin.name}
      >
        <header className="skindb-detail__head">
          <h2 className="skindb-detail__title">
            <SkinName skin={skin} />
          </h2>
          <Button onClick={onClose}>{t('window.close')}</Button>
        </header>
        <div className="skindb-detail__body">
          <div className="skindb-detail__side">
            <div className="skindb-detail__well">
              <SkinPicture
                className="skindb-detail__picture"
                picture={skin.picture}
                artKey={skin.artKey}
                images={images}
                request={request}
              />
            </div>
            <Button variant="primary" onClick={onInspect}>
              {t('skindb.view3d')}
            </Button>
          </div>
          <div className="skindb-detail__main">
            {skin.floatValue !== null && (
              <div className="skindb-detail__float">
                <span className="skindb__number">{t('itm.card.float').replace('{value}', formatFloat(skin.floatValue))}</span>
                <FloatBar value={skin.floatValue} />
              </div>
            )}
            <dl className="skindb-detail__facts">
              {fact(t('itm.flt.price'), skin.price ?? t('itm.card.noPrice'))}
              {fact(t('skindb.wear'), words.wear(skin))}
              {fact(t('studio.charmPattern'), skin.pattern === null ? null : String(skin.pattern))}
              {fact(t('itm.flt.rarity'), words.rarity(skin))}
              {fact(t('itm.flt.collection'), skin.collection)}
              {fact(t('skindb.nameTag'), skin.nameTag)}
              {fact(t('skindb.tournament'), skin.tournament)}
              {fact(t('skindb.source'), words.source(skin.source, skin.sourceLabel))}
              {fact(t('skindb.since'), skin.acquiredAt > 0 ? new Date(skin.acquiredAt * 1000).toLocaleDateString() : null)}
            </dl>
            {skin.stickers.length > 0 && (
              <ul className="skindb-detail__stickers">
                {skin.stickers.map((sticker) => (
                  <li key={sticker.slot}>
                    <SkinPicture
                      className="skindb-detail__sticker"
                      picture={sticker.picture}
                      artKey={sticker.artKey}
                      images={images}
                      request={request}
                    />
                    <span>{sticker.name.replace(/^Sticker \| /u, '')}</span>
                    <span className="skindb-detail__quiet">{sticker.price ?? t('itm.card.noPrice')}</span>
                  </li>
                ))}
              </ul>
            )}
            <div className="skindb-detail__owner">
              <Avatar steamId={skin.ownerSteamId} persona={skin.ownerName} />
              <span className="skindb-detail__owner-name">
                {t('itm.hist.owner').replace('{name}', skin.ownerName || skin.ownerSteamId)}
              </span>
            </div>
            <OwnershipStrip dbItemId={skin.dbItemId} />
            <div className="skindb-detail__actions">
              {mine ? (
                <Button onClick={() => findInInventory(skin.name)}>{t('skindb.inMyInventory')}</Button>
              ) : (
                <>
                  <Button onClick={onOffer}>{t('skindb.offer')}</Button>
                  <Button onClick={() => openProfile(skin.ownerSteamId, skin.ownerName)}>{t('skindb.ownerProfile')}</Button>
                  <Button onClick={() => openPlayerInventory(skin.ownerSteamId, skin.ownerName)}>
                    {t('skindb.ownerInventory')}
                  </Button>
                </>
              )}
              <Button onClick={() => findInAuctions(skin.name)}>{t('skindb.findInAuctions')}</Button>
            </div>
          </div>
        </div>
      </section>
    </div>
  );
}
