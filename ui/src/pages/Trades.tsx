// The Trades page's frame.

import { TradeCenter } from './TradeCenter';
import type { BridgeStatus } from '../bridge/types';

interface TradesProps {
  status: BridgeStatus;
  /** The offer to scroll to, when the player arrived from a notification. */
  focusTradeId?: string;
}

/**
 * Trades, as a destination.
 *
 * The Trade Center used to be the last panel on the Friends page, below the
 * search box, the roster and the sent-requests list. That made sense while
 * trading was a thing you did WITH a friend you were already looking at, and
 * stopped making sense the moment the card itself started saying that trading
 * does not need friendship at all.
 *
 * It also had nowhere to send anybody. A trade notification's View button has
 * to open a trade, and "the Friends page, keep scrolling" is not an address --
 * so the offer the player pressed View on was, in the shipped launcher, a
 * button that opened the counterparty's PROFILE instead. A page of its own is
 * what makes that button able to do what it says.
 *
 * Thin on purpose: this is a route, and TradeCenter is the screen. An offer
 * can be started from the New trade tab here (search any player by name, or
 * pick a friend -- 8 Oct 2026), as well as from a player row on Friends or a
 * profile. The page sits in the sidebar's Skins group with Inventory and Shop.
 */
export function Trades({ status, focusTradeId }: TradesProps) {
  return <TradeCenter status={status} focusTradeId={focusTradeId} />;
}
