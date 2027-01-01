import type { BridgeStatus } from '../bridge/types';
import { useDiscord } from '../discord';
import { useT } from '../i18n/i18n';

/**
 * A quiet line for players with no Discord linked (23 Dec 2026): a player
 * verified on our website may never have Discord. Almost everything works
 * without it; the few things that do not simply say so here. Shown only on a
 * clear "not linked": an unknown answer shows nothing.
 *
 *   league   League match times and team talk are in our Discord.
 *   reward   the daily posting reward is claimed in our Discord.
 */
export function NeedsDiscordNote({ status, what }: { status: BridgeStatus; what: 'league' | 'reward' }) {
  const t = useT();
  const { discord } = useDiscord(status);
  if (!discord || !discord.known || discord.linked) return null;
  return <p className="row__meta needs-discord">{t(what === 'league' ? 'nodiscord.league' : 'nodiscord.reward')}</p>;
}
