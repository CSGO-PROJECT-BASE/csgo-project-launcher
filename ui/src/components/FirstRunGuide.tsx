import { useEffect, useState } from 'react';
import { Button } from './Button';
import { useEloProfile } from '../bridge/useBridge';
import type { BridgeStatus } from '../bridge/types';
import type { PageId } from './Sidebar';
import type { MessageKey } from '../i18n/catalog';
import { useT } from '../i18n/i18n';
import './FirstRunGuide.css';

/**
 * Four short screens for a brand new player: name, inventory, Play, first drop.
 *
 * Shown once, and only to an account that has not played a match yet (the Elo
 * profile says no placement matches played). Anyone who has played, or who
 * pressed Skip or finished it, never sees it again on this PC. Remembering
 * that is a convenience: if the browser storage is unavailable the worst case
 * is that the guide shows again, never that the launcher breaks.
 */
const STORAGE_KEY = 'cs.firstRunDone';

const STEPS: { title: MessageKey; body: MessageKey; page: PageId | null }[] = [
  { title: 'guide.title1', body: 'guide.body1', page: 'profile' },
  { title: 'guide.title2', body: 'guide.body2', page: 'inventory' },
  { title: 'guide.title3', body: 'guide.body3', page: 'play' },
  { title: 'guide.title4', body: 'guide.body4', page: null },
];

function alreadyDone(): boolean {
  try {
    return window.localStorage.getItem(STORAGE_KEY) === '1';
  } catch {
    return false;
  }
}

function markDone(): void {
  try {
    window.localStorage.setItem(STORAGE_KEY, '1');
  } catch {
    // See the note above: showing it again is the only consequence.
  }
}

export function FirstRunGuide({
  status,
  onNavigate,
}: {
  status: BridgeStatus;
  onNavigate: (page: PageId) => void;
}) {
  const t = useT();
  const { elo } = useEloProfile(status);
  const [step, setStep] = useState(0);
  const [closed, setClosed] = useState(alreadyDone);

  // A player with a match behind them is not new: remember that and stay away.
  const played = elo?.known === true && ((elo.placementsPlayed ?? 0) > 0 || elo.ratingVisible === true);
  useEffect(() => {
    if (played && !closed) {
      markDone();
      setClosed(true);
    }
  }, [played, closed]);

  if (closed || elo === null || !elo.known || played) {
    return null;
  }

  const finish = () => {
    markDone();
    setClosed(true);
  };
  const current = STEPS[Math.min(step, STEPS.length - 1)] ?? STEPS[0]!;
  const last = step === STEPS.length - 1;

  return (
    <div className="guide-overlay" role="dialog" aria-modal="true" aria-labelledby="guide-title">
      <div className="guide-card">
        <p className="overline guide-card__eyebrow">
          {t('guide.welcome')} · {step + 1} / {STEPS.length}
        </p>
        <h2 id="guide-title" className="guide-card__title">
          {t(current.title)}
        </h2>
        <p className="guide-card__body">{t(current.body)}</p>
        <div className="guide-card__dots" aria-hidden="true">
          {STEPS.map((_, index) => (
            <span key={index} className={`guide-card__dot${index === step ? ' guide-card__dot--on' : ''}`} />
          ))}
        </div>
        <div className="guide-card__actions">
          {!last && <Button onClick={finish}>{t('guide.skip')}</Button>}
          <Button
            variant="primary"
            onClick={() => {
              if (last) {
                finish();
                onNavigate('play');
                return;
              }
              if (current.page !== null) {
                onNavigate(current.page);
              }
              setStep(step + 1);
            }}
          >
            {last ? t('guide.done') : t('guide.next')}
          </Button>
        </div>
      </div>
    </div>
  );
}
