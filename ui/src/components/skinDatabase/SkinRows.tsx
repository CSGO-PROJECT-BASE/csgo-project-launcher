import { useEffect, useLayoutEffect, useRef, useState } from 'react';

import type { SkinDatabaseRow } from '../../bridge/types';
import { useT } from '../../i18n/i18n';
import { formatFloat } from '../../wear';
import { Avatar } from '../Avatar';
import { rarityClass } from '../ItemCard';
import { FloatBar, SkinName, useSkinWords } from './SkinName';
import { SkinPicture } from './SkinPicture';

/** Every row is this tall (--skindb-row in pages/SkinDatabase.css). */
const ROW = 68;
/** Rows drawn past each edge of the screen, so a flick shows no gap. */
const SPARE = 6;

/**
 * The list itself. Only the rows on screen exist; the space for the rest is
 * just height, so a hundred thousand skins scroll like twenty.
 */
export function SkinRows({
  total,
  skinAt,
  onShow,
  onOpen,
  images,
  request,
}: {
  total: number;
  skinAt: (index: number) => SkinDatabaseRow | undefined;
  onShow: (first: number, last: number) => void;
  onOpen: (skin: SkinDatabaseRow) => void;
  images: ReadonlyMap<string, string>;
  request: (keys: string[]) => void;
}) {
  const t = useT();
  const words = useSkinWords();
  const scroller = useRef<HTMLDivElement>(null);
  const [range, setRange] = useState({ first: 0, last: 12 });

  useLayoutEffect(() => {
    const element = scroller.current;
    if (!element) return undefined;
    const measure = () => {
      const first = Math.max(0, Math.floor(element.scrollTop / ROW) - SPARE);
      const last = Math.min(total - 1, Math.ceil((element.scrollTop + element.clientHeight) / ROW) + SPARE);
      setRange((before) => (before.first === first && before.last === last ? before : { first, last }));
    };
    measure();
    element.addEventListener('scroll', measure, { passive: true });
    const watcher = new ResizeObserver(measure);
    watcher.observe(element);
    return () => {
      element.removeEventListener('scroll', measure);
      watcher.disconnect();
    };
  }, [total]);

  useEffect(() => onShow(range.first, range.last), [range, onShow]);

  const rows = [];
  for (let index = range.first; index <= Math.min(range.last, total - 1); index += 1) {
    const skin = skinAt(index);
    rows.push(
      <li key={index} className="skindb__slot" style={{ top: index * ROW }} aria-setsize={total} aria-posinset={index + 1}>
        {skin ? (
          <button type="button" className={`skindb__row ${skin.rarity && rarityClass(skin.rarity)}`} onClick={() => onOpen(skin)}>
            <span className="skindb__rank">{(index + 1).toLocaleString()}</span>
            <SkinPicture className="skindb__picture" picture={skin.picture} artKey={skin.artKey} images={images} request={request} />
            <span className="skindb__what">
              <SkinName skin={skin} />
              <span className="skindb__sub" dir="auto">
                {[words.wear(skin), skin.nameTag && `\u201c${skin.nameTag}\u201d`, skin.collection].filter(Boolean).join(' \u00b7 ')}
              </span>
            </span>
            <span className="skindb__float">
              {skin.floatValue !== null && (
                <>
                  <span className="skindb__number">{formatFloat(skin.floatValue)}</span>
                  <FloatBar value={skin.floatValue} />
                </>
              )}
            </span>
            <span className="skindb__pattern">{skin.pattern ?? ''}</span>
            <span className="skindb__stickers">
              {skin.stickers.slice(0, 5).map((sticker) => (
                <SkinPicture
                  key={sticker.slot}
                  className="skindb__sticker"
                  picture={sticker.picture}
                  artKey={sticker.artKey}
                  name={sticker.name}
                  images={images}
                  request={request}
                />
              ))}
            </span>
            <span className="skindb__price">{skin.price ?? t('itm.card.noPrice')}</span>
            <span className="skindb__owner" title={skin.ownerName}>
              <Avatar steamId={skin.ownerSteamId} persona={skin.ownerName} size="sm" tone="secondary" />
              <span className="skindb__owner-name">{skin.ownerName}</span>
            </span>
          </button>
        ) : (
          <span className="skindb__row skindb__row--waiting" aria-hidden="true">
            <span className="skindb__rank">{(index + 1).toLocaleString()}</span>
          </span>
        )}
      </li>,
    );
  }

  return (
    <div className="skindb__table">
      <div className="skindb__head">
        <span className="skindb__rank">#</span>
        <span />
        <span role="status">{t('skindb.count').replace('{n}', total.toLocaleString())}</span>
        <span>{t('itm.flt.float')}</span>
        <span className="skindb__pattern">{t('studio.charmPattern')}</span>
        <span className="skindb__stickers">{t('itm.type.stickers')}</span>
        <span className="skindb__price">{t('itm.flt.price')}</span>
        <span className="skindb__owner">{t('skindb.owner')}</span>
      </div>
      <div ref={scroller} className="skindb__scroll">
        <ul className="skindb__list" style={{ height: total * ROW }}>
          {rows}
        </ul>
      </div>
    </div>
  );
}
