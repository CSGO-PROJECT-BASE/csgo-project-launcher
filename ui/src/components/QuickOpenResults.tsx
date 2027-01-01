import { useCallback, useEffect, useMemo, useRef, useState } from 'react';

import { Button } from './Button';
import { ItemCard, cardArtKeys, rarityClass } from './ItemCard';
import { InstaSummary, QuickOpenStats } from './QuickOpenLive';
import { ResultRow } from './ResultRow';
import { UnlockReel, buildReelStrip, reelArtKeys, reelWorthRunning } from './UnlockReel';
import { useItemImages } from '../pages/inventoryImages';
import type { InventoryEntry, QuickOpenResult } from '../bridge/types';
import { useT } from '../i18n/i18n';
import { bestGrade, playGameSound, revealSound } from '../gameSounds';
import './AfterMatch.css';
import './QuickOpenLive.css';
import './QuickOpenResults.css';

/**
 * What a quick open produced, shown the way the after-match screen shows
 * the match's drops: one card, the items in a grid, name coloured by
 * rarity, rarity · wear · price underneath. The same CSS (AfterMatch.css),
 * on purpose -- an admin who has seen one has seen the other.
 *
 * The best item leads. The list from the launcher is in opening order; here
 * it is sorted by price (unpriced last, then by rarity), because the one
 * thing anybody wants to know after opening sixty cases is whether the
 * knife came out.
 */

/** How many of the haul's lines get their artwork. */
const LIST_ART_LIMIT = 120;

/** How long the reel holds still while the card cross-fades in (--motion-crossfade and a beat). */
const CONTINUED_REEL_DELAY_MS = 700;

/** The haul's rows drawn with the card, then in chunks after it has settled. */
const LIST_FIRST_ROWS = 40;
const LIST_CHUNK_ROWS = 120;
const LIST_SETTLE_MS = 900;
const LIST_CHUNK_MS = 60;

const RARITY_ORDER: Record<string, number> = {
  gold: 7,
  contraband: 6,
  covert: 5,
  classified: 4,
  restricted: 3,
  milspec: 2,
  industrial: 1,
  consumer: 0,
};

/**
 * The card is shared with the trade-up (8 Oct 2026): `eyebrow`, `title` and
 * `sectionTitle` replace the quick-open wording when given, and `items` is
 * the row list to draw when the result keeps it under another name.
 */
export function QuickOpenResults({
  result,
  onClose,
  eyebrow,
  title,
  sectionTitle,
  items: itemsOverride,
  inventoryItems,
  onLock,
  locking,
  continued = false,
  quiet = false,
}: {
  result: Pick<QuickOpenResult, 'items' | 'opened' | 'failures' | 'total' | 'message'> &
    Partial<Pick<QuickOpenResult, 'spent' | 'value' | 'roiPercent' | 'top' | 'unpricedCases' | 'unpricedItems' | 'insta'>>;
  onClose: () => void;
  eyebrow?: string;
  title?: string;
  sectionTitle?: string;
  items?: QuickOpenResult['items'];
  /**
   * 18 Oct 2026: the inventory's own rows, so the run's most valuable pulls
   * are drawn as the real item cards -- padlock and all -- instead of lines.
   */
  inventoryItems?: InventoryEntry[];
  onLock?: (itemId: number) => void;
  locking?: ReadonlySet<number>;
  /**
   * Opened straight from the live screen (20 Oct 2026): the backdrop is
   * already there, so it does not fade in again, and the card cross-fades
   * with the live one instead of popping in. The reel waits for the fade.
   */
  continued?: boolean;
  /**
   * No sounds at all (20 Oct 2026): no popup, no reel ticks, no reveal. A
   * quick open's card is quiet; an auto trade-up's keeps the contract's.
   */
  quiet?: boolean;
}) {
  const t = useT();

  // The top pulls as inventory cards, matched by host id. A pull the grid has
  // not re-read yet simply appears a moment later, when it has.
  const topCards = useMemo(() => {
    if (!inventoryItems || !result.top || result.top.length === 0) return [];
    const byDbId = new Map(inventoryItems.filter((item) => item.dbItemId > 0).map((item) => [item.dbItemId, item]));
    return result.top
      .map((pull) => byDbId.get(pull.id))
      .filter((item): item is InventoryEntry => item !== undefined);
  }, [inventoryItems, result.top]);
  const { images, request } = useItemImages();
  useEffect(() => {
    const keys = topCards.flatMap((item) => cardArtKeys(item));
    if (keys.length > 0) request(keys);
  }, [topCards, request]);

  useEffect(() => {
    const onKey = (event: KeyboardEvent) => {
      if (event.key === 'Escape') onClose();
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, [onClose]);

  const items = useMemo(() => {
    const list = [...(itemsOverride ?? result.items ?? [])];
    list.sort((a, b) => {
      const pa = a.priceCents ?? -1;
      const pb = b.priceCents ?? -1;
      if (pa !== pb) return pb - pa;
      return (RARITY_ORDER[rarityClass(b.rarity)] ?? 0) - (RARITY_ORDER[rarityClass(a.rarity)] ?? 0);
    });
    return list;
  }, [result.items, itemsOverride]);

  // The reel (R2): the run's own pulls roll under the needle and stop on the
  // best -- the filler drawn from the whole run at case odds (22 Oct 2026),
  // not from its dearest pulls. Only when there are enough different pulls
  // to fill a strip.
  const winner = items[0] ?? null;
  const [reel, setReel] = useState<'off' | 'rolling' | 'landed'>(() =>
    winner && reelWorthRunning(items) ? 'rolling' : 'off',
  );
  const reelOn = reel !== 'off';
  const strip = useMemo(() => (winner && reelOn ? buildReelStrip(items, winner) : null), [items, winner, reelOn]);
  // The strip's pictures go first: the reel waits for them before it rolls.
  useEffect(() => {
    if (strip) request(reelArtKeys(strip));
  }, [strip, request]);
  const rolling = reel === 'rolling';

  // Artwork for the most valuable pulls in the list (it is sorted dearest
  // first). A run of a thousand containers lists a thousand lines; the rest
  // keep their words and grade bar without asking for a thousand images.
  // Not while the reel spins (22 Oct 2026): every batch that lands re-renders
  // the card, and those frames were the reel's stutter.
  useEffect(() => {
    if (rolling) return;
    const keys = items.slice(0, LIST_ART_LIMIT).map((item) => item.artKey).filter((key) => key !== '');
    if (keys.length > 0) request(keys);
  }, [items, request, rolling]);

  // The haul's list is drawn in chunks (20 Oct 2026). A thousand-case run
  // lists a thousand rows, and drawing them all in the same frame the card
  // opens in is what made the hand-over from the live screen stutter. The
  // first rows go in at once (they are the dearest, and all that fits on
  // screen); the rest follow once the card has settled.
  const [listed, setListed] = useState(() => Math.min(items.length, LIST_FIRST_ROWS));
  useEffect(() => {
    // Held while the reel spins, for the same reason as the artwork.
    if (rolling || listed >= items.length) return undefined;
    const timer = window.setTimeout(
      () => setListed((n) => Math.min(items.length, n + LIST_CHUNK_ROWS)),
      listed === LIST_FIRST_ROWS ? LIST_SETTLE_MS : LIST_CHUNK_MS,
    );
    return () => window.clearTimeout(timer);
  }, [listed, items.length, rolling]);

  const opened = result.opened ?? items.length;
  const failures = result.failures ?? [];
  // One figure for the whole haul, formatted by the launcher -- and only sent
  // when every item has a price, so a partial total never reads as a total.
  const totalText = result.total ?? null;

  // The case reveal, once, in the key of the best thing that came out: as
  // the reel stops, or straight away when there is no reel.
  const revealed = useRef(false);
  const reveal = useCallback(() => {
    if (revealed.current || items.length === 0) return;
    revealed.current = true;
    if (quiet) return;
    const grade = bestGrade(items.map((item) => item.rarity));
    if (grade) playGameSound(revealSound(grade));
  }, [items, quiet]);
  useEffect(() => {
    if (reel === 'off') reveal();
  }, [reel, reveal]);

  return (
    <div
      className={`dialog-overlay${continued ? ' dialog-overlay--continued' : ''}`}
      role="dialog"
      aria-modal="true"
      aria-labelledby="quick-open-title"
      data-game-sound={quiet ? 'quiet' : undefined}
    >
      <div className={`dialog quick-open-results${continued ? ' quick-open-results--continued' : ''}`}>
        <div className="aftermatch__banner quick-open-results__banner">
          <div className="aftermatch__banner-shade" />
          <div className="aftermatch__banner-text">
            <p className="overline aftermatch__eyebrow">{eyebrow ?? t('itm.qo.resultEyebrow')}</p>
            <h2 id="quick-open-title" className="aftermatch__result">
              {title ?? t('itm.qo.openedN').replace('{n}', String(opened))}
            </h2>
            {totalText && <p className="aftermatch__rating-note">{t('itm.qo.totalValue').replace('{value}', totalText)}</p>}
          </div>
        </div>

        <div className="aftermatch__body">
          {reel !== 'off' && strip && (
            <section className="aftermatch__drops">
              <p className="overline aftermatch__section-title">{t('itm.qo.reel.title')}</p>
              <UnlockReel
                strip={strip}
                images={images}
                delayMs={continued ? CONTINUED_REEL_DELAY_MS : 0}
                silent={quiet}
                onLanded={() => {
                  setReel('landed');
                  reveal();
                }}
              />
            </section>
          )}
          {result.spent !== undefined && (
            <QuickOpenStats
              opened={opened}
              spent={result.spent}
              value={result.value}
              roiPercent={result.roiPercent}
              unpriced={(result.unpricedCases ?? 0) + (result.unpricedItems ?? 0)}
            />
          )}
          {result.insta && <InstaSummary insta={result.insta} />}

          {topCards.length > 0 && (
            <section className="aftermatch__drops">
              <p className="overline aftermatch__section-title">{t('itm.qo.top10')}</p>
              <p className="row__meta">{t('itm.qo.top10Hint')}</p>
              <ul className="quick-open-results__cards">
                {topCards.map((item) => (
                  <li key={item.id}>
                    <ItemCard
                      item={item}
                      images={images}
                      variant="compact"
                      busy={locking?.has(item.id) ?? false}
                      onLock={onLock ? () => onLock(item.id) : undefined}
                    />
                  </li>
                ))}
              </ul>
            </section>
          )}

          <section className="aftermatch__drops">
            <p className="overline aftermatch__section-title">{sectionTitle ?? t('itm.qo.results')}</p>
            {items.length > 0 ? (
              <ul className="aftermatch__drop-list">
                {items.slice(0, listed).map((item) => (
                  <ResultRow
                    key={item.id}
                    item={item}
                    art={item.artKey ? images.get(item.artKey) : undefined}
                    showFrom
                  />
                ))}
              </ul>
            ) : (
              <p className="aftermatch__rating-note">{t('itm.qo.none')}</p>
            )}
          </section>

          {failures.length > 0 && (
            <section className="aftermatch__drops">
              <p className="overline aftermatch__section-title">{t('itm.qo.failures')}</p>
              <ul className="quick-open-results__failures">
                {failures.map((failure, index) => (
                  <li key={`${failure.name}-${index}`} className="row__meta">
                    <strong>{failure.name}</strong> — {failure.reason}
                  </li>
                ))}
              </ul>
            </section>
          )}

          {result.message && <p className="aftermatch__note">{result.message}</p>}
        </div>

        <div className="aftermatch__actions">
          <Button variant="primary" onClick={onClose}>{t('am.close')}</Button>
        </div>
      </div>
    </div>
  );
}
