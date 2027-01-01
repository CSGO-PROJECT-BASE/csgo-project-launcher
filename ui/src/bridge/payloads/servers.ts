/**
 * Game servers: the Servers tab and the admin server list.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

/**
 * The Minting tab's whole payload: the ledger, and whether this host can roll
 * at all.
 *
 * BOTH, in one call, deliberately. An empty `events` list means either "nobody
 * has opened a case" or "this host cannot mint" -- opposite problems that look
 * identical to a list. The status fields are what tell them apart.
 */
/**
 * One player on a game server, as the last RCON sweep saw them.
 *
 */
export interface AdminServerPlayer {
  /** SteamID64 as text. Empty for a bot or an unparseable status row. */
  steamId: string;
  name: string;
  /** 'ct' | 't' | 'spec', or empty when only `status` answered. */
  team: string;
  kills: number;
  deaths: number;
  /**
   * False when nothing reported a scoreboard for this player, in which case
   * `kills` and `deaths` are 0 because nobody counted, not because they died
   * nothing and killed nobody.
   */
  statsKnown: boolean;
  /** Milliseconds, from `status`. 0 when unknown. */
  ping: number;
  suspicion: number;
  /** The plugin's own sentence for why. Empty when there is nothing to say. */
  suspicionReason: string;
}

/** One game server in the matchmaking pool. */
export interface AdminServerRow {
  /** "ip:port", as players connect to it. Identifies the row. */
  connect: string;
  /** "Server 1", "Server 2"... the pool's own order. */
  label: string;
  /** The server's own hostname cvar. Empty when it did not answer. */
  hostname: string;
  /** False when the last sweep could not reach it; `error` says why. */
  reachable: boolean;
  error: string;
  /** "Mirage". Empty when unknown. */
  map: string;
  /** "de_mirage" -- the engine name, for an operator who wants the exact one. */
  mapRaw: string;
  /** Art basename for assets/maps/, or empty for a map with none bundled. */
  art: string;
  humans: number;
  bots: number;
  maxPlayers: number;
  /** False when nothing reported a round score -- see `statsKnown` above. */
  scoreKnown: boolean;
  scoreCt: number;
  scoreT: number;
  /** True when the community plugin answered, which is what carries stats. */
  pluginAnswered: boolean;
  /**
   * The names of the teams standing on each side right now (11 Nov 2026):
   * "Team <captain>" in matchmaking, the team's own name in League
   * and the Major. Empty from an older host, or when it could not tell.
   */
  ctTeamName?: string;
  tTeamName?: string;
  /** Match results and drops still to reach the host (23 Dec 2026). -1 when not known. */
  waitingForHost?: number;
  /** Those the server kept to be put in by hand. -1 when not known. */
  notSent?: number;
  /** Everyone connected, worst suspicion first. */
  players: AdminServerPlayer[];
}

/** One game server on the Play page's server list. */
export interface PublicServerRow {
  /** The host's own key for this server. What servers/join is sent. */
  id: string;
  /** "Casual 1", "Server 2"... */
  label: string;
  /** Casual servers can be joined from the list; match servers are watched. */
  kind: 'casual' | 'match';
  /**
   * What a casual server plays (25 Oct 2026): 'casual' or 'deathmatch'.
   * Empty on a match server. Feeds the "while you wait" card on the Play page.
   * 'fun' (6 Dec 2026): one of the Thursday fun modes; `label` is its name
   * ("Arms Race", "Danger Zone").
   */
  mode: 'casual' | 'deathmatch' | 'fun' | '';
  /**
   * What it is doing: 'casual' (open to anyone), 'free' (a match server
   * waiting for a match), 'match' (a match is being played on it), or
   * 'offline' (the last sweep got no answer).
   */
  state: 'casual' | 'free' | 'match' | 'offline';
  /** "Mirage". Empty when unknown. */
  map: string;
  mapRaw: string;
  /** Art basename for assets/maps/, or empty for a map with none bundled. */
  art: string;
  humans: number;
  maxPlayers: number;
  scoreKnown: boolean;
  /**
   * The round score (25 Oct 2026). Team A's then Team B's when `teamsNamed`
   * is true -- they stay with the same five players across half time. When
   * it is false (an older host, or nobody from the match lobby could be
   * found on the server) it is the higher score first, with no team names.
   */
  scoreA: number;
  scoreB: number;
  teamsNamed: boolean;
  /**
   * The two teams' names when `teamsNamed` is true (11 Nov 2026): "Team
   * <captain>" in matchmaking, the team's own name in League and
   * the Major. Empty from an older host, which leaves Team A / Team B.
   */
  teamAName?: string;
  teamBName?: string;
  /** True when Join will be offered: casual, answering, and not full. */
  joinable: boolean;
}

/** `servers/list`: the list, as of the host's last sweep. */
export interface PublicServers {
  /** Unix seconds of the last completed sweep. 0 = never. */
  polledAt: number;
  sweepSeconds: number;
  servers: PublicServerRow[];
}

/** `admin/servers`: the pool, as of the host's last sweep. */
export interface AdminServers {
  /** Unix seconds of the last completed sweep. 0 = it has never finished one. */
  polledAt: number;
  /** How often the host sweeps, in seconds, so the page can say "every 15s". */
  sweepSeconds: number;
  /**
   * Why there is nothing to show, when there is nothing to show: no servers
   * in the matchmaking cfg, or no rcon_password to poll them with. Empty in
   * the ordinary case, including when a sweep simply has not landed yet.
   */
  problem: string;
  servers: AdminServerRow[];
}
