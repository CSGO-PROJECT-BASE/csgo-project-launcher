/**
 * What an `auction.update` says moved (22 Oct 2026): the host sends a scope
 * -- "pool", "config", "listed", "bid", "cancelled", "returned", "settled" --
 * and the launcher passes it on. Empty from an older launcher, which every
 * reader treats as "anything may have changed".
 */
export function auctionScope(payload: unknown): string {
  if (payload && typeof payload === 'object' && 'scope' in payload) {
    const scope = (payload as { scope?: unknown }).scope;
    return typeof scope === 'string' ? scope : '';
  }
  return '';
}

/** The auction id an `auction.update` is about, or '' for none / unknown. */
export function auctionIdOf(payload: unknown): string {
  if (payload && typeof payload === 'object' && 'auctionId' in payload) {
    const id = (payload as { auctionId?: unknown }).auctionId;
    return typeof id === 'string' ? id : '';
  }
  return '';
}

/** Only the prize pool or the rules moved: no listing, bid or outcome did. */
export function onlyPoolOrRules(payload: unknown): boolean {
  const scope = auctionScope(payload);
  return scope === 'pool' || scope === 'config';
}
