/**
 * The Montage Maker.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

/** One of your kills in a recording (montage/read, 28 Nov 2026). */
export interface MontageKill {
  /** Where it is in the recording; sent back as it came to say which kills to film. */
  tick: string;
  round: number;
  /** Which of your kills that round this was (1 is the first), and how many you made in it. */
  number: number;
  of: number;
  /** The round was a clutch you won, alone against this many; 0 when it was not. */
  versus: number;
  /** Seconds since the round went live. */
  time: number;
  victim: string;
  weapon: string;
  place: string;
  headshot: boolean;
  wallbang: boolean;
  smoke: boolean;
  noscope: boolean;
  blind: boolean;
  air: boolean;
}

/** How montage footage is filmed (montage/film). Anything out of range is brought back inside it. */
export interface MontageOptions {
  /** 400 is the frag movie standard. */
  framesPerSecond: number;
  /** 110 is the frag movie standard; 90 leaves the game's own. */
  fieldOfView: number;
  /** 0 nothing on screen, 1 only the kill feed, 2 the whole HUD. */
  hud: number;
  /** Every kill in the kill feed, not only your own. */
  everyKill: boolean;
  crosshair: boolean;
  /** The CS:GO Project watermark; off unless switched on. */
  watermark: boolean;
  secondsBefore: number;
  secondsAfter: number;
  /** 0 high, 1 the highest (much bigger files). */
  quality: number;
  /** The gun in your hands. */
  showGun: boolean;
  /** Players' voice chat in the footage's sound; off unless switched on. */
  voiceChat: boolean;
  /** 0 an MP4, 1 a ProRes .mov (the editing format), 2 the pictures themselves in a folder with the sound. */
  format: number;
  /** Motion blur: 0 off, otherwise the pictures a second of the finished video (30 or 60). */
  blur: number;
  /** The picture's height: 720, 1080, 1440 or 2160. */
  height: number;
  /** Extra layers, each filmed again as files of its own. */
  layerDepth: boolean;
  layerNoPlayers: boolean;
  /** Whose eyes or which camera. Anything but 'eyes' needs a game server's recording. */
  view: MontageView;
  /** The camera shots: how far out (1 is usual), how much higher, how far an orbit travels (degrees), and which side (1 right, -1 left). */
  cameraDistance: number;
  cameraHeight: number;
  cameraSweep: number;
  cameraSide: number;
  /**
   * For the 'custom' view: your own camera points, each x, y, z, pitch, yaw as
   * the game's spec_pos prints them. A point can go on to give its tilt in
   * degrees, its field of view (0 for the camera's own) and the second the
   * camera gets there (below 0 for "not said").
   */
  cameraPath?: number[][];
  /** Camera shots: save the camera's movement beside each video as scripts for After Effects and Blender. */
  cameraFiles: boolean;
  /** The other players on plain green, and the gun in your hands on plain green, each as a video of its own. */
  layerGreen: boolean;
  layerGun: boolean;
  /** 17 Dec 2026: the other players flat white on black, seen through walls, as a video of its own. */
  layerXray: boolean;
  /**
   * With layers: film them all in the game that is already open, instead of
   * starting it again for each one (29 Nov 2026). Falls back to a fresh start
   * by itself when the open game does not play the recording again.
   */
  sameGame: boolean;
  /**
   * How the kills are put into videos (2 Dec 2026): 0 one video per kill,
   * 1 one video per round (every kill of the round in one), 2 a full montage
   * (every kill's video, plus all of them joined into one).
   * 12 Dec 2026: 3 "make and edit video": the kills are filmed and then
   * edited into one finished frag movie.
   */
  output: number;
  /** The frag movie (output 3). The look: 0 clean, 1 cinematic, 2 hard hitting, 3 hype (17 Dec 2026). */
  movieLook: number;
  /** The beats a minute the kills are cut to, for the player's own music (0 for no beat). */
  movieTempo: number;
  /** Depth effects (needs the depth layer) and player effects (needs the green screen layer). */
  movieDepth: boolean;
  moviePlayers: boolean;
  /** Dead time played faster and the biggest kills in slow motion. */
  movieSpeed: boolean;
  /** 0 a strong clip first and the best saved for last, 1 as they happened. */
  movieOrder: number;
  /** Words shown at the very start; empty for no title. */
  movieTitle: string;
  /** The CS:GO Project logo at the end, and its line under the title. */
  movieEnding: boolean;
  /** The evening of 12 Dec 2026: the song the movie is cut to (a file in cs_montage\_music; '' for none). */
  movieMusic: string;
  /** From a server recording, cut to each victim's own view as they are shot. */
  movieVictims: boolean;
  /** 17 Dec 2026: the victim's outline in neon through the wall on a wallbang (films the players-through-walls layer). */
  movieXray: boolean;
  /** 18 Dec 2026: the colours the players show in through the walls (chams), as #RRGGBB: the enemy team's and your own team's. */
  movieXrayEnemy: string;
  movieXrayTeam: string;
  /** 18 Dec 2026: the edit picks the colours that stand out most from what is behind the players (on unless turned off). */
  movieXrayAuto: boolean;
}

/** The last frag movie's filmed clips, kept so it can be edited again (montage/list). */
export interface MontageMovieParts {
  there: boolean;
  bytes: number;
  clips: number;
}

export type MontageView = 'eyes' | 'victim' | 'third' | 'orbit' | 'flyin' | 'topdown' | 'side' | 'reverse' | 'custom';

/** How a montage run is going (montage/status). */
export interface MontageStatus {
  state: 'idle' | 'working' | 'filming' | 'encoding' | 'done' | 'failed';
  message: string;
  percent: number;
  /** Videos made so far this run, and how many there are to make. */
  made: number;
  pieces: number;
  folder: string;
  /** This run is a quick preview (29 Nov 2026). */
  preview: boolean;
  /** Which recording of a film list is being filmed, and how many it has; both 0 for one recording. */
  queueAt: number;
  queueOf: number;
  /** 12 Dec 2026: the list being filmed is not the page's own film list (a frag movie of one recording). */
  solo?: boolean;
}

/** Camera points being set inside the game (montage/camera-start, 29 Nov 2026). */
export interface MontageCameraSession {
  state: 'idle' | 'open' | 'done' | 'failed';
  message: string;
  /** Each x, y, z, pitch, yaw, as spec_pos prints them. */
  points: number[][];
}

/** One recording on the film list (montage/film-list, 29 Nov 2026). */
export interface MontageListItem {
  demo: string;
  /** What the list shows for it, such as "Mirage, 28 Nov". */
  label: string;
  ticks: string[];
  view: MontageView;
  cameraPath?: number[][];
}

/** One finished piece of footage (montage/list). */
export interface MontageFile {
  file: string;
  title: string;
  madeAt: number;
  bytes: number;
  /** A folder of pictures with its sound, not a video. */
  pictures: boolean;
}

/** One of your matches the game servers have a recording of (montage/server-recordings). */
export interface MontageServerRecording {
  /** The recording's name on the game servers; sent back to download it. */
  file: string;
  /** The map itself ("de_mirage"). */
  map: string;
  playedAt: number;
  /** Already downloaded to this PC. */
  here: boolean;
}

/** How a server recording's download is going (montage/get-recording). */
export interface MontageDownload {
  /** "montage|" and the recording's name. */
  key: string;
  state: 'none' | 'working' | 'ready' | 'failed';
  /** 0 to 100, or -1 while the size is not known. */
  percent: number;
  file: string;
  error: string;
}
