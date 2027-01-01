import { useEffect, useRef, useState } from 'react';

import { Button } from './Button';
import { Avatar } from './Avatar';
import { assetUrl } from '../assets';
import { useProfileNav } from '../pages/profileNav';
import { useTradeNav } from '../pages/tradeNav';
import { useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import type { Notification, NotificationsState } from '../notifications';
import './Notifications.css';

/**
 * The bell, its unread badge, and the panel behind it.
 *
 * IN THE HEADER, not the sidebar. The sidebar is a list of destinations you
 * navigate TO and stay on; notifications are something you glance at and
 * dismiss without leaving the page you are on. It also sits beside the credits
 * pill and the profile chip, which are the other two things in this launcher
 * that are about you rather than about where you are -- so the three of them
 * read as one account strip.
 *
 * The panel is a popover rather than a page for the same reason: accepting a
 * party invite while you are looking at your inventory should not take you off
 * your inventory.
 *
 * The state is NOT owned here. It is created once at the top of App.tsx and
 * passed in, so the unread set survives navigation. See notifications.ts.
 */

const KIND_LABEL: Record<Notification['kind'], MessageKey> = {
  'friend-request': 'notif.kind.friend',
  'party-invite': 'notif.kind.party',
  'trade-offer': 'notif.kind.trade',
  'team-invite': 'notif.kind.team',
  'team-request': 'notif.kind.team',
  'rating-adjusted': 'notif.kind.rating',
};

/** The headline each kind gets, as a catalog key. */
const KIND_TITLE: Record<Notification['kind'], MessageKey> = {
  'friend-request': 'notif.friendRequest',
  'party-invite': 'notif.partyInvite',
  'trade-offer': 'notif.tradeOffer',
  'team-invite': 'notif.teamInvite',
  'team-request': 'notif.teamRequest',
  'rating-adjusted': 'notif.ratingAdjusted',
};

/** The verb each kind's positive action deserves. "Accept" for both would be
 *  accurate and characterless; these are the words the owning pages use.
 *
 *  A TRADE IS NOT IN HERE, deliberately -- see the actions block below. */
const ACCEPT_LABEL: Record<'friend-request' | 'party-invite' | 'team-invite' | 'team-request', MessageKey> = {
  'friend-request': 'common.accept',
  'party-invite': 'common.join',
  // A team invite is joined, a join request is accepted -- the same verbs
  // the Team page uses for the same two rows.
  'team-invite': 'common.join',
  'team-request': 'common.accept',
};

/** A row's sentence in the current language, with its {placeholders} filled. */
function detailText(item: Notification, t: (key: MessageKey) => string): string {
  let text = t(item.detailKey);
  for (const [name, value] of Object.entries(item.detailParams)) {
    text = text.replace(`{${name}}`, value);
  }
  return text;
}

// The bell and its list.
export function Notifications({ state }: { state: NotificationsState }) {
  const { items, unread, markAllSeen, act, busy } = state;
  const t = useT();
  const [open, setOpen] = useState(false);
  const root = useRef<HTMLDivElement>(null);
  const { openProfile } = useProfileNav();
  const { openTrade } = useTradeNav();

  // Opening IS reading. Marking on close instead would leave the badge lit
  // behind an open panel the player is looking at.
  useEffect(() => {
    if (open) markAllSeen();
  }, [open, markAllSeen]);

  // Click-away and Escape. Both, because a popover that only closes on one of
  // them is a popover that gets stranded.
  useEffect(() => {
    if (!open) return;
    const onPointerDown = (event: PointerEvent) => {
      if (!root.current?.contains(event.target as Node)) setOpen(false);
    };
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === 'Escape') setOpen(false);
    };
    // Capture phase: the header's own pointerdown handler starts a native
    // window drag, and a bubbling listener would never run because the modal
    // move loop takes the mouse away first.
    document.addEventListener('pointerdown', onPointerDown, true);
    document.addEventListener('keydown', onKeyDown);
    return () => {
      document.removeEventListener('pointerdown', onPointerDown, true);
      document.removeEventListener('keydown', onKeyDown);
    };
  }, [open]);

  return (
    <div className="notif" ref={root}>
      <button
        type="button"
        className={`notif__bell${unread > 0 ? ' notif__bell--lit' : ''}`}
        aria-label={
          unread > 0 ? t('sys.notif.unread').replace('{n}', String(unread)) : t('notif.title')
        }
        aria-expanded={open}
        onClick={() => setOpen((value) => !value)}
      >
        <img
          className="notif__icon"
          src={assetUrl('icon_notifications.png')}
          alt=""
          aria-hidden="true"
          draggable={false}
        />
        {/* Capped at 9+. The exact number stops being information past a
            handful, and a three-digit badge changes the header's geometry. */}
        {unread > 0 && (
          <span className="notif__badge" aria-hidden="true">
            {unread > 9 ? '9+' : unread}
          </span>
        )}
      </button>

      {open && (
        <div className="notif__panel" role="dialog" aria-label={t('notif.title')}>
          <div className="notif__head">
            <span className="overline">{t('notif.title')}</span>
            <span className="notif__count">{items.length}</span>
          </div>

          {items.length === 0 ? (
            <div className="empty-state notif__empty">
              <p className="overline empty-state__title">{t('notif.empty.title')}</p>
              <p className="empty-state__detail">{t('notif.empty.detail')}</p>
            </div>
          ) : (
            <ul className="notif__list">
              {items.map((item) => (
                <li className="notif__item" key={item.id}>
                  <Avatar steamId={item.steamId} persona={item.from} size="sm" />
                  <div className="notif__text">
                    <span className="notif__title">
                      <span className={`notif__kind notif__kind--${item.kind}`}>
                        {t(KIND_LABEL[item.kind])}
                      </span>
                      {t(KIND_TITLE[item.kind])}
                    </span>
                    <span className="notif__detail">{detailText(item, t)}</span>
                  </div>
                  {/* A TRADE GETS ONE BUTTON.
                      
                      Accept and Decline sat here for all three kinds, and on a
                      trade they were both wrong. The panel is 380px wide; two
                      wide buttons plus View wrapped onto a second line that
                      covered the row's own detail text -- so the thing being
                      accepted ("Vex offers 3 items for 1 of yours") was hidden
                      by the button accepting it. Worse than untidy: Accept on
                      a trade moves real items and real money, and it was the
                      one action here whose consequences the player could not
                      see at the moment of clicking.
                      
                      So a trade offers only View, which opens the offer on the
                      Trades page with both inventories drawn out and the
                      wallet line spelled out. Accept lives there, next to what
                      it does. A friend request and a party invite keep their
                      pair: each is one fact, fully stated in the row above the
                      buttons, and neither costs anything to undo. */}
                  <div className="notif__actions">
                    {item.kind === 'rating-adjusted' ? null : item.kind === 'trade-offer' ? (
                      <Button
                        variant="primary"
                        onClick={() => {
                          setOpen(false);
                          openTrade(item.id.slice('trade:'.length));
                        }}
                      >
                        {t('common.view')}
                      </Button>
                    ) : (
                      <>
                        <Button
                          variant="primary"
                          disabled={busy.has(item.id)}
                          onClick={() => void act(item, 'accept')}
                        >
                          {t(ACCEPT_LABEL[item.kind])}
                        </Button>
                        <Button
                          variant="danger"
                          disabled={busy.has(item.id)}
                          onClick={() => void act(item, 'decline')}
                        >
                          {t('common.decline')}
                        </Button>
                        {/* Only where there is somebody to look at. A party
                            invite records a name but not always an id, and a
                            View button that opens nobody is worse than no
                            button. */}
                        {item.steamId !== '' && (
                          <Button
                            onClick={() => {
                              setOpen(false);
                              openProfile(item.steamId, item.from);
                            }}
                          >
                            {t('common.view')}
                          </Button>
                        )}
                      </>
                    )}
                  </div>
                </li>
              ))}
            </ul>
          )}
        </div>
      )}
    </div>
  );
}
