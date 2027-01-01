/**
 * Parties and looking for group.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

export interface PartyMember {
  steamId: string;
  persona: string;
  leader: boolean;
  you: boolean;
  /** Their usual role from their analysed maps (2 Nov 2026); "" when not known. */
  role?: string;
}

/** An invite addressed to this player. */
export interface PartyInvite {
  /** What accepting needs. Two people can invite you; the id tells them apart. */
  partyId: string;
  /** Who sent it, as the host recorded them. May be empty. */
  from: string;
}

export interface PartyView {
  /** False until the coordinator has answered once. */
  known: boolean;
  /**
   * A party id alone is not a party -- the host reports one with an empty
   * roster while a party is being torn down. Decided natively.
   */
  inParty: boolean;
  partyId: string;
  searching: boolean;
  /** Whether YOU lead it, which is what gates Kick. */
  isLeader: boolean;
  /** Whether you may invite: every member, unless the host is an older one (29 Dec 2026). */
  canInvite: boolean;
  members: PartyMember[];
  invites: PartyInvite[];
  /**
   * Invites this party has sent that nobody has answered yet. Only filled
   * in for somebody who may invite. Optional so an older launcher, which never sends it,
   * still type-checks as "nobody waiting".
   */
  sent?: PartySentInvite[];
}

/** An invite this party sent, still waiting for an answer. */
export interface PartySentInvite {
  steamId: string;
  /** The name the host recorded when the invite went out. May be empty. */
  persona: string;
}

/** One player on the "looking for group" list. */
export interface LfgEntry {
  steamId: string;
  name: string;
  /** Rank tier, or '' while they are in placements. */
  tier: string;
  maps: string[];
  mode: 'competitive' | 'wingman' | string;
  /** Unix seconds. */
  postedAt: number;
  /** 1 when on their own. */
  partySize: number;
  /** Posted from the game's own Looking to Play button (2 Nov 2026). */
  inGame?: boolean;
}

/** lfg/list, lfg/post, lfg/remove: the list as the host holds it. */
export interface LfgView {
  /** Whether this player is on the list, and with what. */
  mine: boolean;
  mineMode: string;
  mineMaps: string[];
  /** The maps a player may say they like, from the host's own pools. */
  maps: string[];
  wingmanMaps: string[];
  /** Everyone else, newest first. */
  entries: LfgEntry[];
}
