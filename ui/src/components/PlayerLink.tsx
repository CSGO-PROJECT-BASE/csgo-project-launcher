// A player's name that opens their profile.

import { useProfileNav } from '../pages/profileNav';
import { useT } from '../i18n/i18n';
import { flairNameClass, useFlair } from '../flair';

interface PlayerLinkProps {
  steamId: string;
  persona?: string;
  /** Extra classes, so a link can still be a `.row__name` or a table cell. */
  className?: string;
}

/**
 * A player's name, as the way to their profile.
 *
 * The classic client makes the same thing clickable in every list it draws --
 * friends rows, party members, ladder entries, the friends ON a profile all
 * push a "profile-open-steam-<id>" button. This is that, once, so a name is
 * reachable wherever a name appears rather than wherever somebody remembered
 * to add a handler.
 *
 * A player with no Steam id renders as plain text: there is no profile to open
 * and a control that does nothing is worse than no control.
 *
 * 5 Oct 2026: the name is coloured by who the player is -- staff green,
 * Supporter+ gold, Supporter blue (see flair.ts) -- so that is true everywhere
 * a name is a link, not page by page.
 */
export function PlayerLink({ steamId, persona, className }: PlayerLinkProps) {
  const t = useT();
  const { openProfile } = useProfileNav();
  const label = persona?.trim() || steamId;
  const flairClass = flairNameClass(useFlair(steamId));
  const classes = ['player-link', className, flairClass].filter(Boolean).join(' ');

  if (!steamId) {
    return <span className={className}>{label}</span>;
  }
  return (
    <button
      type="button"
      className={classes}
      title={t('soc.openProfile').replace('{name}', label)}
      onClick={() => openProfile(steamId, persona)}
    >
      {label}
    </button>
  );
}
