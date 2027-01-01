import { createContext, useContext } from 'react';

/**
 * Opening a trade offer, from anywhere.
 *
 * The sibling of profileNav, and a context for the same reason: "click a
 * thing, see the trade" is a property of the whole client rather than of one
 * component. Today only the notification bell uses it; a trade mentioned in a
 * future news item or mission would use the same call.
 *
 * `tradeId` is optional. Called with one, the Trades page scrolls that offer
 * into view and marks it; called without, it is simply "show me my trades".
 * A trade that has since been accepted or withdrawn is not an error -- the
 * page shows the list it has and nothing is highlighted, which is the honest
 * answer to "look at an offer that is no longer there".
 */
export interface TradeNav {
  openTrade: (tradeId?: string) => void;
}

const noop: TradeNav = {
  // Inert rather than throwing, exactly as profileNav's default is: a
  // component rendered outside the shell should render, and a dead link is a
  // visible bug where an exception is a blank window.
  openTrade: () => {},
};

export const TradeNavContext = createContext<TradeNav>(noop);

export function useTradeNav(): TradeNav {
  return useContext(TradeNavContext);
}
