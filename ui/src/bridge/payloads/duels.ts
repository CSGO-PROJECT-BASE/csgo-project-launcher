/**
 * Honour duels.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

export interface DuelChoice {
  id: string;
  name: string;
}

/** One duel as this player sees it. */
export interface DuelView {
  id: string;
  /** challenge | queued | setup | warmup | live | done | cancelled | declined | expired */
  status: string;
  map: string;
  mapName: string;
  weapon: string;
  weaponName: string;
  firstTo: number;
  /** True when this player sent the challenge. */
  challenger: boolean;
  opponentId: string;
  opponentName: string;
  createdAt: number;
  /** Host time the challenge runs out; 0 once answered. */
  expiresAt: number;
  reason: string;
  /** The duel server, once it is being got ready. */
  connect?: string;
  /** The map has loaded and players can join. */
  ready?: boolean;
  youJoined: boolean;
  opponentJoined: boolean;
  scoreYou: number;
  scoreThem: number;
  killsYou: number;
  killsThem: number;
  result?: 'won' | 'lost' | 'draw';
  endedHow?: string;
  queueAhead?: number;
}

/**
 * Set instead of sending or accepting (22 Dec 2026): the player ("you") or
 * their whole party is searching for a match, and it has to stop. Send the same
 * again with stopSearch once they have said yes.
 */
export interface DuelAsk {
  ask?: 'you' | 'party';
}

export interface DuelState {
  enabled: boolean;
  now: number;
  firstTo: number;
  maps: DuelChoice[];
  weapons: DuelChoice[];
  incoming: DuelView[];
  outgoing: DuelView[];
  active: DuelView | null;
  /** The newest duel that ended in the last ten minutes. */
  last: DuelView | null;
  record: { won: number; lost: number; drawn: number };
}

export interface DuelRecordEntry {
  id: string;
  opponentId: string;
  opponentName: string;
  result: 'won' | 'lost' | 'draw';
  scoreFor: number;
  scoreAgainst: number;
  killsFor: number;
  headshotsFor: number;
  map: string;
  mapName: string;
  weapon: string;
  weaponName: string;
  endedHow: string;
  endedAt: number;
}

export interface DuelRecord {
  enabled: boolean;
  won: number;
  lost: number;
  drawn: number;
  recent: DuelRecordEntry[];
  /** The viewer against this player, on someone else's profile. */
  headToHead?: { won: number; lost: number; drawn: number };
}
