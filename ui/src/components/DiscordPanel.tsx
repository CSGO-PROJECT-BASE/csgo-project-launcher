import { Button } from './Button';
import { Panel } from './Panel';
import { useDiscord } from '../discord';
import { useT } from '../i18n/i18n';
import type { BridgeStatus } from '../bridge/types';
import './DiscordPanel.css';

/**
 * Connect / disconnect Discord, in Settings.
 *
 * WHAT THE LINK BUYS. Two things, and the panel says both rather than asking
 * for a permission and leaving the player to guess why:
 *
 *   - Rich presence: what you are doing in the launcher shows on your Discord
 *     profile -- in a party, queueing, in a match, and on which map.
 *   - The community bot can set your server nickname from your in-game name,
 *     so the person you played against is findable in Discord afterwards.
 *
 * THE FLOW LEAVES THIS WINDOW, and that is deliberate: the authorise page
 * opens in the player's real browser, where they can see discord.com in an
 * address bar and a padlock beside it. An OAuth consent screen rendered inside
 * a chromeless launcher window is indistinguishable from a phishing page.
 *
 * Because the click that finishes it happens in another process, this side
 * polls while a connect is in flight -- see useDiscord for why that is the one
 * place in this app that polls.
 */
export function DiscordPanel({ status }: { status: BridgeStatus }) {
  const t = useT();
  const { discord, error, connecting, connect, unlink } = useDiscord(status);

  if (status !== 'ready') return null;

  const linked = discord?.linked === true;
  const name = discord?.discordUsername ?? '';

  return (
    <Panel
      id="settings-discord"
      title={t('discord.title')}
      subtitle={t('sys.discord.subtitle')}
    >
      <div className="discord">
        <span className={`discord__state discord__state--${linked ? 'on' : 'off'}`}>
          <span className="discord__dot" aria-hidden="true" />
          {linked ? (
            name ? (
              // One sentence, split only around the name so the name can be
              // bold wherever the language puts it.
              (() => {
                const [before, after = ''] = t('sys.discord.connectedAs').split('{name}');
                return (
                  <>
                    {before}
                    <strong className="discord__name">{name}</strong>
                    {after}
                  </>
                );
              })()
            ) : (
              t('sys.discord.connectedNoName')
            )
          ) : (
            t('discord.notConnected')
          )}
        </span>

        {linked ? (
          <Button variant="danger" onClick={unlink}>
            {t('discord.disconnect')}
          </Button>
        ) : (
          <Button variant="primary" disabled={connecting} onClick={connect}>
            {connecting ? t('discord.waiting') : t('discord.connect')}
          </Button>
        )}
      </div>

      {/* Said only while it is true. Somebody who has just been sent to their
          browser needs to know the launcher is still waiting for them, or they
          come back to a screen that looks like nothing happened. */}
      {connecting && (
        <p className="notice">{t('discord.browser')}</p>
      )}

      {/* "Could not check" is not "not connected". This distinction is the
          whole reason the hook keeps them apart -- see useDiscord. */}
      {error && <p className="notice notice--warning">{error}</p>}
      {!error && discord?.known === false && discord.reason && (
        <p className="notice">{discord.reason}</p>
      )}
    </Panel>
  );
}
