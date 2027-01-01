import type { QuickOpenInstaRules } from './bridge/types';

/**
 * The price limit of selling by itself when opening cases (29 Dec 2026).
 *
 * "1,250" pasted into the empty box was refused as unclear, but the rule kept
 * its old limit of 0, which means no limit at all: dear skins were sold too.
 * While the amount is unclear nothing is sold by itself.
 */

/** The rules after the limit box changed; `limit` is null when the amount is unclear. */
export function withTypedLimit(rules: QuickOpenInstaRules, limit: number | null): QuickOpenInstaRules {
  return limit === null ? { ...rules, priceUnclear: true } : { ...rules, maxPrice: limit, priceUnclear: false };
}

/** What goes to the launcher when the opening starts. */
export function rulesToSend(rules: QuickOpenInstaRules): QuickOpenInstaRules {
  const { priceUnclear, ...sent } = rules;
  return { ...sent, enabled: sent.enabled && !priceUnclear };
}
