import { useCallback, useEffect, useRef, useState } from 'react';

import { Button } from './Button';
import { useGameRunning } from './skinDatabase/useGameRunning';
import { bridge } from '../bridge/bridge';
import { useMatchmaking } from '../bridge/useBridge';
import type { BridgeStatus } from '../bridge/types';
import { useT } from '../i18n/i18n';
import { WEBSITE_PAGES } from '../websitePages';
import './ImportantMessagePopup.css';

/**
 * Important staff messages (27 Dec 2026, the lead's yes; the owner's rules).
 *
 * When staff mark a message important on the website's Messages page, the
 * Discord bot counts it, the host keeps the number and the launcher shows this
 * pop-up: at the start, and again while the launcher is open, until the
 * message is opened on the website (then the number goes back to 0).
 *
 * - Staff messages only, never news: only staff messages are counted.
 * - Never over a match being found, a match lobby or a running game: it waits
 *   and shows afterwards. The launcher also refuses to ask while the game runs.
 * - Off while the website's Messages page is off (messages_page_open), and on
 *   an older host (no important number).
 * - "Later" hides it for 30 minutes; it comes back while the message is unread.
 *
 * No message text passes through the launcher: the button opens the website.
 * The glow is on the one main button only.
 */

const ASK_EVERY_MS = 2 * 60 * 1000;
const LATER_MS = 30 * 60 * 1000;
const AFTER_OPEN_MS = 10 * 60 * 1000;

export function ImportantMessagePopup({ status }: { status: BridgeStatus }) {
  const t = useT();
  const [important, setImportant] = useState(0);
  const [hiddenUntil, setHiddenUntil] = useState(0);
  // Only a clear "the page is off" from the host stops the regular asking
  // (as MessagesButton); coming back to the window still asks.
  const [clearlyOff, setClearlyOff] = useState(false);
  const [, setTick] = useState(0);
  const gameRunning = useGameRunning();
  const { mm } = useMatchmaking(status);
  const lastAsked = useRef(0);

  const ask = useCallback((first: boolean) => {
    if (!first && document.visibilityState === 'hidden') return;
    if (!first && Date.now() - lastAsked.current < 60000) return;
    lastAsked.current = Date.now();
    bridge
      .invoke('messages/important')
      .then((answer) => {
        setClearlyOff(!answer.open);
        setImportant(answer.open ? answer.important : 0);
      })
      .catch(() => undefined);
  }, []);

  useEffect(() => {
    if (status !== 'ready') return undefined;
    ask(true);
    const timer = window.setInterval(() => {
      if (!clearlyOff) ask(false);
      setTick((n) => n + 1);
    }, ASK_EVERY_MS);
    const onFocus = () => ask(false);
    window.addEventListener('focus', onFocus);
    return () => {
      window.clearInterval(timer);
      window.removeEventListener('focus', onFocus);
    };
  }, [status, ask, clearlyOff]);

  // A hidden pop-up comes back on its own once its time is up.
  useEffect(() => {
    if (hiddenUntil <= Date.now()) return undefined;
    const timer = window.setTimeout(() => setTick((n) => n + 1), hiddenUntil - Date.now() + 50);
    return () => window.clearTimeout(timer);
  }, [hiddenUntil]);

  // Review round 1: not knowing yet (just after a start, or a failed read)
  // counts as busy, so it can never cover an Accept window.
  const busyWithAMatch = mm === null || !mm.known || mm.readyCheck || mm.lobbyLive;
  const show = important > 0 && !gameRunning && !busyWithAMatch && Date.now() >= hiddenUntil;
  if (!show) return null;

  const openMessages = () => {
    setHiddenUntil(Date.now() + AFTER_OPEN_MS);
    void bridge.invoke('shell/open-external', { url: WEBSITE_PAGES.messages }).catch(() => undefined);
  };

  return (
    <div className="important-msg" role="dialog" aria-modal="true" aria-labelledby="important-msg-title">
      <div className="important-msg__card">
        <svg className="important-msg__icon" viewBox="0 0 16 16" aria-hidden="true" fill="none" stroke="currentColor" strokeWidth="1.4">
          <rect x="1.5" y="3.5" width="13" height="9" rx="1.5" />
          <path d="M2 4.5l6 4.5 6-4.5" />
        </svg>
        <h2 id="important-msg-title" className="important-msg__title">
          {t('messages.important.title')}
        </h2>
        <p className="important-msg__body">
          {important > 1
            ? t('messages.important.bodyMany').split('{n}').join(String(important))
            : t('messages.important.body')}
        </p>
        <div className="important-msg__actions">
          <Button variant="primary" onClick={openMessages}>
            {t('messages.important.open')}
          </Button>
          <Button onClick={() => setHiddenUntil(Date.now() + LATER_MS)}>{t('messages.important.later')}</Button>
        </div>
      </div>
    </div>
  );
}
