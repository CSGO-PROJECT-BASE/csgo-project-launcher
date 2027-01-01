/**
 * The Settings page.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

/** csgo_project_controller.cfg, as the Settings page reads it. */
export interface LauncherSettings {
  executablePath: string;
  /**
   * True when the game was found by itself, beside the launcher. The page
   * then shows where it is instead of asking for a path.
   */
  executableAuto?: boolean;
  /**
   * The player's OWN options only. The required engine flags are never in this
   * value -- they are prepended at launch, and stripped on read as well as on
   * save, because a config written before that rule existed still has them.
   */
  launchArgs: string;
  /** The fixed prefix, shown but not editable. */
  requiredArgs: string;
  soundVolume: number;
  soundEnabled: boolean;
  /** False when Windows reports no sound output device, so the accept sound is silent. */
  soundDevice: boolean;
  steamBridge: boolean;
  /** Whether the in-game inventory tile shows each skin's float. */
  itemFloats: boolean;
  /** Whether the in-game buy menu is the new grid. On by default. */
  buyGrid?: boolean;
  /** Whether the mouse is kept on the game's screen while playing. On by default. */
  lockCursor?: boolean;
  /** Whether the in-game watermark shows. On by default. */
  watermark?: boolean;
  /** Whether it shows in the menus too (true) or only during matches. On by default. */
  watermarkAlways?: boolean;
  /** Whether the game saves a recording of every match on this PC. On by default. */
  recordMatches?: boolean;
  /** "My connection is bad: smoother players". Off by default; absent from older launchers. */
  smoothPlayers?: boolean;
  /** True when the player's own autoexec sets cl_interp or cl_interp_ratio, kept while smoothPlayers is on. */
  ownInterp?: boolean;
  /** Whether closing the launcher keeps it running in the system tray. On by default. */
  closeToTray?: boolean;
  /** Open the game when a match is found and join when the server is ready (18 Nov 2026). */
  fastJoin?: boolean;
  /** The "come and play" card (18 Nov 2026). */
  idleNudge?: boolean;

  /**
   * The chosen language, or EMPTY for "follow my system".
   *
   * Empty is a real state, not a synonym for English: it means the launcher
   * keeps following the machine, so a player who moves country or changes
   * their Windows language keeps following it. Resolving it at save time would
   * freeze whatever was true on the day they clicked.
   *
   * Undefined at runtime on a launcher built before this field existed.
   */
  language?: string;
  /** The chosen ISO 4217 currency, or empty for "follow my system". */
  currency?: string;
  /** What the machine says, so the page can label the "follow" option. */
  systemLanguage?: string;
  systemCurrency?: string;
}

/**
 * Where an in-game switch from Settings went (12 Oct 2026): "now" the open
 * game took it straight away, "next" no game was open so it shows from the
 * next start, "restart" a game is open that the launcher could not reach.
 */
export type SettingApplied = 'now' | 'next' | 'restart';
