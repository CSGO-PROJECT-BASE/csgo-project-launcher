import type { ReactNode } from 'react';

import type { LeagueMatchesPage } from '../bridge/types';
import type { MessageKey } from '../i18n/catalog';

// Small text helpers for the new league's pages (24 Dec 2026), shared by the
// team page's match list and the leaderboard.

export type LeagueRules = NonNullable<LeagueMatchesPage['rules']>;
/** What a host from before 25 Dec 2026 used, for a page without the numbers. */
export const DEFAULT_RULES: LeagueRules = { minRounds: 10, sameFivePerSeason: 2, startMatches: 5, startAverage: 2 };

/**
 * A number or sum inside a sentence, kept left to right so Arabic does not
 * turn "(3 + 10) / (2 + 5)" around.
 */
export function ltr(text: string): ReactNode {
  return <bdi dir="ltr">{text}</bdi>;
}

/** The sentence with {key} replaced by a piece of page (one place only). */
export function fillNode(text: string, key: string, node: ReactNode): ReactNode {
  const at = text.indexOf(key);
  if (at < 0) return text;
  return (
    <>
      {text.slice(0, at)}
      {node}
      {text.slice(at + key.length)}
    </>
  );
}

/** "Score = (points + {start}) / ..." with the season's numbers. */
export function scoreRuleText(t: (key: MessageKey) => string, rules: LeagueRules | undefined): string {
  const r = rules ?? DEFAULT_RULES;
  return t('lg.scoreRule')
    .split('{start}').join(String(r.startMatches * r.startAverage))
    .split('{matches}').join(String(r.startMatches))
    .split('{avg}').join(String(r.startAverage));
}
