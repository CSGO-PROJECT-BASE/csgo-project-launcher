// The Skin Database page.

import { useCallback, useEffect, useMemo, useState } from 'react';

import type { BridgeStatus, SkinDatabaseProblem, SkinDatabaseQuery, SkinDatabaseRow } from '../bridge/types';
import { useClientStatus } from '../bridge/useBridge';
import { Button } from '../components/Button';
import { useItemInspect } from '../components/itemPreview/useInspect';
import { Panel } from '../components/Panel';
import { Select } from '../components/Select';
import { SkinDetail } from '../components/skinDatabase/SkinDetail';
import { SkinFilterBar } from '../components/skinDatabase/SkinFilterBar';
import { NO_SKIN_FILTERS, filtersFine, skinQuery } from '../components/skinDatabase/skinFilters';
import type { SkinFilters, SkinSort } from '../components/skinDatabase/skinFilters';
import { SkinRows } from '../components/skinDatabase/SkinRows';
import { useGameRunning } from '../components/skinDatabase/useGameRunning';
import { useSkinList } from '../components/skinDatabase/useSkinList';
import type { MessageKey } from '../i18n/catalog';
import { useT } from '../i18n/i18n';
import { useItemImages } from './inventoryImages';
import './SkinDatabase.css';
import { TradeCompose } from './TradeCompose';

const SORTS: { value: SkinSort; label: MessageKey }[] = [
  { value: 'lowfloat', label: 'skindb.sort.lowFloat' },
  { value: 'highfloat', label: 'skindb.sort.highFloat' },
  { value: 'highvalue', label: 'auc.sort.priceDesc' },
  { value: 'lowvalue', label: 'auc.sort.priceAsc' },
  { value: 'newid', label: 'itm.sort.dir.newest' },
  { value: 'oldid', label: 'itm.sort.dir.oldest' },
];

const OFFLINE = { title: 'skindb.offline', detail: 'skindb.offlineHint' } as const;
const PROBLEMS: Record<Exclude<SkinDatabaseProblem, ''>, { title: MessageKey; detail: MessageKey }> = {
  offline: OFFLINE,
  gone: OFFLINE,
  failed: OFFLINE,
  busy: { title: 'skindb.busy', detail: 'skindb.busyHint' },
  not_set_up: { title: 'skindb.notReady', detail: 'skindb.notReadyHint' },
  not_listed: { title: 'skindb.notListed', detail: 'skindb.notListedHint' },
};

/** A search waits for typing to stop before it is sent. */
const TYPING_MS = 350;

// The Skin Database page.
export function SkinDatabase({ status }: { status: BridgeStatus }) {
  const t = useT();
  const playing = useGameRunning();
  const [search, setSearch] = useState('');
  const [sort, setSort] = useState<SkinSort>('lowfloat');
  const [filters, setFilters] = useState<SkinFilters>(NO_SKIN_FILTERS);
  const [query, setQuery] = useState<SkinDatabaseQuery>(() => skinQuery('', 'lowfloat', NO_SKIN_FILTERS));
  const [offerFor, setOfferFor] = useState<SkinDatabaseRow | null>(null);

  // The last good search stays up while a number is half typed.
  useEffect(() => {
    if (!filtersFine(filters)) return undefined;
    const timer = window.setTimeout(() => setQuery(skinQuery(search, sort, filters)), TYPING_MS);
    return () => window.clearTimeout(timer);
  }, [search, sort, filters]);

  const sortOptions = useMemo(() => SORTS.map((entry) => ({ value: entry.value, label: t(entry.label) })), [t]);

  // An offer takes the page's place, as it does on Trades. The search is still there afterwards.
  if (offerFor) {
    return (
      <TradeCompose
        steamId={offerFor.ownerSteamId}
        persona={offerFor.ownerName}
        preselectReceive={[offerFor.dbItemId]}
        onClose={() => setOfferFor(null)}
      />
    );
  }

  return (
    <Panel title={t('nav.skinDatabase')} subtitle={t('skindb.subtitle')} className="skindb">
      <div className="skindb__bar">
        <input
          className="field skindb__search"
          type="text"
          value={search}
          maxLength={100}
          placeholder={t('itm.filter.search')}
          aria-label={t('itm.filter.search')}
          spellCheck={false}
          autoComplete="off"
          onChange={(event) => setSearch(event.target.value)}
        />
        <Select
          aria-label={t('itm.sort.by')}
          value={sort}
          options={sortOptions}
          onChange={(value) => setSort(value as SkinSort)}
          className="skindb__sort"
        />
      </div>
      <SkinFilterBar filters={filters} onChange={setFilters} />
      {playing ? (
        <div className="empty-state skindb__message" role="status">
          <p className="empty-state__title">{t('skindb.resting')}</p>
          <p className="empty-state__detail">{t('skindb.restingHint')}</p>
        </div>
      ) : (
        // A new search starts the list again from the top.
        <SkinResults key={JSON.stringify(query)} query={query} status={status} onOffer={setOfferFor} />
      )}
    </Panel>
  );
}

/** The rows and what opens from them. Taken away whole while the game runs, pictures and all. */
function SkinResults({
  query,
  status,
  onOffer,
}: {
  query: SkinDatabaseQuery;
  status: BridgeStatus;
  onOffer: (skin: SkinDatabaseRow) => void;
}) {
  const t = useT();
  const { client } = useClientStatus(status);
  const { total, problem, pricesUnavailable, skinAt, show, retry } = useSkinList(query);
  const { images, request } = useItemImages();
  const { inspect, element } = useItemInspect();
  const [open, setOpen] = useState<SkinDatabaseRow | null>(null);
  const close = useCallback(() => setOpen(null), []);

  const words = problem === '' ? null : PROBLEMS[problem];
  const byValue = query.sort === 'highvalue' || query.sort === 'lowvalue';

  return (
    <>
      {words && (
        <div className={total === null ? 'empty-state skindb__message' : 'skindb__strip'} role="alert">
          <p className="empty-state__title">{t(words.title)}</p>
          <p className="empty-state__detail">{t(words.detail)}</p>
          <div className="empty-state__actions">
            <Button onClick={retry}>{t('common.retry')}</Button>
          </div>
        </div>
      )}
      {!words && total === null && (
        <p className="row__meta skindb__message" role="status">
          {t('skindb.loading')}
        </p>
      )}
      {byValue && pricesUnavailable && <p className="notice notice--warning">{t('skindb.noPrices')}</p>}
      {total === 0 && (
        <div className="empty-state skindb__message">
          <p className="empty-state__title">{t('skindb.nothingFound')}</p>
          <p className="empty-state__detail">{t('skindb.nothingFoundHint')}</p>
        </div>
      )}
      {total !== null && total > 0 && (
        <SkinRows total={total} skinAt={skinAt} onShow={show} onOpen={setOpen} images={images} request={request} />
      )}
      {open && !element && (
        <SkinDetail
          skin={open}
          mine={client?.steamId64 !== undefined && open.ownerSteamId === client.steamId64}
          images={images}
          request={request}
          onInspect={() => inspect(open)}
          onOffer={() => onOffer(open)}
          onClose={close}
        />
      )}
      {element}
    </>
  );
}
