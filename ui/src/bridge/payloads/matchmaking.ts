/**
 * The search, the lobby, the veto and the map pools.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

/**
 * The coordinator's queue/lobby snapshot.
 *
 * `phase` is the host's own word, and which fields mean anything depends on it.
 * Nothing here is computed on this side -- `searching` and `lobbyLive` are the
 * launcher's reading of `phase`, sent so the page cannot disagree about what
 * counts as being in a queue.
 *
 * `serverIp` is deliberately absent. The launcher is what connects the game to
 * a server; a game-server address is not something to put in a document.
 */
export interface MatchmakingState {
  /**
   * False until the coordinator has answered once. It separates "the host says
   * idle" from "nothing has been asked yet", which look identical in the fields
   * below and read very differently right after pressing Find Match.
   */
  known: boolean;
  phase: string;
  searching: boolean;
  lobbyLive: boolean;
  queued: number;
  needed: number;
  /**
   * Global population, sent in every phase (idle included): how many players
   * are queueing anywhere, and how many are in a formed match. The lobby card
   * shows both at all times, independent of this player's own queue.
   */
  playersSearching: number;
  playersInGame: number;
  confirmPending: boolean;
  /** Unix seconds; 0 when nothing is pending. */
  confirmEndsAt: number;

  /**
   * When this queue was joined. Unix seconds, 0 when not searching.
   *
   * OWNED BY THE LAUNCHER, deliberately. Play.tsx used to stamp this itself
   * the first time it saw `searching`, in component state -- which the page
   * discarded on every navigation, so leaving the Play tab and coming back
   * restarted the queue clock at zero. The launcher keeps it for as long as
   * the queue lasts, and remembers it across a restart.
   *
   * Count it down (up, here) against the same clock as every other deadline on
   * this bridge: the launcher's, not the browser's.
   */
  searchStartedAt: number;

  /**
   * Why the lobby you were in ended, when there is no longer one.
   *
   * A cancelled lobby is erased host-side, so the next poll simply reports
   * idle or searching -- which turned a veto screen full of maps into an empty
   * one with nothing to explain it. These carry the missing sentence. The host
   * sends them for a minute after the fact, on both lobby-less phases, because
   * "your match was called off" is the same fact whether or not the queue took
   * you back.
   *
   * An empty reason is the normal answer: nothing to report.
   */
  lobbyEndedAt: number;
  lobbyEndedReason: string;
  /**
   * True when the lobby went away because the match was PLAYED -- finished or
   * surrendered -- and false when it was called off before or instead.
   *
   * Both cases leave the player on the Lobby tab with a sentence, and they are
   * not the same news. The end of a normal match drawn in warning colours
   * under the words "the lobby disbanded" reads as a fault every single time
   * anybody finishes a game, which is the fastest way to teach someone to stop
   * reading the notice that matters.
   */
  lobbyEndedOk: boolean;
  /**
   * 6 Dec 2026: a match failed to start because someone else never joined,
   * and the host will put this player back in the queue by itself as soon as
   * they are off the game server. Absent from an older launcher core.
   */
  requeueSoon?: boolean;
  /**
   * 22 Dec 2026: "you" or "party" while an honour duel keeps this player, or
   * somebody in their party (duelHoldName), from searching. duelHoldId is this
   * player's own duel; it can be called off until duelHoldLive. duelStoppedBy is
   * who stopped the party's search with one in the last minute. Absent from an
   * older launcher core, empty from an older host.
   */
  duelHold?: '' | 'you' | 'party';
  duelHoldId?: string;
  duelHoldLive?: boolean;
  duelHoldName?: string;
  duelStoppedBy?: string;
  /** In a ready check: a team-mate in an honour duel, and roughly the minutes it has left (0 = cannot tell). */
  duelMate?: string;
  duelMateMinutes?: number;
  /**
   * 23 Dec 2026. launchProblem: why this PC cannot start the game, which keeps
   * the party from searching ("" = nothing known). joinExpected / joinHere: how
   * many players the match needs and how many are in the game while it waits
   * (0 needed = the host does not say). lobbyEndedCode: the last match did not
   * count against this player because their game crashed or would not start,
   * and the next one within lobbyEndedDays will.
   */
  /** 28 Dec 2026: the launcher stopped the search, an update has come out. */
  stoppedForUpdate?: boolean;
  launchProblem?: '' | 'game_missing' | 'too_many_items' | 'memory_integrity';
  joinExpected?: number;
  joinHere?: number;
  lobbyEndedCode?: '' | 'crash_let_off' | 'launch_let_off';
  lobbyEndedDays?: number;
  /**
   * 6 Dec 2026: how much rating leaving the lobby right now costs (breaking
   * up a full ten player match). 0 or absent: leaving costs no rating.
   */
  leaveRating?: number;

  /**
   * The 5v5 team mode. `teamsSearching` is population (every phase): whole
   * teams in the team queue. `teamQueue` means this player's own group is
   * queued as a team; `teamMatch` that the lobby is a team match, with both
   * team labels (the opposing roster stays anonymous as in any veto).
   */
  teamsSearching: number;
  /**
   * Game server pool use, every phase. `serversFull` means no server is free:
   * the host keeps every search waiting until a match ends, rather than start
   * a map veto with nowhere to play. All zero / false from an older host.
   */
  serversTotal: number;
  serversBusy: number;
  serversFull: boolean;
  /** "competitive" or "wingman" for this player's search or lobby; "" otherwise. */
  mode: string;
  /** Players searching for Wingman right now, and whether the host offers it. */
  wingmanSearching: number;
  wingmanEnabled: boolean;
  /** Wingman's servers are all in use; a Wingman search waits for one. */
  wingmanFull?: boolean;
  /** The host's party rank limits are on; only then does Play show the party rank rule. Missing from older hosts. */
  partyRankLimits?: boolean;
  /**
   * Every launcher open, matches being played, and the middle wait in seconds
   * of searches that found a match in the last hour (per mode). -1 = unknown:
   * an older host, or fewer than three matches in the hour.
   */
  playersOnline: number;
  matchesRunning: number;
  typicalWait: number;
  typicalWaitWingman: number;
  /** The busiest four hours of the day as UK clock hours (19 and 23 = 7pm to 11pm); -1 = not known yet. */
  busyFrom: number;
  busyTo: number;
  /** "Tell me when it fills up": the mode being watched, or "off". */
  fillAlert: 'competitive' | 'wingman' | 'off';
  teamQueue: boolean;
  teamQueueName: string;
  teamMatch: boolean;
  teamMatchMine: string;
  teamMatchOpponent: string;
  /** The two team ids of a league lobby (the launcher installs their logos before CONNECT). */
  teamMatchMineId: string;
  teamMatchOpponentId: string;

  // -- the ready check ----------------------------------------------------
  //
  // A full roster was found and everybody is being asked to accept. It is NOT
  // `lobbyLive`: no map, no lineup and no server exists until the last accept
  // lands, which is why the veto screen stays empty behind the popup.

  /** The accept-match prompt is up. The launcher's reading of `phase`. */
  readyCheck: boolean;
  /** Unix seconds the prompt expires, on the HOST's clock. 0 outside a ready check. */
  readyEndsAt: number;
  /**
   * Seconds to add to this PC's clock to get the host's. Every deadline in
   * this snapshot (readyEndsAt, turnEndsAt, confirmEndsAt, serverReadyAt,
   * searchStartedAt) is on the host's clock, and a PC whose clock is set by
   * hand can be minutes out. 0 from an older launcher or host.
   */
  clockOffset?: number;
  readyAccepted: number;
  readyTotal: number;
  /** How many players are still to answer. Never negative. */
  readyOutstanding: number;
  /** Whether YOU have already accepted -- the button's own state. */
  readyYou: boolean;
  lobbyId: string;
  turnEndsAt: number;
  myTeam: number;
  turnTeam: number;

  // -- the veto, decided by the launcher --------------------------------
  //
  // None of these are derived here. Which slot belongs to whom and which map
  // survives are rules, and a rule computed on both sides is a rule that can
  // disagree with itself.

  /** Bans continue until one map remains: maps.length - 1. */
  banSlots: number;
  bansComplete: boolean;
  /** Whether banning is open at all -- true only during the veto phase. */
  banActive: boolean;
  /** Team on the clock, RELATIVE: 0 is you, 1 the enemy. */
  activeTeam: number;
  /** Index into `maps` of the surviving map, or -1 while more than one remains. */
  deciderIndex: number;
  /** The server confirmed the map change; connecting is safe. */
  serverReady: boolean;
  /**
   * Unix seconds the connect window opened -- when the veto resolved and the
   * server handoff finished. 0 while the veto is still running.
   *
   * HOST-OWNED, and it has to be. The five minutes are the game server's
   * (csgop_time_to_start), so a page that stamps its own start time is a page
   * that hands the player a different deadline from the one that will actually
   * cancel their match. Play.tsx did exactly that, in component state, so the
   * countdown restarted at 5:00 on every navigation, on every relaunch, and
   * after the game closed. This comes from the lobby the player is in, so it
   * survives all three.
   */
  serverReadyAt: number;
  /** The server request failed. NOT "not ready yet" -- connect never unlocks. */
  serverFailed: boolean;
  /**
   * The host's account of the server handoff, set once the veto resolves:
   * which server took the match, or why none could. Empty while the veto is
   * still running, and empty from an older host.
   *
   * Printed verbatim. Whether a match died because the pool was busy, because
   * a server was unreachable over RCON or because none is configured is known
   * only where the pool is; the page used to say "the server request timed
   * out" for all three, which was wrong twice and unactionable three times.
   */
  serverMessage: string;
  /** Only a captain may ban. The host re-checks; this stops the page offering it. */
  isCaptain: boolean;
  myTeamName: string;
  /** Both lineups, YOUR team first. Empty until a lobby forms. */
  teams: VetoTeam[];
  /** Relative team owning each ban slot, in order. */
  slotTeams: number[];
  maps: VetoMap[];
  /** Indices into `maps`, in the order they were banned. */
  banOrder: number[];
  /**
   * A Major best of 3 (10 Nov 2026): the veto's steps in order, 'b' a ban and
   * 'p' a pick (banOrder then holds the picks too). Empty for the usual
   * ban-only veto. Absent from an older launcher.
   */
  vetoPlan?: string;
  /** 3 for a Major best of 3, else 1. */
  bestOf?: number;
  /** A Major match. */
  major?: boolean;
  /** The maps a best of 3 plays, in order, once its veto is done. */
  series?: number[];
  /**
   * Your team's chat, oldest first. Only your own team's messages are ever
   * sent -- the opposing team's never leave the host. Empty outside a lobby
   * and from a host that predates team chat.
   */
  chat: VetoChatLine[];
  /** The newest message number for your team; 0 when nobody has written. */
  chatLast: number;
}

/** One message in the veto team chat. */
export interface VetoChatLine {
  /** Counts up per team; unique within the lobby, so it is the list key. */
  seq: number;
  /** Unix seconds, the host's clock. */
  at: number;
  /** The sender's CS:GO Project username. */
  name: string;
  /** True for your own messages. */
  you: boolean;
  text: string;
}

export interface VetoTeam {
  name: string;
  /** True for the signed-in player's own side. */
  mine: boolean;
  /**
   * The host withheld this team's identities -- the opposing side of a
   * match. Its `steamId`s are synthetic ("anon-…") and its personas are
   * numbered seats, so draw dots and a seat number, never an avatar or a
   * profile link.
   */
  anonymous: boolean;
  players: VetoPlayer[];
}

export interface VetoPlayer {
  /** A 64-bit Steam id: a string, because JS numbers lose the tail. */
  steamId: string;
  persona: string;
  /** Only a captain may ban. */
  captain: boolean;
  you: boolean;
  /**
   * Recent form, newest first, one letter per map: W won, L lost, D drawn.
   * Up to five; empty for a player with no history. The one thing the page
   * shows about an anonymous opponent.
   */
  form: string;
  /**
   * Their usual role from their analysed maps: awper, entry, lurker, anchor,
   * support or allround; "" when not known (2 Nov 2026). Sent for both teams:
   * it says how a seat plays, not who is in it.
   */
  role?: string;
}

/** One map in the veto pool. */
export interface VetoMap {
  name: string;
  /**
   * Art file under `assets/maps`, resolved by the launcher from the same table
   * the classic client loads its bitmaps with. Empty when no art is bundled --
   * which is the cue to draw a plate, not to request a file that is not there.
   *
   * The page used to derive this from the name and asked for "Dust 2.jpg".
   */
  art: string;
  banned: boolean;
  /** Which ban slot took it, or -1 while it is still available. */
  banSlot: number;
  /** Relative team that banned it (0 you, 1 enemy), or -1 if unbanned. */
  banTeam: number;
  /** A Major best of 3 (10 Nov 2026): this map was picked, not banned. */
  picked?: boolean;
  /** Where it is played in a best of 3: 1, 2 or 3 (the map left over); 0 = not played. */
  seriesNumber?: number;
}

/** One map in a matchmaking pool: its friendly name and art file. */
export interface PoolMap {
  label: string;
  art: string;
}

/** The three map pools the admin Map pool page edits. */
export type MapPoolMode = 'competitive' | 'league' | 'wingman';

/** One map on the Map pool page. */
export interface MapPoolEntry {
  /** The name the host uses ("Dust 2"). Send this back when saving. */
  name: string;
  label: string;
  /** The picture's file name, '' when the launcher has none. */
  art: string;
}
