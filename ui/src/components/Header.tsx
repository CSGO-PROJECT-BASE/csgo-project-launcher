// The top bar: page name, wallet, bell, account.

import { SMALL_LOGO_URL, assetUrl } from '../assets';
import { dragRegion } from '../window';
import { MessagesButton } from './MessagesButton';
import { Notifications } from './Notifications';
import { ProfileMenu } from './ProfileMenu';
import { Select } from './Select';
import { WindowControls } from './WindowControls';
import { usePlayerSummary, useCurrencies } from '../bridge/useBridge';
import { useI18n } from '../i18n/i18n';
import type { NotificationsState } from '../notifications';
import type { MessageKey } from '../i18n/catalog';
import type { BridgeStatus } from '../bridge/types';
import './Header.css';
import { BalanceAmount } from './BalanceAmount';

interface HeaderProps {
  section: MessageKey;
  leaf?: MessageKey;
  profileLeaf?: { name: string | null; inventory: boolean };
  status: BridgeStatus;
  /**
   * Owned by App.tsx and passed down rather than created here, so the unread
   * set survives navigation. See notifications.ts.
   */
  notifications: NotificationsState;
  onLogout?: (() => void) | undefined;
}

/**
 * Brand lockup plus breadcrumb. The wordmark is two lines set solid in the
 * display face, both at their natural tracking — see Header.css for why PROJECT
 * is no longer stretched to CS:GO's width, and for how the mark's size is
 * derived from the wordmark's ink height rather than guessed.
 *
 * This strip is also the window's title bar. There is no native one, and
 * `-webkit-app-region: drag` is an Electron extension WebView2 does not
 * implement, so the drag is a real native call (see window.ts).
 *
 * There is deliberately no double-click handler. The first pointerdown hands
 * the mouse to a modal native move loop, so the page never receives a second
 * click -- the native side decides drag-vs-maximise from the timing of the two
 * window/drag messages instead.
 */
export function Header({ section, leaf, profileLeaf, status, notifications, onLogout }: HeaderProps) {
  const { player } = usePlayerSummary(status);
  // The launcher's OWN currency list -- the same one inventory/currencies
  // feeds the backpack grid -- rather than a second list written here. A
  // currency the launcher holds no rate for cannot be offered, and this is the
  // only place that knows which those are.
  const currencies = useCurrencies(status);
  const { storedCurrency, currency, setCurrency, t } = useI18n();
  const leafText = profileLeaf
    ? (profileLeaf.name ?? t('nav.you')) + (profileLeaf.inventory ? ` \u00b7 ${t('nav.inventory')}` : '')
    : leaf
      ? t(leaf)
      : '';

  return (
    <header className="header" {...dragRegion()}>
      <div className="brand">
        <img
          className="brand__mark"
          src={SMALL_LOGO_URL}
          alt=""
          aria-hidden="true"
          draggable={false}
        />
        <div className="brand__wordmark">
          <span className="brand__line brand__line--top">CS:GO</span>
          <span className="brand__line brand__line--bottom">PROJECT</span>
        </div>
      </div>

      {/* Breadcrumb and account share the middle column. The header grid is
          three columns -- brand, middle, window controls -- and adding a
          fourth child would have made an implicit row rather than a column. */}
      <div className="header__middle">
        {/* The page's one heading (R2): every page had no h1 at all. */}
        <h1 className="breadcrumb">
          <span className="breadcrumb__section">{t(section)}</span>
          {leafText && (
            <>
              <span className="breadcrumb__sep" aria-hidden="true">/</span>
              <span className="overline breadcrumb__leaf">{leafText}</span>
            </>
          )}
        </h1>

        {/* The account strip: the classic shell's credits pill and profile
            chip (draw_credits_pill / draw_profile_chip), plus the notification
            bell.

            All three are things a player GLANCES at rather than navigates to,
            which is why they are here and not in the sidebar -- and why the
            bell is here too. Everything the Account card used to own now hangs
            off the chip; see ProfileMenu.tsx. */}
        {player?.signedIn === true && (
          <div className="header__account">
            <span className="pill" title={t('header.wallet')}>
              <img
                className="pill__icon"
                src={assetUrl('icon_wallet.png')}
                alt=""
                aria-hidden="true"
                draggable={false}
              />
              {/* The launcher's own formatted string, already in the
                  player's currency. No unit label beside it: the string
                  carries its own symbol, and "£20.00 CR" is nonsense. */}
              {/* Counts to a new amount and flashes green or red (15 Nov 2026). */}
              <BalanceAmount text={player.wallet ?? '--'} />

              {/* The currency, WHERE THE MONEY IS.
                  
                  It used to live in two places that did not agree: a Settings
                  panel nobody opens twice, and a dropdown on the backpack grid
                  that changed that one page and nothing else. So a player
                  looking at a wallet in the wrong currency had to guess which
                  of the two to go and find.

                  One control now, attached to the balance it renames, writing
                  the one stored setting. Changing it emits settings.changed
                  and every page holding a formatted amount re-reads. */}
              <Select
                variant="quiet"
                align="end"
                className="pill__currency"
                value={storedCurrency}
                aria-label={t('header.currency')}
                title={t('header.showingIn').replace('{currency}', currency)}
                onChange={setCurrency}
                options={[
                  // Empty IS "follow my system" -- a real state, not a synonym
                  // for USD, and the one that keeps following if the machine's
                  // region changes. See LocalePanel.
                  { value: '', label: t('header.auto'), hint: currency },
                  ...(currencies.length > 0
                    ? currencies
                    : [{ code: currency, name: currency, symbol: '' }]
                  ).map((option) => ({
                    value: option.code,
                    label: option.code,
                    hint: option.name !== option.code ? option.name : undefined,
                  })),
                ]}
              />
            </span>
            {/* The website's Messages page (23 Dec 2026), Discord or not. */}
            <MessagesButton status={status} />
            <Notifications state={notifications} />
            <ProfileMenu player={player} onLogout={onLogout} />
          </div>
        )}
      </div>

      <WindowControls />
    </header>
  );
}
