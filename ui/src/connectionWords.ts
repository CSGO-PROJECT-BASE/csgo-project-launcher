import type { MessageKey } from './i18n/catalog';

/**
 * No answer, said in the player's language (28 Dec 2026).
 *
 * "Native call 'mm/search' timed out." and "The host did not answer in time.
 * (WinHTTP error 12002)" stood in English on a Russian player's Play page, and
 * neither says what to do. Every refusal passes through bridge.ts, so they are
 * put into words there, once, for all screens. Any other message is unchanged.
 */

/** Sent by the launcher when a search and the question after it got no answer (search_steps.hpp). */
const SEARCH_UNSURE = /^Our server did not answer, so we can't tell whether your search started\./;
/** Find match on a launcher that is out of date (matchmaking_commands.cpp). */
const UPDATE_OUT = /^An update has been released\. Close the launcher and open it again to update, then search for a match\.$/;
/** The page itself stopped waiting for the launcher (bridge.ts). */
const PAGE_GAVE_UP = /^Native call '([^']+)' timed out\.$/;
/** The host was silent (coordinator_api_client.cpp). It can stand inside a longer sentence. */
const HOST_SILENT = /The host did not answer in time\. It may be busy; try again in a moment\.(?: \(WinHTTP error 12002\))?/;

let words: ((key: MessageKey) => string) | null = null;

/** The language on screen, told by I18nProvider. */
export function setConnectionWords(t: (key: MessageKey) => string): void {
  words = t;
}

export function plainConnectionWords(message: string): string {
  if (!words) return message;
  if (SEARCH_UNSURE.test(message)) return words('conn.searchUnsure');
  if (UPDATE_OUT.test(message)) return words('conn.updateOut');
  const gaveUp = PAGE_GAVE_UP.exec(message);
  if (gaveUp) return words(gaveUp[1]?.startsWith('mm/search') ? 'conn.searchUnsure' : 'conn.pageGaveUp');
  // A function, so a "$" in the words is never read as a pattern.
  return message.replace(HOST_SILENT, () => words!('conn.hostSilent'));
}
