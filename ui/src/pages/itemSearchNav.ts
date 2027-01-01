import { createContext, useContext } from 'react';

/**
 * Opening the auction house or your inventory already searching for a skin,
 * from anywhere (19 Dec 2026, first used by the Skin Database). The sibling of
 * profileNav and tradeNav.
 */
export interface ItemSearchNav {
  findInAuctions: (name: string) => void;
  findInInventory: (name: string) => void;
}

const noop: ItemSearchNav = { findInAuctions: () => {}, findInInventory: () => {} };

export const ItemSearchNavContext = createContext<ItemSearchNav>(noop);

export function useItemSearchNav(): ItemSearchNav {
  return useContext(ItemSearchNavContext);
}
