/**
 * Join in the launcher, no code (27 Dec 2026). What auth/join-state,
 * auth/join-apply and auth/join-answer answer. The launcher passes on what the
 * host got from the Discord bot (join_launcher_rules.hpp, state_for_launcher).
 */

export type JoinStatus = 'not_applied' | 'checking' | 'fix' | 'review' | 'denied' | 'approved';

export type JoinReasonCode =
  | 'private_profile'
  | 'private_games'
  | 'add_our_steam'
  | 'several_bans'
  | 'vac_live'
  | 'too_few_hours'
  | 'rank_too_low'
  | 'crossban'
  | 'denied_in_discord'
  | 'staff'
  | 'other';

export interface JoinState {
  status: JoinStatus;
  application: string;
  /** English lines from the check, blank where they must not be shown. Same order as reasonCodes. */
  reasons: string[];
  reasonCodes: JoinReasonCode[];
  /** Epoch seconds; 0 = not said. When a denied player may apply again. */
  nextTryAt: number;
  /** Epoch seconds; 0 = not said. When "Check again" works next. */
  retryAt: number;
  /** A moderator's question, or null. */
  question: { text: string; at: number } | null;
  answered: boolean;
  /** The Discord bot's language for this player, two letters, or "". */
  language: string;
  /** Our Steam account's page, only with add_our_steam; "" otherwise. */
  friendUrl: string;
}

export type JoinResult =
  | 'state'
  | 'off'
  | 'proof'
  | 'banned'
  | 'player'
  | 'down'
  | 'too_young'
  | 'missing_answers'
  | 'no_question'
  /** Asked again too soon: nothing went to the Discord bot (review round 1). */
  | 'too_soon'
  /** Many people at once (30 Dec 2026): nothing is known yet, send the same again after `again` seconds. */
  | 'wait'
  /** Signing up is switched off for now (30 Dec 2026). */
  | 'closed'
  | 'second_account';

export interface JoinAnswer {
  result: JoinResult;
  state?: JoinState;
  /** With 'second_account': the host's refusal (secondAccount.ts). */
  second?: string;
  /** The launcher could not reach the host, with 'down'. */
  error?: string;
  /** Seconds until the screen asks again; 0 or missing = an older host. */
  again?: number;
  /** With 'state' and checking: the form hasn't reached the check yet. */
  onTheWay?: boolean;
}

export interface JoinForm {
  over13: boolean;
  /** Two capital letters. */
  country: string;
  found: string;
  hopes: string;
  faceit: string;
  fastcup: string;
}
