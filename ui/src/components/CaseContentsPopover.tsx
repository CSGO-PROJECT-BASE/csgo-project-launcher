import { useEffect, useLayoutEffect, useMemo, useRef, useState } from 'react';
import { createPortal } from 'react-dom';

import { bridge } from '../bridge/bridge';
import type { ShopContents, ShopContentsItem } from '../bridge/types';
import { rarityClass, splitItemName } from './ItemCard';
import { useI18n } from '../i18n/i18n';
import './CaseContentsPopover.css';

/**
 * What a case can drop, on hover in the shop (22 Oct 2026) -- the game's own
 * "contains one of" panel: the case's skins from blue up, in the grade order
 * the game lists them, then the gold tile for its rare special items (the
 * knives or gloves), named by type rather than as sixty finishes, with the
 * host's chance of getting any of them (30 Dec 2026). A sticker
 * capsule lists its stickers the same way.
 *
 * The list is the launcher's (`shop/contents`), read from the same
 * items_game.txt the host unboxes from, once per container per session.
 * The panel only looks: it never takes the pointer, so moving across a row
 * of cards is never caught on it.
 */

const GRADE_ORDER: Record<string, number> = {
  consumer: 0,
  industrial: 1,
  milspec: 2,
  restricted: 3,
  classified: 4,
  covert: 5,
  contraband: 6,
  gold: 7,
};

const contentsCache = new Map<string, ShopContents | 'failed'>();
const contentsInFlight = new Map<string, Promise<ShopContents>>();

// Asks what is in a case, once for each case.
function readContents(name: string): Promise<ShopContents> {
  const cached = contentsCache.get(name);
  if (cached && cached !== 'failed') return Promise.resolve(cached);
  if (cached === 'failed') return Promise.reject(new Error('unavailable'));
  let pending = contentsInFlight.get(name);
  if (!pending) {
    pending = bridge.invoke('shop/contents', { name }).then(
      (result) => {
        contentsCache.set(name, result);
        contentsInFlight.delete(name);
        return result;
      },
      (reason: unknown) => {
        contentsCache.set(name, 'failed');
        contentsInFlight.delete(name);
        throw reason;
      },
    );
    contentsInFlight.set(name, pending);
  }
  return pending;
}

/** Hover state for a page of cards: which one, and the card's element. */
export function useCaseContentsHover(delayMs = 280) {
  const [peek, setPeek] = useState<{ name: string; anchor: HTMLElement } | null>(null);
  const timer = useRef<number | null>(null);
  const clear = () => {
    if (timer.current !== null) window.clearTimeout(timer.current);
    timer.current = null;
  };
  useEffect(() => clear, []);
  // A scroll moves the card out from under a fixed panel: close it.
  useEffect(() => {
    if (!peek) return undefined;
    const close = () => setPeek(null);
    window.addEventListener('scroll', close, true);
    return () => window.removeEventListener('scroll', close, true);
  }, [peek]);
  return {
    peek,
    enter: (name: string, anchor: HTMLElement) => {
      clear();
      // Start reading now, so the panel usually opens with its list.
      void readContents(name).catch(() => undefined);
      timer.current = window.setTimeout(() => setPeek({ name, anchor }), delayMs);
    },
    leave: () => {
      clear();
      setPeek(null);
    },
  };
}

const NAME_ROW = { display: 'flex', justifyContent: 'space-between', gap: 'var(--space-3)' } as const;
const RARE_CHANCE = { flex: 'none', color: 'var(--rarity-gold)' } as const;

const PANEL_WIDTH = 452;
/** Fifteen skins and a three-line gold name need 596px; the smallest window is 760 high. */
const PANEL_MAX_HEIGHT = 'min(84vh, 640px)';
const PANEL_GAP = 10;
const VIEWPORT_MARGIN = 12;

function place(anchor: HTMLElement, height: number): { top: number; left: number; side: 'right' | 'left' } {
  const rect = anchor.getBoundingClientRect();
  const fitsRight = rect.right + PANEL_GAP + PANEL_WIDTH <= window.innerWidth - VIEWPORT_MARGIN;
  const fitsLeft = rect.left - PANEL_GAP - PANEL_WIDTH >= VIEWPORT_MARGIN;
  const side = fitsRight || !fitsLeft ? 'right' : 'left';
  const left =
    side === 'right'
      ? Math.min(rect.right + PANEL_GAP, window.innerWidth - VIEWPORT_MARGIN - PANEL_WIDTH)
      : Math.max(VIEWPORT_MARGIN, rect.left - PANEL_GAP - PANEL_WIDTH);
  const maxTop = Math.max(VIEWPORT_MARGIN, window.innerHeight - VIEWPORT_MARGIN - height);
  return { top: Math.min(Math.max(VIEWPORT_MARGIN, rect.top), maxTop), left, side };
}

/** "Bayonet", "Karambit", "Sport Gloves": what a rare special list is made of. */
function rareKinds(rare: ShopContentsItem[]): string[] {
  const kinds: string[] = [];
  for (const item of rare) {
    const kind = splitItemName(item.name.replace(/^★\s*/, ''), false, false).weapon;
    if (!kinds.includes(kind)) kinds.push(kind);
  }
  return kinds;
}

export function CaseContentsPopover({
  name,
  anchor,
  images,
  requestImages,
}: {
  name: string;
  anchor: HTMLElement;
  images: Map<string, string>;
  requestImages: (keys: string[]) => void;
}) {
  const { t, language } = useI18n();
  const panel = useRef<HTMLDivElement>(null);
  const [contents, setContents] = useState<ShopContents | null>(() => {
    const cached = contentsCache.get(name);
    return cached && cached !== 'failed' ? cached : null;
  });
  const [failed, setFailed] = useState(false);
  const [placement, setPlacement] = useState<ReturnType<typeof place> | null>(null);

  useEffect(() => {
    let cancelled = false;
    setFailed(false);
    readContents(name)
      .then((result) => {
        if (!cancelled) setContents(result);
      })
      .catch(() => {
        if (!cancelled) setFailed(true);
      });
    return () => {
      cancelled = true;
    };
  }, [name]);

  const items = useMemo(
    () =>
      contents
        ? [...contents.items].sort(
            (a, b) => (GRADE_ORDER[rarityClass(a.rarity)] ?? 0) - (GRADE_ORDER[rarityClass(b.rarity)] ?? 0),
          )
        : [],
    [contents],
  );
  const kinds = useMemo(() => (contents ? rareKinds(contents.rare) : []), [contents]);

  useEffect(() => {
    if (!contents) return;
    const keys = [...contents.items, ...contents.rare.slice(0, 1)].map((item) => item.artKey).filter((key) => key !== '');
    if (keys.length > 0) requestImages(keys);
  }, [contents, requestImages]);

  useLayoutEffect(() => {
    if (!panel.current) return undefined;
    const update = () => {
      if (panel.current) setPlacement(place(anchor, panel.current.offsetHeight));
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

  // Nothing to say (an older launcher, a container the schema cannot open):
  // no panel at all rather than an empty one.
  if (failed) return null;
  // Golds without a name: the list on this PC is older than the case. The tile
  // and the chance still stand, the count and the kinds are left out.
  const rareChance = contents?.rareChance ?? null;
  const hasRare = contents !== null && (contents.rare.length > 0 || rareChance !== null);
  if (contents && items.length === 0 && !hasRare) return null;
  const rareChanceWords =
    rareChance === null
      ? ''
      : t('shop.contents.rareChance').replace(
          '{p}',
          (rareChance * 100).toLocaleString(language, {
            minimumFractionDigits: 2,
            maximumFractionDigits: 2,
            numberingSystem: 'latn',
          }),
        );

  const style = placement
    ? { top: `${placement.top}px`, left: `${placement.left}px`, width: `${PANEL_WIDTH}px`, maxHeight: PANEL_MAX_HEIGHT }
    : { top: '-9999px', left: '-9999px', width: `${PANEL_WIDTH}px`, maxHeight: PANEL_MAX_HEIGHT };
  const rareArt = contents?.rare[0]?.artKey ? images.get(contents.rare[0].artKey) : undefined;

  return createPortal(
    <div
      ref={panel}
      className={`case-peek${placement ? ` case-peek--${placement.side}` : ''}`}
      style={style}
      role="tooltip"
    >
      <p className="case-peek__eyebrow">{t('shop.contents.title')}</p>
      {/* The chance beside the name, not under the skins: there it made the card
          too tall for the smallest window in the longer languages. */}
      <p className="case-peek__name" style={NAME_ROW}>
        <span>{contents?.name ?? name}</span>
        {rareChanceWords !== '' && (
          <span style={RARE_CHANCE}>
            {'★ '}
            <bdi>{rareChanceWords}</bdi>
          </span>
        )}
      </p>
      {!contents ? (
        <p className="case-peek__status">{t('shop.contents.loading')}</p>
      ) : (
        <ul className={`case-peek__grid${items.length + (hasRare ? 1 : 0) > 16 ? ' case-peek__grid--dense' : ''}`}>
          {items.map((item) => {
            // A sticker is named by what is on it: "Sticker | Crown (Foil)" -> "Crown (Foil)".
            const split = splitItemName(item.name, false, false);
            const sticker = split.weapon === 'Sticker' && split.finish !== '';
            const weapon = sticker ? split.finish : split.weapon;
            const finish = sticker ? '' : split.finish;
            const art = item.artKey ? images.get(item.artKey) : undefined;
            return (
              <li key={item.name} className={`case-peek__tile case-peek__tile--${rarityClass(item.rarity)}`}>
                <span className="case-peek__art">{art ? <img src={art} alt="" draggable={false} /> : null}</span>
                <span className="case-peek__weapon">{weapon}</span>
                {finish && <span className="case-peek__finish">{finish}</span>}
              </li>
            );
          })}
          {hasRare && (
            <li className="case-peek__tile case-peek__tile--gold case-peek__tile--rare">
              <span className="case-peek__art case-peek__art--rare">
                {rareArt ? <img src={rareArt} alt="" draggable={false} /> : null}
                <span className="case-peek__star" aria-hidden="true">
                  {'★'}
                </span>
              </span>
              <span className="case-peek__weapon">{t('shop.contents.rare')}</span>
              {contents.rare.length > 0 && (
                <span className="case-peek__finish">
                  {t('shop.contents.rareCount').replace('{n}', String(contents.rare.length))}
                </span>
              )}
            </li>
          )}
        </ul>
      )}
      {kinds.length > 0 && <p className="case-peek__kinds">{'★ '}{kinds.join(' · ')}</p>}
    </div>,
    document.body,
  );
}
