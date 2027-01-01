/**
 * The host's refusal of a banned account, taken apart for the ban screen
 * (30 Dec 2026).
 *
 *     You are banned from this community's launcher: <reason> (permanent)
 *     You are banned from this community's launcher: <reason> (until 2026-10-11 18:00 UTC)
 *
 * The host answers this to every question of a banned account, also to "where
 * is my sign-up" (auth/invite-state), before there is any account here. The
 * same reading in C++, for a refused sign-in: auth/state in
 * src/bridge/sign_in_commands.cpp. The words: format_ban_message in
 * inventory_manager_internal.hpp.
 */
export interface BanNotice {
  /** False: only that there is a ban, so the screen leaves the reason and the end out. */
  known: boolean;
  /** As staff wrote it; may be empty. */
  reason: string;
  /** "2026-10-11 18:00 UTC", or "" for a permanent ban. */
  until: string;
}

const MARK = 'You are banned';

/** A ban the join screen was told of without its reason. */
export const BAN_WITHOUT_WORDS: BanNotice = { known: false, reason: '', until: '' };

/** Null when the message is not about a ban. */
export function readBan(message: string): BanNotice | null {
  if (!message.startsWith(MARK)) return null;
  const colon = message.indexOf(': ');
  const rest = colon < 0 ? message : message.slice(colon + 2);
  const permanent = ' (permanent)';
  if (rest.endsWith(permanent)) {
    return { known: true, reason: rest.slice(0, -permanent.length), until: '' };
  }
  const mark = ' (until ';
  const open = rest.lastIndexOf(mark);
  if (open >= 0 && rest.endsWith(')')) {
    return { known: true, reason: rest.slice(0, open), until: rest.slice(open + mark.length, -1) };
  }
  return { known: true, reason: rest, until: '' };
}
