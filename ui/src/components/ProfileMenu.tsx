import { useCallback, useEffect, useRef, useState } from 'react';

import { Avatar } from './Avatar';
import { Presence } from './Presence';
import { bridge } from '../bridge/bridge';
import { useProfileNav } from '../pages/profileNav';
import { useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import type { PlayerSummary, PresenceLabel } from '../bridge/types';
import './ProfileMenu.css';

/**
 * The account chip, and the menu behind it.
 *
 * The chip used to open the player's profile on click, and everything else you
 * could do with your account lived in the Account card in the right rail. That
 * card is gone -- the rail shows News now -- so its two real functions moved
 * here, which is where a desktop app keeps them anyway: click your own name,
 * get the things that are about you.
 *
 * Three items, and they are exactly what the Account card and the sidebar
 * owned between them:
 *
 *   - Your profile      (was the chip's click, and the card's name button)
 *   - The status picker (was the card's only unique control)
 *   - Sign out          (was, and still is, also in the sidebar -- see below)
 *
 * Sign-out is deliberately in BOTH places. The sidebar's button is the one a
 * returning player already knows; this one is the one a player looking for
 * account things will find. Duplicating a destructive action is normally a
 * mistake, but the alternative here was removing the sidebar button that has
 * always been there, and the two call the identical handler.
 *
 * PRESENCE. Only the three a player may CHOOSE. "In Match", "Queueing" and
 * "In Party" are things the launcher OBSERVES -- they show in the label above
 * the picker, and they are not offered in it, because announcing you are in a
 * match you are not in is not a status, it is a lie the UI helped tell.
 */

const SETTABLE: readonly { id: 'online' | 'away' | 'offline'; label: MessageKey }[] = [
  { id: 'online', label: 'presence.online' },
  { id: 'away', label: 'presence.away' },
  { id: 'offline', label: 'presence.offline' },
];

interface ProfileMenuProps {
  player: PlayerSummary;
  onLogout?: (() => void) | undefined;
}

// The menu under your name.
export function ProfileMenu({ player, onLogout }: ProfileMenuProps) {
  const t = useT();
  const [open, setOpen] = useState(false);
  const [busy, setBusy] = useState(false);
  const root = useRef<HTMLDivElement>(null);
  const { openProfile } = useProfileNav();

  const presence: PresenceLabel = player.presence ?? 'Offline';

  const setPresence = useCallback((next: 'online' | 'away' | 'offline') => {
    setBusy(true);
    setOpen(false);
    bridge
      .invoke('presence/set', { presence: next })
      .catch((error: unknown) => {
        console.warn('[presence] failed:', error);
      })
      .finally(() => setBusy(false));
    // Nothing is written to local state. presence/set emits
    // client.status-changed and usePlayerSummary re-reads on it, so the label
    // below updates from the launcher's answer rather than from an optimistic
    // guess that could disagree with it.
  }, []);

  useEffect(() => {
    if (!open) return;
    const onPointerDown = (event: PointerEvent) => {
      if (!root.current?.contains(event.target as Node)) setOpen(false);
    };
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === 'Escape') setOpen(false);
    };
    // Capture phase: the header's pointerdown starts a native window drag, and
    // a bubbling listener would never run -- the modal move loop takes the
    // mouse before the event finishes propagating.
    document.addEventListener('pointerdown', onPointerDown, true);
    document.addEventListener('keydown', onKeyDown);
    return () => {
      document.removeEventListener('pointerdown', onPointerDown, true);
      document.removeEventListener('keydown', onKeyDown);
    };
  }, [open]);

  return (
    <div className="pmenu" ref={root}>
      <button
        type="button"
        className="chip"
        title={t('nav.yourAccount')}
        aria-expanded={open}
        onClick={() => setOpen((value) => !value)}
      >
        <Avatar steamId={player.steamId ?? ''} persona={player.personaName ?? ''} size="sm" />
        <span className="chip__name">{player.personaName}</span>
        {/* The dot doubles as the status readout, so the chip says what the
            Account card's "Status" row used to without spending a row on it. */}
        <span
          className={`pmenu__dot pmenu__dot--${presence.toLowerCase().replace(/\s/g, '')}`}
          aria-hidden="true"
        />
      </button>

      {open && (
        <div className="pmenu__panel" role="menu">
          <div className="pmenu__head">
            <span className="pmenu__persona">{player.personaName}</span>
            <Presence label={presence} />
          </div>

          <button
            type="button"
            role="menuitem"
            className="pmenu__item"
            onClick={() => {
              setOpen(false);
              // Blank id means "me", which is what profile/view takes -- so
              // this and clicking a stranger's name are one navigation with a
              // different argument.
              openProfile('', player.personaName ?? '');
            }}
          >
            {/* Ordinary case (8 Oct 2026): in capitals it looked like the
                "Status" heading under it rather than something to press. */}
            {t('profile.myProfile')}
          </button>

          <div className="pmenu__section">
            <span className="overline">{t('presence.status')}</span>
            <div className="pmenu__statuses">
              {SETTABLE.map((option) => (
                <button
                  key={option.id}
                  type="button"
                  role="menuitemradio"
                  aria-checked={presence.toLowerCase() === option.id}
                  className={`pmenu__status${
                    presence.toLowerCase() === option.id ? ' pmenu__status--on' : ''
                  }`}
                  disabled={busy}
                  onClick={() => setPresence(option.id)}
                >
                  <span className={`pmenu__dot pmenu__dot--${option.id}`} aria-hidden="true" />
                  {t(option.label)}
                </button>
              ))}
            </div>
          </div>

          <button
            type="button"
            role="menuitem"
            className="pmenu__item pmenu__item--danger"
            disabled={!onLogout}
            onClick={() => {
              setOpen(false);
              onLogout?.();
            }}
          >
            {t('common.signout')}
          </button>
        </div>
      )}
    </div>
  );
}
