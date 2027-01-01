/**
 * The auction house.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

import type { MoneyFormat } from '../../money';
import type { TradeItem } from './trading';

export type AuctionStatus = 'open' | 'settling' | 'settled' | 'returned' | 'cancelled' | 'failed';

/** One listing as the host describes it; `item` is the trade-screen card of what is for sale. */
export interface Auction {
  auctionId: string;
  sellerSteamId: string;
  sellerName: string;
  item: TradeItem | null;
  itemName: string;
  startCents: number;
  /** 0 = no bid yet. */
  currentCents: number;
  /** The least the next bid may be. */
  minNextBidCents: number;
  /** Buy Now price (4 Nov 2026); 0 = none. Absent from an older host. */
  buyNowCents?: number;
  /** Buy Now can still be pressed: open, and the bidding has not reached it. */
  buyNowOpen?: boolean;
  highBidderSteamId: string;
  highBidderName: string;
  bidCount: number;
  createdAt: number;
  endsAt: number;
  originalEndsAt: number;
  extensions: number;
  status: AuctionStatus;
  settledAt: number;
  saleCents: number;
  sellerNetCents: number;
  taxCents: number;
  poolCents: number;
  cancelReason: string;
  isSeller: boolean;
  isHighBidder: boolean;
  /** auction/get only: the viewer has bid on it at some point. */
  hasBid?: boolean;
  /**
   * Float rank (12 Oct 2026): 1 is the lowest float of this exact skin across
   * every copy on the host, the same rule as the inventory's float medals.
   * 1-3 put a medal on the card. Absent for anything that is not a skin with
   * a float, and from an older host.
   */
  floatRank?: number;
  /** How many copies of the skin the rank was out of, this one included. */
  floatRankOf?: number;
}

export interface AuctionBid {
  bidId: string;
  bidderSteamId: string;
  bidderName: string;
  amountCents: number;
  placedAt: number;
  status: 'high' | 'outbid' | 'raised' | 'won' | 'refunded';
}

export interface AuctionFeatures {
  available: boolean;
  enabled: boolean;
  /** The tax THIS player pays (25 Oct 2026: lower for Supporter and Supporter+). */
  taxPercent: number;
  /** The share of THIS player's sale that goes to the Major pool, one decimal place. */
  poolPercent: number;
  /** What everyone without a membership pays. Absent from older hosts. */
  houseTaxPercent?: number;
  /** 0 none, 1 Supporter, 2 Supporter+. Absent from older hosts. */
  memberTier?: number;
  /** Points a membership adds to quick sell rates. */
  quickSellBonusPercent?: number;
  durationsMinutes: number[];
  minStartCents: number;
  maxStartCents: number;
  /** 4 Nov 2026: this host takes a Buy Now price on a listing. Absent from an older host. */
  buyNow?: boolean;
  maxBuyNowCents?: number;
  maxOpen: number;
  snipeWindowSeconds: number;
  snipeExtendSeconds: number;
  wonTradeLockDays: number;
  /** Quick sell (10 Oct 2026). Absent from a host before it. */
  quickSellEnabled?: boolean;
  quickSellPoolPercent?: number;
  isAdmin: boolean;
  walletCents: number;
  openCount: number;
  /** -1 when the host cannot read it. */
  poolCents: number;
  now: number;
  money: MoneyFormat;
}

export interface AuctionPage {
  available: boolean;
  auctions: Auction[];
  total: number;
  page: number;
  pageSize: number;
  now: number;
  money: MoneyFormat;
}

export interface AuctionDetail {
  available: boolean;
  auction: Auction;
  bids: AuctionBid[];
  walletCents: number;
  now: number;
  money: MoneyFormat;
}

export interface AuctionMine {
  available: boolean;
  /** Open listings and the last week's outcomes. */
  listings: Auction[];
  /** Auctions the player has bid on: open ones and the last week's outcomes. */
  bids: Auction[];
  /** Money held by bids the player currently leads. */
  heldCents: number;
  /** Open auctions where somebody has outbid the player. */
  outbidAuctionIds: string[];
  walletCents: number;
  openCount: number;
  maxOpen: number;
  now: number;
  money: MoneyFormat;
}

export interface AdminAuctionConfigKey {
  key: string;
  kind: 'bool' | 'int' | 'text';
  value: string;
  defaultValue: string;
  min: number;
  max: number;
  group: string;
  description: string;
}
