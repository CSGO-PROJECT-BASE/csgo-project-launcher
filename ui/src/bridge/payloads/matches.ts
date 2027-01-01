/**
 * Finished matches and what they dropped.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

/** One scored map. */
export interface RecentMatch {
  matchId: string;
  /** Raw plugin map token (de_mirage); empty on a pre-map row. */
  map: string;
  /**
   * Which rating the map counted for. Wingman has its own rating, so a
   * Wingman row's eloAfter is on a different scale and is left off the
   * competitive rating chart. 'league' is a League map: no rating
   * moved (its rating fields are null). Absent from an older launcher: competitive.
   */
  mode?: 'competitive' | 'wingman' | 'league' | 'cup';
  /** Art file under `assets/maps`, resolved natively. Empty when none exists. */
  art: string;
  /**
   * The name to print, from the launcher's own pretty_map_name -- so this page
   * and the classic one cannot disagree, and a workshop path resolves to its
   * leaf. Empty exactly when `map` is.
   */
  mapLabel: string;
  /** null during placements -- the Elo host withholds it, and 0 would read as real. */
  eloDelta: number | null;
  eloAfter: number | null;
  /**
   * Rating a moderator gave back for this map (6 Dec 2026), for example after
   * a crash in the final round. 0 or absent when nothing was given back.
   */
  givenBack?: number;
  kills: number;
  deaths: number;
  /** Kills that were headshots. 0 on a row predating the elo_history column. */
  headshots: number;
  /** Damage dealt across the map. Divided by rounds, this is the match's ADR. */
  damage: number;
  /** Round MVP stars (22 Dec 2026). Absent from an older host or launcher. */
  mvps?: number;
  roundsWon: number;
  roundsLost: number;
  disconnected: boolean;
  placement: boolean;
  /** Unix seconds. */
  timestamp: number;
}

/** One player's line on one map's scoreboard. Ratings null while in placements. */
export interface MatchDetailPlayer {
  steamId: string;
  name: string;
  you: boolean;
  kills: number;
  deaths: number;
  headshots: number;
  damage: number;
  rounds: number;
  disconnected: boolean;
  placement: boolean;
  eloBefore: number | null;
  eloAfter: number | null;
  eloDelta: number | null;
  /** Commends this player received in this match (absent from an older host). */
  commends?: number;
  /** Whether you already commended this player in this match. */
  commendedByYou?: boolean;
  /**
   * Your friendship with this player: already friends, a request they sent
   * you, one you sent them, or none. Absent when the list could not be read.
   */
  friendState?: 'friend' | 'incoming' | 'outgoing' | 'none';
}

export interface MatchDetailSide {
  roundsWon: number;
  roundsLost: number;
  won: boolean;
  players: MatchDetailPlayer[];
}

/** matches/detail. */
export interface MatchDetail {
  matchId: string;
  map: string;
  /**
   * The game mode, straight from the host: 'wingman', 'league' (a 
   * League map, no rating moved) or 'competitive'. Absent from an older host.
   */
  mode?: 'competitive' | 'wingman' | 'league' | 'cup';
  mapLabel: string;
  art: string;
  timestamp: number;
  /** False on a tied map: the rows cannot be split, everyone is on sides[0]. */
  sidesKnown: boolean;
  /** The viewer's own side first when they played, else the winner. */
  sides: MatchDetailSide[];
}

/** One map's totals for the signed-in player, most played first. */
export interface MapTotals {
  /** Raw map token, de_mirage. */
  map: string;
  mapLabel: string;
  art: string;
  games: number;
  wins: number;
  losses: number;
  kills: number;
  deaths: number;
  damage: number;
  rounds: number;
}

export interface RecentMatches {
  signedIn: boolean;
  /**
   * Totals over every scored map. The fields after `ties` arrived on 28 Sep
   * 2026 (the Home page's playstyle chart) and are missing from an older
   * launcher, so they are read defensively.
   */
  stats?: {
    matches: number;
    wins: number;
    losses: number;
    ties: number;
    kills?: number;
    deaths?: number;
    damage?: number;
    rounds?: number;
    headshots?: number;
    headshotMatches?: number;
  };
  matches: RecentMatch[];
  /** Per map (28 Sep 2026). Missing from an older launcher or host. */
  maps?: MapTotals[];
  /** Internal season numbers this player has scored maps in (28 Sep 2026). */
  seasons?: number[];
}

/**
 * One item a game server dropped at the end of a match (28 Sep 2026).
 * `price` is the host's price sheet value in the player's display currency.
 */
export interface MatchDrop {
  /** The item's database id. */
  id: number;
  artKey: string;
  name: string;
  rarity: string;
  statTrak: boolean;
  souvenir: boolean;
  wear: string | null;
  floatValue: number | null;
  /** 18 Oct 2026: the paint seed, skins only (absent from an older launcher). */
  pattern?: number | null;
  /** Who it dropped to, by the name they are shown as. */
  owner: string;
  ownerSteamId: string;
  /** Unix seconds, host clock. */
  at: number;
  priceCents: number | null;
  price: string | null;
}

/** The Home page's big drops feed. */
export interface BigDropsFeed {
  drops: MatchDrop[];
  /** How far back the feed reaches, in days. */
  windowDays: number;
  /** The bar a drop has to clear, in US cents and in the display currency. */
  minCents: number;
  min: string;
}
