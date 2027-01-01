/**
 * Sign Up in the launcher: when the screen asks the host again by itself
 * (30 Dec 2026, the owner: nobody is refused because many people sign up).
 *
 * The host says how soon in `again`: 3 seconds on a quiet day, up to a minute
 * in a rush. Every launcher adds a little of its own, so that a thousand of
 * them never ask in the same second. Used by components/JoinScreen.tsx.
 */

export type JoinPhase = 'asking' | 'proof' | 'form' | 'sending' | 'state' | 'down' | 'closed' | 'second';

/** Seconds until the next question, or 0 for none. `chance` is 0 to 1. */
export function nextAsk(phase: JoinPhase, status: string | undefined, again: number, chance: number): number {
  const spread = 0.9 + 0.3 * chance;
  const told = Number.isFinite(again) && again > 0 ? Math.min(again, 120) : 0;
  if (phase === 'asking' || phase === 'sending') return Math.max(told, 3) * spread;
  if (phase === 'down' || phase === 'closed') return 60 * spread;
  if (phase !== 'state') return 0;
  if (status === 'checking') return Math.max(told, 3) * spread;
  return status === 'review' ? 60 * spread : 0;
}

/**
 * The form was pressed but the check never got it (the server was started again
 * in that moment): it is sent again by itself, for the same Steam account only,
 * for a day, and a few times at most.
 */
const SENT_KEY = 'cs.join.sent';
const DAY = 24 * 60 * 60 * 1000;
export const MOST_RESENDS = 3;

export interface SentForm {
  steamId: string;
  at: number;
  resends: number;
}

export function mayResend(sent: SentForm | null, steamId: string, now: number, nextTryAt: number): boolean {
  if (!sent || sent.steamId !== steamId || sent.resends >= MOST_RESENDS) return false;
  if (now < sent.at || now - sent.at > DAY) return false;
  return !(nextTryAt > now / 1000);
}

export function readSent(): SentForm | null {
  try {
    const value = JSON.parse(window.localStorage.getItem(SENT_KEY) ?? 'null') as Partial<SentForm> | null;
    if (!value || typeof value.steamId !== 'string') return null;
    return { steamId: value.steamId, at: Number(value.at) || 0, resends: Number(value.resends) || 0 };
  } catch {
    return null;
  }
}

/** null: the check has it now. */
export function writeSent(sent: SentForm | null) {
  try {
    if (sent) window.localStorage.setItem(SENT_KEY, JSON.stringify(sent));
    else window.localStorage.removeItem(SENT_KEY);
  } catch {
    // A full or blocked store only means the player presses once more.
  }
}
