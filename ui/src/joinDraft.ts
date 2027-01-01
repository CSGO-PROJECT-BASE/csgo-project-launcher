import type { JoinForm } from './bridge/types';

/**
 * What a player has typed on the sign-up form, while they look at the invite
 * code screen or at Sign In (30 Dec 2026). Those take the form off the screen,
 * and everything typed was gone. Used by components/JoinScreen.tsx.
 *
 * In memory only: nothing here is ever written to this PC, and it is gone when
 * the launcher closes or the player is let in. (The answers somebody SENT are
 * kept by JoinScreen itself, as before.) It belongs to one Steam account, and
 * the tick boxes are left out on purpose: they are always ticked again by hand.
 */
export interface JoinDraft {
  form: JoinForm;
  /** The answer being typed to a question from staff. */
  answer: string;
}

let kept: (JoinDraft & { steamId: string }) | null = null;

export function readJoinDraft(steamId: string): JoinDraft | null {
  return kept && kept.steamId === steamId ? { form: kept.form, answer: kept.answer } : null;
}

export function keepJoinDraft(steamId: string, draft: JoinDraft) {
  kept = { steamId, form: { ...draft.form, over13: false }, answer: draft.answer };
}

export function dropJoinDraft() {
  kept = null;
}
