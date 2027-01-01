/**
 * The accept-the-terms screen's choices (review round 2, 23 Dec 2026), kept
 * apart from the screen so tools/legal_choices_check.mjs can test them.
 *
 * The rule behind all of them: an honest player is never locked out. Only a
 * player who says they are under the age, or chooses "Not now", is stopped.
 */

export type FpsAnswer = 'on' | 'off' | 'notAsked';

/** What to send for FPS sharing: "notAsked" whenever the switch was hidden. */
export function fpsToSend(switchShown: boolean, switchOn: boolean): FpsAnswer {
  if (!switchShown) return 'notAsked';
  return switchOn ? 'on' : 'off';
}

/** Continue works once every box is ticked, or at once for the FPS-only question. */
export function canContinue(
  fpsOnly: boolean,
  ticks: { acceptTerms: boolean; readPrivacy: boolean; oldEnough: boolean },
): boolean {
  return fpsOnly || (ticks.acceptTerms && ticks.readPrivacy && ticks.oldEnough);
}

/**
 * What to do when saving fails. "refetch": the pages changed while they read,
 * so fetch the new versions and show them. Anything else (the host restarted,
 * database trouble, the account changed, an older host): let them play, and
 * the host asks again on the next start because nothing was saved.
 */
export function afterSaveFailed(code: string): 'refetch' | 'letIn' {
  return code === 'legal_changed' ? 'refetch' : 'letIn';
}

/**
 * Whether an answer from the host may still put the screen up. Once the
 * player has been let in (the 8 second wait ran out), a late answer is
 * ignored until the next start, so the screen never covers a queue, a lobby
 * or the Accept button.
 */
export function answerStillCounts(alreadyLetIn: boolean): boolean {
  return !alreadyLetIn;
}

/** The error code from a failed bridge call. */
export function errorCode(reason: unknown): string {
  const text = reason instanceof Error ? reason.message : String(reason);
  return text.trim();
}
