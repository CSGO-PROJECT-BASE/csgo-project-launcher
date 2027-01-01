import { useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import type { PresenceLabel } from '../bridge/types';

/**
 * A presence label styles itself where we recognise it and renders plainly
 * where we do not, so a state added natively shows its own words rather than
 * silently reading as Offline.
 *
 * Moved out of Friends.tsx: the profile page and the account rail need the
 * same badge, and the `.presence` rules were already shared through global.css.
 */
const PRESENCE_TONE: Record<string, string> = {
  Online: 'online',
  'In Match': 'busy',
  Queueing: 'busy',
  'In Party': 'busy',
  Away: 'away',
  Offline: 'offline',
};

/**
 * The catalog key for each state the launcher sends.
 *
 * The launcher's English string is the KEY into this table, not the text on
 * screen -- so a state added natively that this table has not learned about
 * still renders, as its own English words, exactly as it did before. That is
 * the same rule the tone table above follows and the reason both are lookups
 * with a fallback rather than exhaustive maps.
 */
export const PRESENCE_KEY: Record<string, MessageKey> = {
  Online: 'presence.online',
  'In Match': 'presence.inmatch',
  Queueing: 'presence.queueing',
  'In Party': 'presence.inparty',
  Away: 'presence.away',
  Offline: 'presence.offline',
};

export function Presence({ label }: { label: PresenceLabel }) {
  const t = useT();
  const key = PRESENCE_KEY[label];
  return (
    <span className={`presence presence--${PRESENCE_TONE[label] ?? 'offline'}`}>
      <span className="presence__dot" aria-hidden="true" />
      {key ? t(key) : label}
    </span>
  );
}
