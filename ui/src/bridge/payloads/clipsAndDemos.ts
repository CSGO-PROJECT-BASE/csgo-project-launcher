/**
 * Highlight clips and match recordings.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

/** One match recording on this PC (demos/list, 10 Nov 2026). */
export interface DemoFile {
  /** Its place in the game's csgo folder ("cs_recordings/2026-11-10_20-15_de_mirage.dem"); sent back to name it. */
  file: string;
  /** "Mirage", and the map itself ("de_mirage"). */
  title: string;
  map: string;
  /** Whose game made it ("GOTV" for a server's own), and the server. */
  player: string;
  server: string;
  /** How long it runs; 0 while it is being written or when the game left it unfinished. */
  seconds: number;
  tickRate: number;
  /** When it was played, and when the file was last written (unix seconds). */
  playedAt: number;
  endedAt: number;
  bytes: number;
  /** Saved by this PC's match recording. */
  own: boolean;
  /** A game server's own recording. */
  gotv: boolean;
  /** Still being written (a match going on now). */
  writing: boolean;
}

/** One finished highlight clip on this PC (clips/list). */
export interface ClipFile {
  /** The file's name inside the game's cs_clips folder ("Mirage 4k.mp4"). */
  file: string;
  /** The same without ".mp4". */
  title: string;
  /** The map it was played on ("de_mirage") and the round; '' and 0 when not known. */
  map: string;
  round: number;
  /** When the match started and when the clip was made (unix seconds; 0 when not known). */
  playedAt: number;
  madeAt: number;
  bytes: number;
}
