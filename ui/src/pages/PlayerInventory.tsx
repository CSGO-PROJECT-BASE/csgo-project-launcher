import { useEffect, useMemo, useState } from 'react';

import { Button } from '../components/Button';
import { ItemCard, cardArtKeys, formatCents } from '../components/ItemCard';
import { ItemFilterBar } from '../components/ItemFilterBar';
import { canInspectItem, useItemInspect } from '../components/itemPreview/useInspect';
import { Panel } from '../components/Panel';
import { useProfile } from '../bridge/useBridge';
import type { BridgeStatus } from '../bridge/types';
import { useItemImages } from './inventoryImages';
import { DEFAULT_ITEM_FILTERS, applyItemFilters } from './itemFilters';
import type { ItemFilters } from './itemFilters';
import { useProfileNav } from './profileNav';
import { TradeCompose } from './TradeCompose';
import { useT } from '../i18n/i18n';
import './PlayerInventory.css';

/**
 * A player's whole inventory, on its own page (M39, 2026-09-11).
 *
 * The profile shows the showcase -- the eight items its owner chose -- and
 * this is where "see everything" goes. Read-only: somebody else's backpack is
 * a record, and the one action there is on it, offering a trade, is the
 * button at the top. Your own inventory opens here too when you follow the
 * link from your own profile; the working copy with lock, equip and delete is
 * still the Inventory page in the sidebar.
 */
interface PlayerInventoryProps {
  status: BridgeStatus;
  steamId: string;
  persona?: string;
}

const PAGE_SIZE = 48;

// Another player's inventory.
export function PlayerInventory({ status, steamId, persona }: PlayerInventoryProps) {
  const t = useT();
  const { profile, loading, error } = useProfile(status, steamId);
  const { openProfile } = useProfileNav();
  const { images, request } = useItemImages();
  const { inspect, element: inspector } = useItemInspect();
  const [filters, setFilters] = useState<ItemFilters>(DEFAULT_ITEM_FILTERS);
  const [page, setPage] = useState(0);
  const [trading, setTrading] = useState(false);

  const items = useMemo(() => profile?.inventory.items ?? [], [profile]);
  const shown = useMemo(() => applyItemFilters(items, filters), [items, filters]);
  const pageCount = Math.max(1, Math.ceil(shown.length / PAGE_SIZE));
  const currentPage = Math.min(page, pageCount - 1);
  const visible = useMemo(
    () => shown.slice(currentPage * PAGE_SIZE, currentPage * PAGE_SIZE + PAGE_SIZE),
    [shown, currentPage],
  );
  // A new narrowing is a new list; start it at the top.
  useEffect(() => setPage(0), [filters]);
  useEffect(() => {
    request(visible.flatMap(cardArtKeys));
  }, [visible, request]);

  const name = profile?.persona || persona || steamId;
  const value = items.reduce((sum, item) => sum + (item.priceCents ?? 0) + (item.storedValueCents ?? 0), 0);

  if (trading && profile) {
    return <TradeCompose steamId={profile.steamId} persona={name} onClose={() => setTrading(false)} />;
  }

  return (
    <div className="pinv">
      <Panel
        title={profile?.isOwn ? t('prf.inv.yours') : t('prf.inv.theirs').replace('{name}', name)}
        subtitle={
          profile?.inventory.known
            ? `${t('prf.inv.count').replace('{n}', String(items.length))}${
                value > 0
                  ? ` · ${t('prf.inv.priced').replace('{value}', formatCents(value, profile?.inventory.money))}`
                  : ''
              }${shown.length !== items.length ? ` · ${t('prf.inv.shown').replace('{n}', String(shown.length))}` : ''}`
            : undefined
        }
        actions={
          <span className="pinv__actions">
            <Button onClick={() => openProfile(steamId, name)}>{t('prf.inv.back')}</Button>
            {profile && !profile.isOwn && <Button onClick={() => setTrading(true)}>{t('prf.trade')}</Button>}
          </span>
        }
      >
        <ItemFilterBar value={filters} onChange={setFilters} placeholder={t('prf.inv.search').replace('{name}', name)} />

        {!profile || !profile.inventory.known ? (
          <p className="empty-state__detail">
            {error ?? profile?.inventory.error ?? (loading ? t('prf.inv.loading') : t('prf.inv.unavailable'))}
          </p>
        ) : items.length === 0 ? (
          <p className="empty-state__detail">{t('prf.inv.empty')}</p>
        ) : shown.length === 0 ? (
          <p className="empty-state__detail">{t('prf.noMatches')}</p>
        ) : (
          <>
            <div className="pinv__grid card-grid">
              {visible.map((item) => (
                <ItemCard
                  key={item.dbItemId}
                  item={item}
                  images={images}
                  onInspect={canInspectItem(item) ? () => inspect(item) : undefined}
                />
              ))}
            </div>
            {pageCount > 1 && (
              <div className="pager">
                <Button disabled={currentPage === 0} onClick={() => setPage(currentPage - 1)}>
                  {t('prf.prev')}
                </Button>
                <Button disabled={currentPage >= pageCount - 1} onClick={() => setPage(currentPage + 1)}>
                  {t('prf.next')}
                </Button>
                <span className="pager__label">
                  {t('prf.page').replace('{page}', String(currentPage + 1)).replace('{count}', String(pageCount))}
                </span>
              </div>
            )}
          </>
        )}
      </Panel>
      {inspector}
    </div>
  );
}
