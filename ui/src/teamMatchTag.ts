import type { MessageKey } from './i18n/catalog';

/**
 * The tag on a team map in a player's match history (24 Dec 2026).
 *
 * The host calls every team-vs-team map "league", and it moves no rating.
 * Until the new League started that was the old League's queue;
 * since then the team queue is only used for Major matches. The old
 * League's queue closed before 1 January 2027 00:00 UTC (the start of normal
 * season 13, league_season.hpp), so the date tells them apart.
 */
export const NEW_LEAGUE_START = 1798761600; // 1 January 2027 00:00 UTC

export function teamMatchTag(timestamp: number): MessageKey {
  return timestamp > 0 && timestamp < NEW_LEAGUE_START ? 'match.leagueTag' : 'match.majorTag';
}
