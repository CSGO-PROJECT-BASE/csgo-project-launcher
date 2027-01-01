import { useCallback, useEffect, useState } from 'react';

import { bridge } from '../bridge/bridge';
import { useBridgeEvent } from '../bridge/useBridge';
import type { BonusStatus } from '../bridge/types';
import { useCount, useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import './BonusBar.css';

/**
 * The bonus bar at the top of the Play page (4 Nov 2026): what the player is
 * about to get for playing, so it is never a surprise and always a reason to
 * press Find Match.
 *
 *   * first win of the day: ready, or done until tomorrow
 *   * the 7 day streak: one dot a day, today's lit once played
 *   * welcome back: 500 pounds on the next match, after a week away
 *   * the party bonus: an extra case for queueing with friends
 *
 * Read from the host (bonus/status). Read again every minute, and whenever
 * the inventory changes (a bonus arriving changes it). Hidden when the host
 * does not answer, so an older host simply shows no bar.
 */

const RECENT_KEYS: Record<string, MessageKey> = {
  first_win: 'bonus.recent.firstWin',
  streak: 'bonus.recent.streak',
  party: 'bonus.recent.party',
  welcome_back: 'bonus.recent.welcomeBack',
  come_and_play: 'bonus.recent.comeAndPlay',
};

// Shows how far today's and this week's bonus is.
export function BonusBar() {
  const t = useT();
  const count = useCount();
  const [status, setStatus] = useState<BonusStatus | null>(null);

  const read = useCallback(() => {
    bridge
      .invoke('bonus/status')
      .then(setStatus)
      .catch(() => setStatus(null));
  }, []);

  useEffect(() => {
    read();
    // Not while the page is hidden behind a game (10 Nov 2026 sweep).
    const timer = window.setInterval(() => {
      if (document.visibilityState !== 'hidden') read();
    }, 60_000);
    return () => window.clearInterval(timer);
  }, [read]);
  useBridgeEvent('inventory.changed', read);

  if (!status) return null;

  const target = Math.max(1, status.streakTarget || 7);
  // The dots: days already counted are lit. A streak finished today shows
  // full; one not played yet today shows today's dot as the next to light.
  const lit = status.streakDoneToday ? target : Math.min(target, status.streakDays);
  const left = Math.max(0, target - status.streakDays);
  const newest = status.recent.find((entry) => RECENT_KEYS[entry.kind] !== undefined);
  const newestKey = newest ? RECENT_KEYS[newest.kind] : undefined;

  return (
    <section className="bonusbar" aria-label={t('bonus.title')}>
      {status.welcomeBack && (
        <div className="bonusbar__item bonusbar__item--welcome">
          <span className="bonusbar__label">{t('bonus.welcome.title')}</span>
          <span className="bonusbar__value">
            {t('bonus.welcome.detail').replace('{money}', status.welcomeBackMoney)}
          </span>
        </div>
      )}

      <div className={`bonusbar__item${status.firstWinReady ? ' bonusbar__item--ready' : ''}`}>
        <span className="bonusbar__label">{t('bonus.firstWin.title')}</span>
        <span className="bonusbar__value">
          {status.firstWinReady ? t('bonus.firstWin.ready') : t('bonus.firstWin.done')}
        </span>
      </div>

      <div className={`bonusbar__item${status.streakDoneToday ? ' bonusbar__item--ready' : ''}`}>
        <span className="bonusbar__label">
          {t('bonus.streak.title').replace('{n}', String(status.streakDoneToday ? target : status.streakDays)).replace('{target}', String(target))}
        </span>
        <span className="bonusbar__dots" aria-hidden="true">
          {Array.from({ length: target }, (_, index) => (
            <span key={index} className={`bonusbar__dot${index < lit ? ' bonusbar__dot--on' : ''}`} />
          ))}
        </span>
        <span className="bonusbar__value">
          {/* 24 Dec 2026: each count in the form its language uses for that number ("1 cases" before). */}
          {status.streakDoneToday
            ? count('bonus.streak.done', status.streakCases).replace('{n}', String(status.streakCases))
            : `${status.streakPlayedToday
                ? count('bonus.streak.daysLeft', left).replace('{n}', String(left))
                : t('bonus.streak.keepGoing')} ${count('bonus.streak.reward', status.streakCases)
                .replace('{n}', String(status.streakCases))
                .replace('{day}', String(target))}`}
        </span>
      </div>

      {status.partyBonus && (
        <div className="bonusbar__item">
          <span className="bonusbar__label">{t('bonus.party.title')}</span>
          <span className="bonusbar__value">{t('bonus.party.detail')}</span>
        </div>
      )}

      {newest && newestKey && (
        <p className="bonusbar__recent">
          {t(newestKey)}
          {newest.detail ? `: ${newest.detail}` : ''}
        </p>
      )}
    </section>
  );
}
