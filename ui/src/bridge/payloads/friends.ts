/**
 * Friends and who is online.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

/**
 * cs::presence_label(), verbatim. The page renders the string rather than
 * re-deriving it, so a state added natively shows up as its own words instead
 * of falling through to "Offline".
 */
export type PresenceLabel = 'Online' | 'In Match' | 'Queueing' | 'In Party' | 'Away' | 'Offline';

/** One hit from `friends/search`. */
export interface PlayerMatch {
  /** A 64-bit Steam id: a string on the wire, because JS numbers lose the tail. */
  steamId: string;
  persona: string;
}

export interface FriendRow {
  steamId: string;
  persona: string;
  /** Unix seconds. */
  addedAt: number;
  presence: PresenceLabel;
  /** Whether an invite could reach them; decided natively, not from the label. */
  online: boolean;
}

export interface FriendRequestRow {
  steamId: string;
  persona: string;
  addedAt: number;
  /** True when they asked you; false when you asked them. */
  incoming: boolean;
}

/**
 * `available` is false when there is no Steam identity or the community backend
 * is not up. It is not an error -- the launcher works offline - so the page says
 * so plainly rather than showing an empty list that looks like "no friends".
 */
export interface FriendsView {
  available: boolean;
  steamId?: string;
  friends: FriendRow[];
  requests: FriendRequestRow[];
}
