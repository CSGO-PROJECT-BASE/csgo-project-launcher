import { Button } from './Button';
import { WindowControls } from './WindowControls';
import { BACKDROP_URL, SMALL_LOGO_URL } from '../assets';
import { useDiscord } from '../discord';
import { windowControls, dragRegion } from '../window';
import { useT } from '../i18n/i18n';
import type { BridgeStatus } from '../bridge/types';
import './UpdateGate.css';

/**
 * The forced Discord link, between Steam sign-in and the launcher.
 *
 * A player who signs in with Steam and has no Discord account on file is sent
 * here and cannot go past it until they link. The community's identity lives in
 * Discord -- the bot names people by their in-game persona, and matches are
 * organised there -- so an account with no Discord link is an account nobody in
 * the community can find or talk to.
 *
 * WHY IT ONLY BLOCKS ON A KNOWN "NO". The gate opens on `linked`, and it also
 * opens whenever the link state is UNKNOWN: the backend is down, this launcher
 * has no community configured, there is no Steam id yet. Blocking on those
 * would mean a backend outage locks every player out of a launcher that
 * otherwise works offline -- turning a degraded service into a total one. The
 * only state that stops somebody is the backend positively answering "this
 * Steam account is not linked".
 *
 * Sign out is offered because it is the honest way out. Somebody who does not
 * want to link should be able to leave without killing the process from the
 * taskbar, and the door they came in through is the one to send them back to.
 *
 * The furniture is the update gate's, deliberately -- same backdrop, same card,
 * same caption buttons. This is the same moment in startup and should not look
 * like a different application.
 */
export function DiscordGate({
  status,
  onSignOut,
  checking = false,
  onLater,
}: {
  status: BridgeStatus;
  onSignOut: () => void;
  /**
   * 22 Dec 2026: this account verified on our website, not Discord (blocked
   * in Russia), so linking is not required. The card says "Link Discord later
   * if you can" and this button lets them in. Shown once; Settings keeps the
   * Connect Discord button.
   */
  onLater?: () => void;
  /**
   * The few seconds after sign-in while the launcher asks whether this account
   * is linked. Same card, a loader instead of the button, so a linked player
   * sees a brief "checking" and an unlinked one sees the card fill in rather
   * than the Play screen flashing up first.
   */
  checking?: boolean;
}) {
  const t = useT();
  const { discord, error, connecting, connect } = useDiscord(status);

  if (checking) {
    return (
      <div className="gate" {...dragRegion()}>
        <img
          className="gate__backdrop"
          src={BACKDROP_URL}
          alt=""
          aria-hidden="true"
          draggable={false}
        />
        <div className="gate__caption">
          <WindowControls />
        </div>
        <div className="gate__panel" role="status" aria-live="polite">
          <img
            className="gate__mark"
            src={SMALL_LOGO_URL}
            alt=""
            aria-hidden="true"
            draggable={false}
          />
          <span className="gate__loader" aria-hidden="true">
            <svg viewBox="0 0 44 44">
              <circle className="gate__loader-track" cx="22" cy="22" r="19" />
              <circle className="gate__loader-arc" cx="22" cy="22" r="19" />
            </svg>
          </span>
          <p className="gate__title">{t('discord.gate.checking')}</p>
        </div>
      </div>
    );
  }

  return (
    <div className="gate" {...dragRegion()}>
      <img
        className="gate__backdrop"
        src={BACKDROP_URL}
        alt=""
        aria-hidden="true"
        draggable={false}
      />
      <div className="gate__caption">
        <WindowControls />
      </div>

      <div className="gate__panel">
        <img
          className="gate__mark"
          src={SMALL_LOGO_URL}
          alt=""
          aria-hidden="true"
          draggable={false}
        />

        <p className="gate__title">{onLater ? t('discord.optional.title') : t('discord.gate.title')}</p>
        <p className="gate__detail">{onLater ? t('discord.optional.body') : t('discord.gate.required')}</p>
        {!onLater && <p className="gate__detail">{t('discord.gate.detail')}</p>}

        {connecting ? (
          <p className="notice">{t('discord.browser')}</p>
        ) : (
          error && <p className="notice notice--warning">{error}</p>
        )}

        <Button
          variant="primary"
          className="gate__action"
          disabled={connecting || discord === null}
          onClick={connect}
        >
          {connecting ? t('discord.waiting') : t('discord.connect')}
        </Button>

        {onLater && (
          <Button className="gate__action" onClick={onLater}>
            {t('discord.optional.later')}
          </Button>
        )}

        {/* The way out. Not a way past: signing out returns to the sign-in
            screen, it does not enter the launcher. */}
        <button type="button" className="gate__secondary" onClick={onSignOut}>
          {t('discord.gate.signout')}
        </button>

        <button
          type="button"
          className="gate__secondary"
          onClick={() => windowControls.close()}
        >
          {t('discord.gate.close')}
        </button>
      </div>
    </div>
  );
}
