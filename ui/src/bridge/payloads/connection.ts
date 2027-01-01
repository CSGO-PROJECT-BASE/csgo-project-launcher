/**
 * The launcher itself: the build, the window, signing in, the game, the update check, start-up times.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

import type { BridgeCommands } from './commands';

export type BridgeStatus = 'connecting' | 'ready' | 'unavailable';


/** Identifies the running build; shown on the Diagnostics page. */
export interface HostInfo {
  /**
   * The launcher's release version, "MAJOR.MINOR.PATCH" (e.g. "0.0.1"), from
   * project(VERSION) in CMakeLists.txt.
   *
   * This is the build identifier a PLAYER sees. `buildStamp` below is a git
   * short hash: exact, and unreadable -- it belongs in a bug report, not in
   * the chrome, and Diagnostics is now the only page that shows it.
   *
   * A launcher built before this field existed sends nothing, so it arrives as
   * undefined at runtime despite the type. `launcherVersion()` in contract.ts
   * is the one place that copes with that; read it through there.
   */
  version: string;
  buildStamp: string;
  adminBuild: boolean;
  uiMode: 'gdi' | 'web';
  coordinatorUrl: string;
  /** True when this process is the one hosting the embedded coordinator. */
  coordinatorHosting: boolean;
  /**
   * Every command this launcher answers.
   *
   * The page's own list lives in BridgeCommands below, and the two are edited
   * in different files and built by different tools. Comparing them at startup
   * is what turns "a launcher older than this interface" from a series of
   * one-at-a-time failures into a single sentence.
   */
  commands: string[];
}

/** Which edge or corner of the window a resize starts from. */
export type ResizeEdge =
  | 'left'
  | 'right'
  | 'top'
  | 'bottom'
  | 'top-left'
  | 'top-right'
  | 'bottom-left'
  | 'bottom-right';

export interface GameLaunched {
  message: string;
  processId: number;
  /** Start Game found the game already open and showed it (19 Nov 2026). */
  alreadyOpen?: boolean;
}

export interface GameState {
  running: boolean;
  processId: number;
  /** Whether the game's window exists yet. Missing from an older core. */
  hasWindow?: boolean;
  /** The running copy is the out-of-sight one filming a clip. */
  filming?: boolean;
  openSeconds?: number;
}

/**
 * 22 Dec 2026: what last went wrong with the game (game/problem). Paths are
 * shown to the player only; they never travel back to the launcher.
 */
export interface GameProblem {
  id: number;
  kind: 'files' | 'crash' | 'options';
  /** Options only: the old FPS boost launch options taken out, like "-high". */
  removed?: string[];
  /** Unix seconds. */
  at: number;
  /** Check and fix files can open the installer copy in the game folder. */
  installerAvailable: boolean;
  /** Crash only: "engine.dll + 0x1A2B", empty without a crash file. */
  place?: string;
  /** "Access violation (0xC0000005)". */
  code?: string;
  reason?: string;
  /** The .dmp kept on this PC, empty when Windows kept none. */
  dumpFile?: string;
  dumpFolder?: string;
  /** Size of the crash file in bytes, 0 if unknown. Over 10 MB it is too big for Discord. */
  dumpSize?: number;
  /** The GAME CRASH .txt beside it. */
  logFile?: string;
  logFolder?: string;
  inMatch?: boolean;
  /** "NVIDIA", "AMD" or "Intel" when it crashed inside the graphics driver. */
  driverMaker?: string;
  driverVersion?: string;
  /** Unix seconds, 0 when not known. */
  driverBuiltAt?: number;
  /** A ticket was already opened from this PC for this kind of crash. */
  ticketedBefore?: boolean;
}

export type UpdateStatus = 'up-to-date' | 'out-of-date' | 'check-failed';

export interface UpdateCheck {
  status: UpdateStatus;
  /**
   * Whether a failed check actually blocks sign-in.
   *
   * False only in ADMIN builds. The gate compares this install against the
   * release the INSTALLER produced, so a launcher built from source has no
   * `.cs_manifest.json` and can never pass it -- which locks the people who
   * work on the launcher out of the launcher.
   *
   * `status` is still the honest answer either way: an admin build reports
   * out-of-date when it is out of date. This only decides whether the page
   * offers a way past it. Player builds compile it as a literal true.
   */
  enforced: boolean;
  /** What this install says it is, from its own `.cs_manifest.json`. */
  localVersion: string;
  /** What the release is. Empty when the update server did not answer. */
  remoteVersion: string;
  /** Files the release changes or adds. */
  changedCount: number;
  /** Files the release removes. */
  removedCount: number;
  /**
   * Up to eight of the changed paths. Capped natively: a release that touched
   * four hundred files produces four hundred paths, and the player's next
   * action is the same either way.
   */
  changed: string[];
  /** Phrased for a player, and printed verbatim. Never a log line or a path. */
  message: string;
  /**
   * Whether the installer's own copy is in the game folder, so "Update now"
   * (update/run) can hand over to it. False for installs made by the old
   * installer, and for a launcher built from source: the page then tells the
   * player to run the installer themselves.
   */
  installerAvailable: boolean;
  /**
   * 19 Dec 2026: the copy in the game folder is the old Python installer
   * (1.x), which gets stuck on its own half-finished downloads (HTTP 416).
   * It is not started; the page offers the newest installer's download.
   * Missing from launchers built before this was added.
   */
  installerOutdated?: boolean;
}

/** What the launcher knows about signing in right now. */
export interface AuthState {
  signedIn: boolean;
  steamDetected: boolean;
  steamId: string;
  personaName: string;
  /**
   * Whether personaName is a username the player chose on their profile,
   * rather than their Steam persona standing in for one. The launcher refuses
   * mm/search (and creating or joining a party) until it is true, because the
   * chosen name is what the game server forces on the player; the Play page
   * reads this to say so before the press.
   */
  usernameSet: boolean;
  /** Whether an invitation code is needed to create an account here. */
  inviteRequired: boolean;
  /**
   * True when the SERVER validates codes (single-use, consumed at redemption).
   * False means no community backend is configured and the local list is used.
   */
  backendInvites: boolean;
  /** The launcher's own words about Steam -- running, detected, which user. */
  message: string;
  /**
   * This account is banned: the community server refused it at sign-in, or
   * banned it while the launcher was open (which closes the game and signs
   * the player out). The sign-in screen shows the ban instead of its form.
   * Cleared by the next sign-in that works.
   */
  banned: boolean;
  /** The reason the admin gave. Only meaningful when `banned`. */
  banReason: string;
  /** When it ends, as the server words it ("2026-10-11 18:00 UTC"); empty = permanent. */
  banUntil: string;
  /**
   * 14 Nov 2026: this account's identity token belongs to another launcher (a
   * new PC, a fresh Windows, a reinstall), so the sign-in was refused and the
   * account is locked. The sign-in screen shows the lock screen with an "Open
   * a ticket" button instead of its form. Cleared by the next sign-in that
   * works. Absent from an older launcher.
   */
  identityLocked?: boolean;
  /** 22 Dec 2026: false when the host is too old for Sign in through Steam. */
  steamProof?: boolean;
}

/**
 * 22 Dec 2026: the sign-up steps around the invitation code, counted by
 * install with no names (auth/signup-step). The same list is in
 * src/bridge/sign_in_commands.cpp and src/stats_service/stats_service_sessions.cpp.
 */
export type SignupStep =
  | 'signup_shown'
  | 'get_code_pressed'
  | 'web_verify_pressed'
  | 'code_from_link'
  | 'code_state_code'
  | 'code_state_check'
  | 'code_state_staff'
  | 'code_state_fix'
  | 'code_state_denied'
  | 'code_pasted'
  | 'code_tried'
  | 'code_wrong'
  | 'code_used'
  | 'code_expired'
  | 'code_other_account'
  | 'code_too_many'
  | 'signed_up'
  // 22 Dec 2026: the screen after a new player's first 5 matches.
  | 'fm_shown_1'
  | 'fm_shown_2'
  | 'fm_shown_3'
  | 'fm_shown_4'
  | 'fm_shown_5'
  | 'fm_play_again'
  | 'fm_back_to_party'
  | 'fm_bots'
  | 'fm_friend'
  | 'fm_full_stats'
  | 'fm_support'
  | 'fm_close'
  | 'fm_search_refused'
  // 27 Dec 2026: join in the launcher, no code.
  | 'join_shown'
  | 'join_pressed'
  | 'join_in'
  | 'join_fix'
  | 'join_review'
  | 'join_denied'
  | 'join_down';

/**
 * Startup marks. -1 means "never happened", which is not the same as 0 and has
 * to stay distinguishable: a page that never became ready must not read as one
 * that became ready instantly.
 *
 * The first three are milliseconds from PROCESS start; the last two are from
 * the page's own navigation, because that is the only zero the page has.
 */
export interface StartupTiming {
  windowMs: number;
  webViewMs: number;
  backendMs: number;
  pageBootMs: number;
  pageRenderMs: number;
}

/** What one bridge command has cost so far. Microseconds. */
export interface CommandTiming {
  command: string;
  calls: number;
  failures: number;
  totalMicros: number;
  maxMicros: number;
  /** Time spent waiting for a worker, as distinct from time spent working. */
  queueMicros: number;
  maxQueueMicros: number;
}

export type CommandName = keyof BridgeCommands;

export type CommandParams<K extends CommandName> = BridgeCommands[K]['params'];

export type CommandResult<K extends CommandName> = BridgeCommands[K]['result'];

/** The request envelope, as it goes over postMessage. */
export interface BridgeRequest {
  id: number;
  command: CommandName;
  params?: unknown;
}

export interface BridgeResponse {
  id: number;
  ok: boolean;
  result?: unknown;
  error?: string;
}
