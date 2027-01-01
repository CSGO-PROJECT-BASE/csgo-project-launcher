import { useEffect, useMemo, useRef } from 'react';

import { Button } from './Button';
import { ResultRow } from './ResultRow';
import { useItemImages } from '../pages/inventoryImages';
import { formatFloat } from '../wear';
import type { QuickOpenInstaResult, QuickOpenItem, QuickOpenProgress } from '../bridge/types';
import { useT } from '../i18n/i18n';
import './AfterMatch.css';
import './QuickOpenLive.css';

/**
 * The quick open's live screen (18 Oct 2026): while a run goes, the dearest
 * pulls so far, best first, with what the opened containers were worth, what
 * came out and the ROI -- all from inventory.quick-open.progress, which the
 * launcher sends per batch of containers (per container on an older host).
 * A pull that has just joined the board is drawn with a short reveal, so a
 * knife arriving reads as an event rather than a reshuffle.
 *
 * It only watches: closing it ("keep going in the background") changes
 * nothing about the run, and the results card still opens when it finishes.
 */

/** "Float 0.0712345 · Pattern #661" for a skin; empty for anything else. */
export function floatPatternText(item: QuickOpenItem, patternLabel: string): string {
  const parts: string[] = [];
  if (item.floatValue !== null && item.floatValue !== undefined) parts.push(formatFloat(item.floatValue));
  if (item.pattern !== null && item.pattern !== undefined) parts.push(patternLabel.replace('{n}', String(item.pattern)));
  return parts.join(' · ');
}

export function formatRoi(roi: number | null | undefined): string | null {
  if (roi === null || roi === undefined || !Number.isFinite(roi)) return null;
  const rounded = Math.abs(roi) >= 100 ? roi.toFixed(0) : roi.toFixed(1);
  return `${roi >= 0 ? '+' : ''}${rounded}%`;
}

export function QuickOpenStats({
  opened,
  spent,
  value,
  roiPercent,
  unpriced,
}: {
  opened: number;
  spent?: string;
  value?: string;
  roiPercent?: number | null;
  unpriced: number;
}) {
  const t = useT();
  const roi = formatRoi(roiPercent);
  return (
    <div className="qo-stats">
      <div className="qo-stats__cell">
        <span className="overline">{t('itm.qo.stat.opened')}</span>
        <strong className="qo-stats__figure">{opened.toLocaleString()}</strong>
      </div>
      <div className="qo-stats__cell">
        <span className="overline">{t('itm.qo.stat.spent')}</span>
        <strong className="qo-stats__figure">{spent ?? '…'}</strong>
      </div>
      <div className="qo-stats__cell">
        <span className="overline">{t('itm.qo.stat.returned')}</span>
        <strong className="qo-stats__figure">{value ?? '…'}</strong>
      </div>
      <div className="qo-stats__cell">
        <span className="overline">{t('itm.qo.stat.roi')}</span>
        <strong
          className={`qo-stats__figure${
            roi === null ? '' : (roiPercent ?? 0) >= 0 ? ' qo-stats__figure--up' : ' qo-stats__figure--down'
          }`}
        >
          {roi ?? '–'}
        </strong>
      </div>
      {unpriced > 0 && (
        <p className="row__meta qo-stats__note">{t('itm.qo.stat.unpriced').replace('{n}', String(unpriced))}</p>
      )}
    </div>
  );
}

/**
 * One line on what the insta filter did (19 Oct 2026): "selling 40 of 212"
 * while it goes, then "sold 212 items for £18.40 (worth £31.02)" and, when
 * some were kept or it stopped early, why.
 */
export function InstaSummary({ insta }: { insta: QuickOpenInstaResult }) {
  const t = useT();
  if (insta.selling) {
    return (
      <p className="notice qo-insta-line">
        {t('itm.qo.insta.selling').replace('{sold}', String(insta.sold)).replace('{n}', String(insta.matched))}
      </p>
    );
  }
  if (insta.matched === 0) {
    return <p className="row__meta qo-insta-line">{t('itm.qo.insta.nothingMatched')}</p>;
  }
  return (
    <div className="notice qo-insta-line">
      <p>
        {insta.sold > 0
          ? t('itm.qo.insta.result')
              .replace('{n}', insta.sold.toLocaleString())
              .replace('{payout}', insta.payout)
              .replace('{value}', insta.value)
          : t('itm.qo.insta.soldNone')}
      </p>
      {insta.kept > 0 && (
        <p className="row__meta">{t('itm.qo.insta.kept').replace('{n}', insta.kept.toLocaleString())}</p>
      )}
      {insta.note && <p className="row__meta">{insta.note}</p>}
    </div>
  );
}

export function QuickOpenLive({
  progress,
  onHide,
  leaving = false,
}: {
  progress: QuickOpenProgress;
  onHide: () => void;
  /**
   * The run has finished and the results card is opening underneath: the
   * card fades out over it instead of vanishing, so the two cross-fade.
   */
  leaving?: boolean;
}) {
  const t = useT();
  const top: QuickOpenItem[] = useMemo(() => progress.top ?? [], [progress.top]);
  const { images, request } = useItemImages();
  useEffect(() => {
    const keys = top.map((item) => item.artKey).filter((key) => key !== '');
    if (keys.length > 0) request(keys);
  }, [top, request]);

  // Which rows are new since the last update, for the reveal.
  const seen = useRef<Set<number>>(new Set());
  const fresh = useMemo(() => {
    const next = new Set<number>();
    for (const item of top) if (!seen.current.has(item.id)) next.add(item.id);
    return next;
  }, [top]);
  useEffect(() => {
    for (const item of top) seen.current.add(item.id);
  }, [top]);
  // No sounds while a quick open runs (20 Oct 2026, at the owner's request):
  // a long run is hundreds of pulls, and any sound per pull is noise.

  useEffect(() => {
    const onKey = (event: KeyboardEvent) => {
      if (event.key === 'Escape') onHide();
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, [onHide]);

  const done = Math.min(progress.done, progress.total);
  const percent = progress.total > 0 ? Math.round((done / progress.total) * 100) : 0;

  return (
    <div
      className={`dialog-overlay${leaving ? ' qo-live-overlay--leaving' : ''}`}
      role="dialog"
      aria-modal="true"
      aria-labelledby="qo-live-title"
      aria-hidden={leaving || undefined}
      data-game-sound="quiet"
    >
      <div className={`dialog qo-live${leaving ? ' qo-live--leaving' : ''}`}>
        <div className="qo-live__head">
          <p className="overline aftermatch__eyebrow">{t('itm.qo.resultEyebrow')}</p>
          <h2 id="qo-live-title" className="qo-live__title">
            {t('itm.qo.live.title')
              .replace('{done}', done.toLocaleString())
              .replace('{total}', progress.total.toLocaleString())}
          </h2>
          <div className="qo-live__bar" aria-hidden="true">
            <span className="qo-live__bar-fill" style={{ width: `${percent}%` }} />
          </div>
          <QuickOpenStats
            opened={progress.opened}
            spent={progress.spent}
            value={progress.value}
            roiPercent={progress.roiPercent}
            unpriced={(progress.unpricedCases ?? 0) + (progress.unpricedItems ?? 0)}
          />
          {progress.insta && <InstaSummary insta={progress.insta} />}
        </div>

        <div className="aftermatch__body">
          <p className="overline aftermatch__section-title">{t('itm.qo.live.best')}</p>
          {top.length === 0 ? (
            <p className="aftermatch__rating-note">{t('itm.qo.live.waiting')}</p>
          ) : (
            <ol className="qo-live__board">
              {top.map((item, index) => (
                <ResultRow
                  key={item.id}
                  item={item}
                  art={item.artKey ? images.get(item.artKey) : undefined}
                  layout="board"
                  rank={index + 1}
                  fresh={fresh.has(item.id)}
                />
              ))}
            </ol>
          )}
        </div>

        <div className="aftermatch__actions">
          <Button onClick={onHide}>{t('itm.qo.live.hide')}</Button>
        </div>
      </div>
    </div>
  );
}
