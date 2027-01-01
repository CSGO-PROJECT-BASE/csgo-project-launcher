// The accept prompt.

import { useRef } from 'react';

import { Icon } from './Icon';
import type { MatchmakingState } from '../bridge/types';
import { useT } from '../i18n/i18n';
import './AcceptMatchPopup.css';

interface AcceptMatchPopupProps {
  mm: MatchmakingState;
  /** Seconds since the epoch, ticking, so the accept clock counts down. */
  now: number;
  /** Whether an accept request is in flight. */
  busy: boolean;
  onAccept: () => void;
  onDecline: () => void;
  error: string | null;
}

// The ring is drawn on a 100-unit box: radius 44 leaves room for the stroke.
const RING_R = 44;
const RING_LENGTH = 2 * Math.PI * RING_R;

/**
 * The ready-check, as the game draws it (R2, 20 Oct 2026): a band across the
 * whole window rather than a card, with the seconds left in a ring, one slot
 * per player in the lobby filling as they accept, and a green ACCEPT.
 *
 * Shown the moment the coordinator forms a lobby in the `ready_check` phase --
 * a full lobby has been packed out of the queue, and every one of them has to
 * press ACCEPT before the veto begins. It is a MODAL overlay rather than a
 * panel on the Play page because a match can be found while the player is
 * anywhere in the launcher, and missing the window means the lobby is torn
 * down around them. The gate that mounts this (MatchAcceptGate) plays and
 * stops the countdown sound; this component only renders the prompt.
 *
 * The counts and the deadline are the coordinator's -- this page renders them
 * and never decides that everyone is in. The field names are the ready-check
 * ones the snapshot carries: readyAccepted / readyTotal / readyYou. The ring's
 * full length is the time left when the prompt first appeared: the snapshot
 * carries only the deadline, not the window's length.
 */
export function AcceptMatchPopup({ mm, now, busy, onAccept, onDecline, error }: AcceptMatchPopupProps) {
  const t = useT();
  const remaining = mm.readyEndsAt > now ? mm.readyEndsAt - now : 0;
  const accepted = Math.max(0, mm.readyAccepted);
  const needed = Math.max(accepted, mm.readyTotal);
  const iAccepted = mm.readyYou;

  // The ring's full length: the time left when this ready check first showed.
  // 18 Nov 2026: learnt once per check (readyEndsAt names the check) rather
  // than as the biggest value ever seen, so one bad frame can no longer
  // leave the ring nearly empty for the rest of the countdown.
  const windowLength = useRef({ endsAt: 0, seconds: 0 });
  if (windowLength.current.endsAt !== mm.readyEndsAt && remaining > 0) {
    windowLength.current = { endsAt: mm.readyEndsAt, seconds: remaining };
  }
  const full = windowLength.current.seconds;
  const share = full > 0 ? Math.min(1, remaining / full) : 0;

  return (
    <div className="accept-overlay" role="dialog" aria-modal="true" aria-labelledby="accept-band-title">
      <div className={`accept-band${remaining <= 5 ? ' accept-band--late' : ''}`}>
        <div className="accept-band__inner">
          <div className="accept-band__clock" aria-hidden="true">
            <svg className="accept-band__ring" viewBox="0 0 100 100">
              <circle className="accept-band__ring-track" cx="50" cy="50" r={RING_R} />
              <circle
                className="accept-band__ring-left"
                cx="50"
                cy="50"
                r={RING_R}
                strokeDasharray={RING_LENGTH}
                strokeDashoffset={RING_LENGTH * (1 - share)}
              />
            </svg>
            <span className="accept-band__seconds">{remaining}</span>
          </div>

          <div className="accept-band__main">
            <h2 id="accept-band-title" className="accept-band__title">
              {t('notify.matchFound.title')}
            </h2>
            {/* One slot per player. The count is the reassuring part: you can
                see the lobby fill as the others accept, so a slow one reads
                as "waiting" rather than "broken". */}
            <ol className="accept-band__slots" aria-hidden="true">
              {Array.from({ length: needed }, (_, index) => (
                <li
                  key={index}
                  className={`accept-band__slot${index < accepted ? ' accept-band__slot--in' : ''}`}
                >
                  {index < accepted && <Icon name="check" size={14} />}
                </li>
              ))}
            </ol>
            <p className="accept-band__count">
              <span className="accept-band__count-now">{accepted}</span>
              {' / '}
              {needed} {t('ply.accept.acceptedLabel')}
              <span className="accept-band__time">
                {' · '}
                {remaining > 0 ? t('ply.accept.secondsLeft').replace('{n}', String(remaining)) : t('ply.accept.timeUp')}
              </span>
            </p>
          </div>

          <div className="accept-band__side">
            {iAccepted ? (
              <p className="accept-band__waiting" role="status">
                <Icon name="check" size={18} className="accept-band__waiting-icon" />
                <span>{t('ply.accept.waiting')}</span>
              </p>
            ) : (
              <>
                {/* Enabled for as long as the prompt is shown, never gated on
                    the local countdown: `remaining` is derived from the HOST's
                    `readyEndsAt` measured against THIS machine's clock, so a
                    few seconds of skew ahead would grey the button out while
                    the host still accepts -- locking the player out of
                    accepting and then banning them for "not accepting". The
                    host is authoritative and answers a late/closed accept
                    idempotently, so let it decide. */}
                <button
                  type="button"
                  className="accept-band__accept"
                  disabled={busy || mm.duelHold === 'you'}
                  onClick={onAccept}
                >
                  {t('ply.accept.button')}
                </button>
                <button
                  type="button"
                  className="accept-band__decline"
                  disabled={busy}
                  onClick={onDecline}
                >
                  {t('common.decline')}
                </button>
              </>
            )}
          </div>
        </div>
        {/* A cup match called in the middle of somebody's honour duel (22 Dec 2026). */}
        {mm.duelHold === 'you' && <p className="notice accept-band__error">{t('ply.duel.readyUp')}</p>}
        {mm.duelMate && (
          <p className="notice accept-band__error">
            {(mm.duelMateMinutes
              ? t('ply.duel.mateMinutes').replace('{n}', String(mm.duelMateMinutes))
              : t('ply.duel.mate')
            ).replace('{name}', mm.duelMate)}
          </p>
        )}
        {error && <p className="notice notice--warning accept-band__error">{error}</p>}
      </div>
    </div>
  );
}
