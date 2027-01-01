import { createContext, useContext } from 'react';

/**
 * Opening somebody's profile, from anywhere.
 *
 * A context rather than a prop, because "click a player, see their profile" is
 * a property of the whole client: a friend row, a party member, a ladder
 * entry, a trade counterparty and a name inside another profile all do it, and
 * threading one callback through five layers of unrelated components would
 * make every one of them care about navigation.
 *
 * `persona` is optional and is only used to label the page while the snapshot
 * loads. The launcher resolves the real name; this is not a source of truth.
 */
export interface ProfileNav {
  openProfile: (steamId: string, persona?: string) => void;
  /** M39: the player's full inventory page (the profile shows the showcase). */
  openPlayerInventory: (steamId: string, persona?: string) => void;
}

const noop: ProfileNav = {
  // The default is deliberately inert rather than throwing. A component
  // rendered outside the shell -- in a test, or in a future standalone view --
  // should render, not crash, and a dead link is a visible bug where an
  // exception is a blank page.
  openProfile: () => {},
  openPlayerInventory: () => {},
};

export const ProfileNavContext = createContext<ProfileNav>(noop);

export function useProfileNav(): ProfileNav {
  return useContext(ProfileNavContext);
}
