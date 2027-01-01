import { useEffect, useLayoutEffect, useMemo, useRef, useState } from 'react';
import { createPortal } from 'react-dom';

import { bridge } from '../bridge/bridge';
import type { MoneyFormat, TradeItem } from '../bridge/types';
import { Button } from './Button';
import { ItemCard, cardArtKeys, formatCents } from './ItemCard';
import { useT } from '../i18n/i18n';
import './StorageUnitPopover.css';

/**
 * What is inside a storage unit, drawn ONCE for everywhere a unit is shown.
 *
 * The inventory grid keeps stored items out of its rows on purpose -- the unit
 * holds them and the unit is what the grid shows -- and the card only carries a
 * count and a value. This is the answer to "which items?", and it is the same
 * answer an offer row needs when a unit is on the table, so the contents live
 * in one component with one prop deciding where the rows come from:
 *
 *   `{ kind: 'live', unitId }`     asks the launcher (`inventory/stored`) for
 *                                  the player's own unit, on demand, and only
 *                                  once it is actually open.
 *   `{ kind: 'snapshot', items }`  draws rows the caller already holds -- a
 *                                  trade offer's contents as they were when
 *                                  the offer was made, not as they are now.
 *
 * The rows are trade-shaped so the compact card an offer uses is the card the
 * popover uses; a unit must look the same on the two screens it can appear on.
 */
export type StoredSource =
  | { kind: 'live'; unitId: number }
  | { kind: 'snapshot'; items: TradeItem[]; unitName?: string; money?: MoneyFormat };

interface StorageUnitContentsProps {
  source: StoredSource;
  images: Map<string, string>;
  requestImages: (keys: string[]) => void;
  /** Header fallback while a live fetch is still in flight. */
  unitName?: string;
  /**
   * Only a PINNED popover scrolls. A hover preview that needs scrolling is not
   * usable -- the mouse cannot reach the scrollbar without leaving the card --
   * so an unpinned panel clips and says how many more there are.
   */
  scrollable: boolean;
  /**
   * Taking items out (9 Oct 2026): given on the player's own, pinned unit.
   * Called with the host ids of the rows to take out, or an empty list for
   * everything. Absent on somebody else's unit and on a hover preview.
   */
  onRetrieve?: (dbItemIds: number[]) => void;
  retrieving?: boolean;
}

/**
 * The launcher's answer for one unit. The popover unmounts its contents when
 * it closes, so every open asks again -- the read is in-memory on the
 * launcher's side and a re-read is what keeps a unit honest after an unbox.
 */
interface LiveState {
  unitId: number;
  unitName: string;
  items: TradeItem[];
  money: MoneyFormat;
}

function useStoredRows(source: StoredSource): {
  items: TradeItem[] | null;
  unitName: string | null;
  /** The display currency the rows came in, for the summed total. */
  money: MoneyFormat | null;
  error: string | null;
} {
  const [live, setLive] = useState<LiveState | null>(null);
  const [error, setError] = useState<string | null>(null);
  const liveUnitId = source.kind === 'live' ? source.unitId : 0;

  // Read when the unit changes, and again on inventory.changed (9 Oct 2026:
  // an item taken out or put in from the launcher moves the list under a
  // pinned panel).
  useEffect(() => {
    if (liveUnitId === 0) return;
    let cancelled = false;
    const read = () => {
      setError(null);
      bridge
        .invoke('inventory/stored', { unitId: liveUnitId })
        .then((result) => {
          if (cancelled) return;
          setLive({
            unitId: liveUnitId,
            unitName: result.unitName,
            items: result.items,
            money: result.money,
          });
        })
        .catch((reason: unknown) => {
          if (cancelled) return;
          setError(reason instanceof Error ? reason.message : String(reason));
        });
    };
    read();
    const stop = bridge.on('inventory.changed', read);
    return () => {
      cancelled = true;
      stop();
    };
  }, [liveUnitId]);

  if (source.kind === 'snapshot') {
    return { items: source.items, unitName: source.unitName ?? null, money: source.money ?? null, error: null };
  }
  if (live !== null && live.unitId === source.unitId) {
    return { items: live.items, unitName: live.unitName, money: live.money, error };
  }
  return { items: null, unitName: null, money: null, error };
}

export function StorageUnitContents({
  source,
  images,
  requestImages,
  unitName,
  scrollable,
  onRetrieve,
  retrieving = false,
}: StorageUnitContentsProps) {
  const t = useT();
  const { items, unitName: fetchedName, money, error } = useStoredRows(source);
  const canRetrieve = onRetrieve !== undefined && scrollable;
  const [takeAllArmed, setTakeAllArmed] = useState(false);
  useEffect(() => setTakeAllArmed(false), [items]);

  // Artwork for what is about to be drawn, exactly as the grid and the offer
  // rows ask for theirs: item art AND one key per applied sticker. Nothing else
  // will ever ask for a stored item's art -- it is absent from every list.
  useEffect(() => {
    if (items && items.length > 0) requestImages(items.flatMap(cardArtKeys));
  }, [items, requestImages]);

  const totalCents = useMemo(() => {
    if (!items) return null;
    let cents = 0;
    for (const item of items) {
      if (!item.priceKnown || item.priceCents === null) return null;
      cents += item.priceCents;
    }
    return cents;
  }, [items]);

  // An unpinned panel shows a screenful and no more: the rest are counted, not
  // hidden, so the player knows there is more to see by pinning.
  const shown = scrollable || !items ? items : items.slice(0, UNPINNED_ROW_LIMIT);
  const hidden = items && shown ? items.length - shown.length : 0;

  return (
    <div className={`unit-contents${scrollable ? ' unit-contents--scroll' : ''}`}>
      <header className="unit-contents__head">
        <span className="unit-contents__name">{fetchedName ?? unitName ?? t('trd.unit.name')}</span>
        {items && (
          <span className="unit-contents__summary">
            {t('trd.unit.count').replace('{n}', String(items.length))}
            <span className="unit-contents__value">
              {totalCents !== null ? formatCents(totalCents, money) : items.length > 0 ? t('trd.pricing') : ''}
            </span>
          </span>
        )}
      </header>
      {error ? (
        <p className="unit-contents__note unit-contents__note--error">{error}</p>
      ) : !items ? (
        <p className="unit-contents__note">{t('trd.unit.reading')}</p>
      ) : items.length === 0 ? (
        <p className="unit-contents__note">{t('trd.unit.empty')}</p>
      ) : (
        <div className="unit-contents__grid card-grid card-grid--compact">
          {shown!.map((item) => (
            <div key={item.dbItemId} className="unit-contents__cell">
              <ItemCard item={item} images={images} variant="compact" />
              {canRetrieve && (
                <Button
                  className="unit-contents__take"
                  disabled={retrieving}
                  onClick={() => onRetrieve([item.dbItemId])}
                >
                  {t('trd.unit.takeOut')}
                </Button>
              )}
            </div>
          ))}
        </div>
      )}
      {canRetrieve && items && items.length > 0 && (
        <div className="unit-contents__actions">
          <Button
            variant={takeAllArmed ? 'danger' : 'secondary'}
            disabled={retrieving}
            onClick={() => {
              if (!takeAllArmed) {
                setTakeAllArmed(true);
                return;
              }
              onRetrieve([]);
            }}
          >
            {takeAllArmed ? t('trd.unit.takeAllConfirm').replace('{n}', String(items.length)) : t('trd.unit.takeAll')}
          </Button>
        </div>
      )}
      {hidden > 0 && (
        // Names the button by the word printed on it (8 Oct 2026); "pin the
        // unit (its contents button)" described a box icon nobody had a name for.
        <p className="unit-contents__note">{t('trd.unit.morePress').replace('{n}', String(hidden))}</p>
      )}
    </div>
  );
}

/** A hover preview shows this many before it says "and N more". */
const UNPINNED_ROW_LIMIT = 8;

interface StorageUnitPopoverProps extends Omit<StorageUnitContentsProps, 'scrollable'> {
  /** The card the panel is positioned against. */
  anchor: HTMLElement | null;
  /**
   * Pinned means the player clicked: the panel stays until Escape, a click
   * outside it, or the card again, and it is the only state that scrolls.
   * Unpinned is a hover preview and closes when the mouse leaves.
   */
  pinned: boolean;
  onClose: () => void;
  /** So the trigger can keep a hover preview alive while the mouse is over the panel. */
  onPointerEnter?: () => void;
  onPointerLeave?: () => void;
}

interface Placement {
  top: number;
  left: number;
  side: 'right' | 'left';
}

const PANEL_WIDTH = 400;
const PANEL_GAP = 10;
const VIEWPORT_MARGIN = 12;

/**
 * Where the panel goes, from the card's own rectangle.
 *
 * `position: fixed` in a portal, because the inventory grid is an
 * `overflow-y: auto` scroll container and would clip an absolutely positioned
 * child at its edge -- which is exactly where a popover on the last column
 * sits. Beside the card on its right by preference; on its left when there is
 * no room; clamped so it never runs off the bottom.
 */
function place(anchor: HTMLElement, panelHeight: number): Placement {
  const rect = anchor.getBoundingClientRect();
  const viewportWidth = window.innerWidth;
  const viewportHeight = window.innerHeight;
  const fitsRight = rect.right + PANEL_GAP + PANEL_WIDTH <= viewportWidth - VIEWPORT_MARGIN;
  const fitsLeft = rect.left - PANEL_GAP - PANEL_WIDTH >= VIEWPORT_MARGIN;
  const side: Placement['side'] = fitsRight || !fitsLeft ? 'right' : 'left';
  const left =
    side === 'right'
      ? Math.min(rect.right + PANEL_GAP, viewportWidth - VIEWPORT_MARGIN - PANEL_WIDTH)
      : Math.max(VIEWPORT_MARGIN, rect.left - PANEL_GAP - PANEL_WIDTH);
  const maxTop = Math.max(VIEWPORT_MARGIN, viewportHeight - VIEWPORT_MARGIN - panelHeight);
  const top = Math.min(Math.max(VIEWPORT_MARGIN, rect.top), maxTop);
  return { top, left, side };
}

export function StorageUnitPopover({
  anchor,
  pinned,
  onClose,
  onPointerEnter,
  onPointerLeave,
  ...contents
}: StorageUnitPopoverProps) {
  const t = useT();
  const panel = useRef<HTMLDivElement>(null);
  const [placement, setPlacement] = useState<Placement | null>(null);

  // Position after paint, when the panel has a height, and again whenever its
  // content changes size (the rows arrive after the first paint) or the
  // window does. The grid's own scroll does not move a fixed panel, but the
  // card under it moves away -- the trigger closes the preview on scroll for
  // that reason; a pinned panel stays where it was put.
  useLayoutEffect(() => {
    if (!anchor || !panel.current) return;
    const update = () => {
      if (anchor && panel.current) setPlacement(place(anchor, panel.current.offsetHeight));
    };
    update();
    const observer = new ResizeObserver(update);
    observer.observe(panel.current);
    window.addEventListener('resize', update);
    return () => {
      observer.disconnect();
      window.removeEventListener('resize', update);
    };
  }, [anchor]);

  // Click-away and Escape, the Notifications pattern: capture-phase
  // pointerdown, because the header's own pointerdown starts a native window
  // drag and a bubbling listener would never see the event.
  useEffect(() => {
    if (!pinned) return;
    const onPointerDown = (event: PointerEvent) => {
      const target = event.target as Node;
      if (panel.current?.contains(target)) return;
      if (anchor?.contains(target)) return; // the card's own click toggles the pin
      onClose();
    };
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === 'Escape') onClose();
    };
    document.addEventListener('pointerdown', onPointerDown, true);
    document.addEventListener('keydown', onKeyDown);
    return () => {
      document.removeEventListener('pointerdown', onPointerDown, true);
      document.removeEventListener('keydown', onKeyDown);
    };
  }, [pinned, anchor, onClose]);

  if (!anchor) return null;

  const style = placement
    ? { top: `${placement.top}px`, left: `${placement.left}px`, width: `${PANEL_WIDTH}px` }
    : { top: '-9999px', left: '-9999px', width: `${PANEL_WIDTH}px` };

  return createPortal(
    <div
      ref={panel}
      className={`unit-popover${pinned ? ' unit-popover--pinned' : ''}${
        placement ? ` unit-popover--${placement.side}` : ''
      }`}
      style={style}
      role="dialog"
      aria-label={t('trd.unit.contentsLabel')}
      onPointerEnter={onPointerEnter}
      onPointerLeave={onPointerLeave}
    >
      <StorageUnitContents {...contents} scrollable={pinned} />
    </div>,
    document.body,
  );
}
