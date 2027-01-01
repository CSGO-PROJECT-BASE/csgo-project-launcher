import { useCallback, useEffect, useRef, useState } from 'react';

import { bridge } from '../bridge/bridge';
import type { BridgeStatus } from '../bridge/types';
import { useT } from '../i18n/i18n';
import { WEBSITE_PAGES } from '../websitePages';
import './Notifications.css';

/**
 * The website's Messages page (23 Dec 2026): tickets, staff questions and
 * notices for every player, with or without Discord. The website keeps the
 * messages; this button only opens the page in the browser and shows how many
 * posts are unread, a number the bot gives the host. No message text ever
 * passes through the launcher.
 *
 * Shown only once the host says the page is live (messages_page_open=1 in
 * its database settings); an older host, or no answer, keeps it hidden.
 *
 * An older host that cannot say keeps it hidden.
 */
export function MessagesButton({ status }: { status: BridgeStatus }) {
  const t = useT();
  const [unread, setUnread] = useState(0);
  // Hidden until the host says the website's page is live (messages_page_open).
  const [open, setOpen] = useState(false);
  // Only a clear "the page is off" from the host stops the asking for this
  // run (review round 3). A failed ask (not connected yet, a game running)
  // is asked again later.
  const [clearlyOff, setClearlyOff] = useState(false);

  // Asked once at the start. Then, until the host clearly says off: every five
  // minutes and on coming back to the window (at most once a minute), never
  // while the launcher's window is hidden. The launcher refuses while a game
  // runs, and the last number stays.
  const lastAsked = useRef(0);
  const ask = useCallback((first: boolean) => {
    if (!first && document.visibilityState === 'hidden') return;
    if (!first && Date.now() - lastAsked.current < 60000) return;
    lastAsked.current = Date.now();
    bridge
      .invoke('messages/unread')
      .then((answer) => {
        setOpen(answer.open);
        setClearlyOff(!answer.open);
        setUnread(answer.open ? answer.unread : 0);
      })
      .catch(() => undefined);
  }, []);

  useEffect(() => {
    if (status !== 'ready') return;
    ask(true);
  }, [status, ask]);

  useEffect(() => {
    if (status !== 'ready' || clearlyOff) return;
    const timer = window.setInterval(() => ask(false), 300000);
    const onFocus = () => ask(false);
    window.addEventListener('focus', onFocus);
    return () => {
      window.clearInterval(timer);
      window.removeEventListener('focus', onFocus);
    };
  }, [status, clearlyOff, ask]);

  const openPage = () => {
    void bridge.invoke('shell/open-external', { url: WEBSITE_PAGES.messages }).catch(() => undefined);
  };

  if (!open) return null;
  return (
    <div className="notif">
      <button
        type="button"
        className={`notif__bell${unread > 0 ? ' notif__bell--lit' : ''}`}
        title={t('messages.button')}
        aria-label={unread > 0 ? t('messages.unread').split('{n}').join(String(unread)) : t('messages.button')}
        onClick={openPage}
      >
        <svg className="notif__icon" viewBox="0 0 16 16" aria-hidden="true" fill="none" stroke="currentColor" strokeWidth="1.4">
          <rect x="1.5" y="3.5" width="13" height="9" rx="1.5" />
          <path d="M2 4.5l6 4.5 6-4.5" />
        </svg>
        {unread > 0 && (
          <span className="notif__badge" aria-hidden="true">
            {unread > 9 ? '9+' : unread}
          </span>
        )}
      </button>
    </div>
  );
}

/**
 * Whether the website's Messages page is open (the host's messages_page_open),
 * asked once. For the other places that point players there, such as the crash
 * ticket's "Ask on our website instead": hidden until the page is live.
 */
export function useMessagesPageOpen(when: boolean): boolean {
  const [open, setOpen] = useState(false);
  // Asked when it is needed (review of 23 Dec 2026): after a crash the host
  // may not be connected yet as the window opens.
  useEffect(() => {
    if (!when) return;
    let live = true;
    bridge
      .invoke('messages/unread')
      .then((answer) => {
        if (live) setOpen(answer.open);
      })
      .catch(() => undefined);
    return () => {
      live = false;
    };
  }, [when]);
  return open;
}
