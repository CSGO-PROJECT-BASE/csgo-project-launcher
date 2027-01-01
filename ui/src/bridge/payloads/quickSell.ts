/**
 * Quick sell.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

import type { MoneyFormat } from '../../money';
import type { TradeItem } from './trading';

/** One skin in a quick sell quote (10 Oct 2026). Rates are basis points: 3300 = 33%. */
export interface QuickSellLine {
  dbItemId: number;
  /** The card to draw; null when the host's description could not be read. */
  item: TradeItem | null;
  itemName: string;
  /** False when it cannot be quick sold; `reason` says why. */
  ok: boolean;
  reason: string;
  /** The price sheet value, US cents. */
  valueCents: number;
  /** The rate this item gets when the player has not quick sold lately. */
  valueRateBp: number;
  /** The rate actually offered. */
  rateBp: number;
  payoutCents: number;
}

export interface QuickSellQuote {
  available: boolean;
  enabled: boolean;
  /** Sellable ones first, dearest first, then the ones that cannot be sold. */
  items: QuickSellLine[];
  sellableCount: number;
  totalCents: number;
  valueCents: number;
  /** Added on top to the Major prize pool. */
  poolCents: number;
  poolPercent: number;
  maxPercent: number;
  minPercent: number;
  recoveryDays: number;
  /** 1000 = full rate, 0 = worn right down to the lowest rate. */
  freshnessPermille: number;
  freshnessAfterPermille: number;
  /** Epoch seconds when the rate is fully back, 0 when it already is. */
  fullAgainAt: number;
  /** 25 Oct 2026: points a Supporter (or Supporter+) membership adds to the rate. Absent from older hosts. */
  memberBonusPercent?: number;
  walletCents: number;
  now: number;
  money: MoneyFormat;
}

export interface QuickSellResult {
  available: boolean;
  soldDbItemIds: number[];
  soldCount: number;
  totalCents: number;
  poolCents: number;
  freshnessPermille: number;
  walletCents: number;
  message: string;
  money: MoneyFormat;
}

export interface AdminQuickSale {
  saleId: string;
  steamId: string;
  playerName: string;
  itemName: string;
  valueCents: number;
  rateBp: number;
  paidCents: number;
  soldAt: number;
}

export interface AdminQuickSellTotals {
  count: number;
  paidCents: number;
  valueCents: number;
}

export interface AdminQuickSellList {
  available: boolean;
  sales: AdminQuickSale[];
  lastDay: AdminQuickSellTotals;
  lastWeek: AdminQuickSellTotals;
  now: number;
  money: MoneyFormat;
}
