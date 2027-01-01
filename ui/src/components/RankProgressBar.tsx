import { useEffect, useState } from 'react';
import type { ModeProgress } from '../rankProgress';
import { rankMove } from '../rankProgress';
import { tierClass } from '../rankTier';
import { useCount, useT } from '../i18n/i18n';
import './RankProgressBar.css';

/**
 * The next rank bar (23 Dec 2026): the rank you hold, the rank above, a bar
 * between them and "{n} points to {rank}". During placements it shows how
 * many of the 10 are played instead.
 *
 * Every number comes from rankProgress.ts (modeProgress), so Home, the Play
 * queue cards (their own strip, QueueCards.tsx), the profile and the
 * after-match card always agree. Pass `progress` as null and
 * nothing is drawn -- still loading, no rating, or numbers that do not agree.
 *
 * After a match, pass `before` (the rating before it) and `delta`: the bar
 * moves from where it was to where it is now. A rank up starts the new rank
 * from empty; a rank down starts it from full. With reduced motion it is
 * simply drawn where it ends.
 */
interface BarProps {
  progress: ModeProgress | null;
  /** A small mode name before the bar ("5v5", "Wingman"), or none. */
  label?: string;
  /** The rating before the match, for the after-match card. */
  before?: number | null;
  delta?: number | null;
  /** The ladder, needed with `before` to tell a rank up or down. */
  ladder?: unknown;
  compact?: boolean;
}

export function RankProgressBar(props: BarProps) {
  const { progress } = props;
  if (progress === null) return null;
  // Drawn fresh once the numbers are in, and again for a new rating, so the
  // move after a match always starts from the rating before it -- not from
  // an empty bar left over from while the numbers were loading.
  const key =
    progress.kind === 'rated'
      ? `r${progress.rating}:${typeof props.before === 'number' ? props.before : ''}`
      : `p${progress.placement.played}:${progress.placement.required}`;
  return <Bar key={key} {...props} progress={progress} />;
}

// The bar towards the next rank.
function Bar({ progress, label, before, delta, ladder, compact = false }: BarProps & { progress: ModeProgress }) {
  const t = useT();
  const count = useCount();
  const rated = progress.kind === 'rated' ? progress : null;
  const target = progress.kind === 'rated' ? progress.progress.fraction : progress.placement.fraction;

  // Where the fill starts, for the after-match move.
  const move = rated && typeof before === 'number' ? rankMove(before, rated.rating, ladder) : null;
  let start = target;
  let oldFraction: number | null = null;
  if (rated && move === 'same' && typeof before === 'number' && rated.progress.to !== null) {
    const span = rated.progress.to - rated.progress.from;
    oldFraction = Math.min(1, Math.max(0, (Math.round(before) - rated.progress.from) / span));
    start = oldFraction;
  } else if (move === 'up') {
    start = 0;
  } else if (move === 'down') {
    start = 1;
  }

  const [width, setWidth] = useState(() => (reducedMotion() ? target : start));
  useEffect(() => {
    if (reducedMotion()) {
      setWidth(target);
      return;
    }
    // Two frames: the first paints the starting width, the second moves it.
    let second = 0;
    const first = window.requestAnimationFrame(() => {
      second = window.requestAnimationFrame(() => setWidth(target));
    });
    return () => {
      window.cancelAnimationFrame(first);
      window.cancelAnimationFrame(second);
    };
  }, [target]);

  if (progress.kind === 'placement') {
    const { played, required } = progress.placement;
    const text = t('rank.bar.placements').replace('{x}', String(played)).replace('{y}', String(required));
    return (
      <div className={`rank-bar rank-bar--placement${compact ? ' rank-bar--compact' : ''}`}>
        <div className="rank-bar__row">
          {label && <span className="overline rank-bar__mode">{label}</span>}
          <div
            className="rank-bar__steps"
            role="progressbar"
            aria-label={text}
            aria-valuemin={0}
            aria-valuemax={required}
            aria-valuenow={played}
          >
            {Array.from({ length: required }, (_, index) => (
              <span key={index} className={index < played ? 'rank-bar__step rank-bar__step--done' : 'rank-bar__step'} />
            ))}
          </div>
        </div>
        <p className="rank-bar__note">{text}</p>
      </div>
    );
  }

  const p = progress.progress;
  const note = p.top
    ? t('am.topRank')
    : count('rank.bar.toNext', p.pointsToNext ?? 0).replace('{n}', String(p.pointsToNext ?? 0)).replace('{rank}', p.next ?? '');
  // The bit this match added or took away, inside one rank.
  const gained = oldFraction !== null && p.fraction > oldFraction;
  const lost = oldFraction !== null && p.fraction < oldFraction;
  const percent = (value: number) => `${(Math.min(1, Math.max(0, value)) * 100).toFixed(1)}%`;

  return (
    <div className={`rank-bar${compact ? ' rank-bar--compact' : ''}${p.top ? ' rank-bar--top' : ''}`}>
      <div className="rank-bar__row">
        {label && <span className="overline rank-bar__mode">{label}</span>}
        <span className={`rank-bar__tier rank-tier--${tierClass(p.tier)}`}>{p.tier}</span>
        <div
          className="rank-bar__track"
          role="progressbar"
          aria-label={note}
          aria-valuemin={0}
          aria-valuemax={100}
          aria-valuenow={Math.round(p.fraction * 100)}
        >
          {lost && oldFraction !== null && (
            <span className="rank-bar__lost" style={{ insetInlineStart: percent(p.fraction), width: percent(oldFraction - p.fraction) }} />
          )}
          <span className="rank-bar__fill" style={{ width: percent(width) }} />
          {gained && oldFraction !== null && (
            <span className="rank-bar__gain" style={{ insetInlineStart: percent(oldFraction), width: percent(p.fraction - oldFraction) }} />
          )}
        </div>
        {p.next !== null ? (
          <span className={`rank-bar__tier rank-bar__tier--next rank-tier--${tierClass(p.next)}`}>{p.next}</span>
        ) : null}
        {typeof delta === 'number' && delta !== 0 && (
          <span dir="ltr" className={`rank-bar__delta ${delta > 0 ? 'rank-bar__delta--up' : 'rank-bar__delta--down'}`}>
            {delta > 0 ? `+${delta}` : `\u2212${Math.abs(delta)}`}
          </span>
        )}
      </div>
      <p className="rank-bar__note">
        {note}
        {p.oneWin && <span className="rank-bar__win">{t('rank.bar.oneWin')}</span>}
      </p>
    </div>
  );
}

function reducedMotion(): boolean {
  return typeof window !== 'undefined' && window.matchMedia?.('(prefers-reduced-motion: reduce)').matches === true;
}
