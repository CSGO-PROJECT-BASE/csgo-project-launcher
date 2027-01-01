// "Are you sure you want to leave?" with the rating it costs.

import { useEffect } from 'react';
import { createPortal } from 'react-dom';

import { Button } from './Button';
import { useT } from '../i18n/i18n';
import './LeaveMatchDialog.css';

interface LeaveMatchDialogProps {
  /**
   * Rating the host says leaving costs right now (breaking up a full ten
   * player lobby). 0: leaving costs none, so the window only asks.
   */
  rating: number;
  /** Everyone in the match: 10 in competitive, 4 in Wingman. */
  players: number;
  busy: boolean;
  onStay: () => void;
  onLeave: () => void;
}

/**
 * The "are you sure you want to leave?" window on the lobby's LEAVE MATCH
 * button (6 Dec 2026). When leaving breaks up a full match (ten players in
 * competitive, four in Wingman), it
 * says the match is cancelled for everyone and how much rating is lost. Stay
 * is the button that has the focus, so a stray Enter does not leave.
 */
export function LeaveMatchDialog({ rating, players, busy, onStay, onLeave }: LeaveMatchDialogProps) {
  const t = useT();

  // Escape keeps you in the match, like closing any other window.
  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === 'Escape') onStay();
    };
    document.addEventListener('keydown', onKeyDown);
    return () => document.removeEventListener('keydown', onKeyDown);
  }, [onStay]);

  const costly = rating > 0;

  return createPortal(
    <div
      className="leave-match-modal"
      role="alertdialog"
      aria-modal="true"
      aria-labelledby="leave-match-title"
      aria-describedby="leave-match-body"
      onClick={(event) => {
        if (event.target === event.currentTarget) onStay();
      }}
    >
      <div className="leave-match-modal__card">
        <h2 id="leave-match-title" className="leave-match__title">
          {t('leaveMatch.title')}
        </h2>
        <div id="leave-match-body">
          {costly ? (
            <>
              <p className="leave-match__body">{t('leaveMatch.body').replace('{n}', String(players))}</p>
              <p className="leave-match__cost">
                <span className="leave-match__number">-{rating}</span>
                <span className="leave-match__cost-text">
                  {t('leaveMatch.rating').replace('{n}', String(rating))}
                </span>
              </p>
            </>
          ) : (
            <p className="leave-match__body">{t('leaveMatch.plain')}</p>
          )}
        </div>
        <div className="leave-match__actions">
          <Button variant="primary" onClick={onStay} autoFocus>
            {t('leaveMatch.stay')}
          </Button>
          <Button variant="danger" disabled={busy} onClick={onLeave}>
            {t('leaveMatch.leave')}
          </Button>
        </div>
      </div>
    </div>,
    document.body,
  );
}
