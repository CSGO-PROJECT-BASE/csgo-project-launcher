import { useEffect, useState } from 'react';

import { Icon } from '../Icon';
import { medalClass } from '../ItemCard';
import type { AppliedSticker } from '../../bridge/types';
import { useT } from '../../i18n/i18n';
import { charmMarkLabel, useCharmMark, useCharmMarkPicture } from '../../charmMarks';
import { useItemImages } from '../../pages/inventoryImages';
import { WEAR_BUCKETS, formatFloat } from '../../wear';

/**
 * What the inspect window says about the item under the 3D view (R2, 20 Oct
 * 2026): the float on a ruler of the five wear bands with a needle that
 * sweeps to it, the float medal when it has one, and the stickers in their
 * slots with their scrape. The 3D view shows the item; this is the frame that
 * reads it out, the way the game's inspect panel does.
 */
export interface InspectDetail {
  floatValue: number | null;
  /** 1-3 when this is one of the host's three lowest floats of the skin. */
  floatRank?: number;
  floatRankOf?: number;
  stickers: AppliedSticker[];
}

export function InspectFacts({ detail, name, dbItemId }: { detail: InspectDetail; name: string; dbItemId?: number }) {
  const t = useT();
  const hasFloat = detail.floatValue !== null && Number.isFinite(detail.floatValue);
  // The charm or sticker slab on the item (11 Dec 2026), with a slab's sticker named.
  const charm = useCharmMark(dbItemId);
  const charmArt = useCharmMarkPicture(charm);
  const charmLabel = charm ? charmMarkLabel(charm, t) : '';
  if (!hasFloat && detail.stickers.length === 0 && !charm) return null;
  return (
    <div className="inspect-facts">
      {hasFloat && (
        <FloatRuler
          value={detail.floatValue as number}
          rank={detail.floatRank}
          rankOf={detail.floatRankOf}
          name={name}
        />
      )}
      {detail.stickers.length > 0 && <StickerSlots stickers={detail.stickers} />}
      {charm && (
        <div className="charm-fact" title={charmLabel}>
          <span className="charm-fact__tile">
            {charmArt ? <img src={charmArt} alt="" /> : null}
          </span>
          <span className="charm-fact__words">
            <span className="charm-fact__kind">{charm.charmId === 2 ? t('studio.charmSlab') : t('studio.charm')}</span>
            <span className="charm-fact__name">
              {charm.charmId === 2 ? charm.stickerName : charm.name}
              {charm.charmId !== 2 && charm.hasPattern
                ? `, ${t('itm.card.pattern').replace('{n}', String(charm.pattern))}`
                : ''}
            </span>
          </span>
        </div>
      )}
    </div>
  );
}

function FloatRuler({ value, rank, rankOf, name }: { value: number; rank?: number; rankOf?: number; name: string }) {
  const t = useT();
  const clamped = Math.min(1, Math.max(0, value));
  // The needle starts at 0 and sweeps to the value once drawn; with reduced
  // motion the transition is off and it is simply there.
  const [shown, setShown] = useState(0);
  useEffect(() => {
    const frame = window.requestAnimationFrame(() => setShown(clamped));
    return () => window.cancelAnimationFrame(frame);
  }, [clamped]);

  const bucket = WEAR_BUCKETS.find((b) => clamped >= b.min && (clamped < b.max || b.id === 'BS'));
  // The bands sit side by side with a small gap between each, so the
  // needle is placed on the bar minus those gaps, then moved past one gap for
  // every band before the one it is in. It is also kept 1px inside its own
  // band, so a float right on a line (0.07, 0.15, 0.38, 0.45) never sits in
  // the gap or the band next door. Fixed 9 Dec 2026: a 0.072 Minimal Wear
  // knife showed its needle inside Factory New.
  const gaps = WEAR_BUCKETS.length - 1;
  const shownIndex = Math.max(0, WEAR_BUCKETS.findIndex((b) => shown >= b.min && (shown < b.max || b.id === 'BS')));
  const shownBand = WEAR_BUCKETS[shownIndex] ?? WEAR_BUCKETS[0]!;
  const bar = `(100% - ${gaps} * var(--space-0-5))`;
  const along = (at: number) => `${at} * ${bar} + ${shownIndex} * var(--space-0-5)`;
  const needleAt = `clamp(calc(${along(shownBand.min)} + 1px), calc(${along(shown)}), calc(${along(shownBand.max)} - 1px))`;
  const medal = medalClass(rank);
  const medalText = medal
    ? (rankOf ? t('itm.card.medalOf') : t('itm.card.medal'))
        .replace('{rank}', String(rank))
        .replace('{name}', name)
        .replace('{total}', String(rankOf ?? ''))
    : null;

  return (
    <div className="float-ruler">
      <p className="float-ruler__value">
        <span className="float-ruler__number">
          {bucket
            ? t('itm.card.floatWear').replace('{value}', formatFloat(value)).replace('{wear}', t(bucket.labelKey))
            : t('itm.card.float').replace('{value}', formatFloat(value))}
        </span>
        {medal && medalText && (
          <span className={`float-ruler__medal float-ruler__medal--${medal}`} title={medalText}>
            <Icon name="medal" size={14} />
            {medalText}
          </span>
        )}
      </p>
      <div
        className="float-ruler__track"
        role="meter"
        aria-label={t('itm.card.float').replace('{value}', formatFloat(value))}
        aria-valuemin={0}
        aria-valuemax={1}
        aria-valuenow={value}
        aria-valuetext={formatFloat(value)}
      >
        {WEAR_BUCKETS.map((b) => (
          <span
            key={b.id}
            className={`float-ruler__band float-ruler__band--${b.id.toLowerCase()}${b === bucket ? ' float-ruler__band--on' : ''}`}
            style={{ flex: `${b.max - b.min} 1 0px` }}
            title={t(b.labelKey)}
          >
            <span className="float-ruler__band-label">{b.short}</span>
          </span>
        ))}
        <span className="float-ruler__needle" style={{ insetInlineStart: needleAt }} aria-hidden="true" />
      </div>
    </div>
  );
}

// The stickers on an item, with how scraped they are.
function StickerSlots({ stickers }: { stickers: AppliedSticker[] }) {
  const t = useT();
  const { images, request } = useItemImages();
  useEffect(() => {
    const keys = stickers.map((s) => s.artKey).filter((key) => key !== '');
    if (keys.length > 0) request(keys);
  }, [stickers, request]);
  const ordered = [...stickers].sort((a, b) => a.slot - b.slot);
  return (
    <ul className="sticker-slots">
      {ordered.map((sticker) => {
        const named = sticker.name || t('itm.card.stickerKit').replace('{kit}', String(sticker.kit));
        const label =
          sticker.wear > 0
            ? t('itm.card.stickerScraped').replace('{sticker}', named).replace('{n}', String(Math.round(sticker.wear * 100)))
            : named;
        const art = sticker.artKey ? images.get(sticker.artKey) : undefined;
        return (
          <li key={`${sticker.slot}-${sticker.kit}`} className="sticker-slots__slot" title={label}>
            <span className="sticker-slots__number" aria-hidden="true">{sticker.slot + 1}</span>
            {art ? (
              // Scrape shows as fading, as it does on the weapon.
              <img src={art} alt={label} style={{ opacity: 1 - sticker.wear * 0.7 }} />
            ) : (
              <span className="sticker-slots__blank">{label}</span>
            )}
          </li>
        );
      })}
    </ul>
  );
}
