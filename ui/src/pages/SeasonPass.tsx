import { useCallback, useEffect, useMemo, useRef, useState } from 'react';

import { Button } from '../components/Button';
import { Panel } from '../components/Panel';
import { ItemCard, rarityClass } from '../components/ItemCard';
import { bridge } from '../bridge/bridge';
import type { BridgeStatus, PassTier, PassView, TradeItem } from '../bridge/types';
import { useI18n } from '../i18n/i18n';
import { useItemImages } from './inventoryImages';
import './SeasonPass.css';

/**
 * The Season Pass (6 Nov 2026): the player's reward track.
 *
 * Every five Stars earned from missions unlocks the next of twenty drops; a
 * hundred Stars is a lap, and then the track starts again with freshly
 * rolled cases -- so no two players' laps look alike, and later tiers stay
 * dearer (the cases roll from price bands). Nothing is given on unlock: an
 * unlocked tier shows Claim, a claimed one a tick, and the drops of a lap
 * left unclaimed when it ends are claimed for the player.
 *
 * NOTHING HERE DECIDES ANYTHING. Stars, laps, which cases, what a claim
 * gives -- all of it is the host's (season_pass.hpp has the rules;
 * src/inventory_pass.cpp the conversation). This page draws `pass/state`
 * and sends a tier number back with `pass/claim`.
 *
 * THE HOST DOES NOT HAVE THE PASS YET. Until it does, the page says so --
 * calmly, not as an error -- and an admin's launcher can preview the track
 * from a Stars slider (`pass/state` with `preview: true`), so the page can
 * be seen and judged now and wired up later with nothing to redraw.
 */

interface SeasonPassProps {
  status: BridgeStatus;
  /** Admin build + whitelisted (App.tsx): allows the preview while the host has no pass. */
  admin?: boolean;
}

/** The page's key for one press of Claim (see pass/claim's requestKey). */
function newRequestKey(): string {
  const bytes = new Uint8Array(16);
  crypto.getRandomValues(bytes);
  return Array.from(bytes, (b) => b.toString(16).padStart(2, '0')).join('');
}

/** A star, drawn once, for the Stars tiers and the header. */
function Star({ className }: { className?: string }) {
  return (
    <svg className={className} viewBox="0 0 24 24" aria-hidden="true" focusable="false">
      <path
        fill="currentColor"
        d="M12 2.5l2.9 6.1 6.7.8-4.9 4.6 1.3 6.6L12 17.3l-6 3.3 1.3-6.6L2.4 9.4l6.7-.8z"
      />
    </svg>
  );
}

/** Three fanned cards: a drop from a collection, tinted the drop's rarity. */
function Collection({ className }: { className?: string }) {
  return (
    <svg className={className} viewBox="0 0 48 36" aria-hidden="true" focusable="false">
      <g fill="currentColor">
        <rect x="4" y="9" width="22" height="26" rx="2.5" transform="rotate(-12 15 22)" opacity="0.45" />
        <rect x="13" y="6" width="22" height="26" rx="2.5" opacity="0.7" />
        <rect x="22" y="9" width="22" height="26" rx="2.5" transform="rotate(12 33 22)" />
      </g>
    </svg>
  );
}

/** The twenty-segment bar: one segment per tier, filled as far as the Stars go. */
function TrackBar({ view }: { view: PassView }) {
  const tiers = view.tiers ?? [];
  const lapEarned = view.lapEarned ?? 0;
  const perTier = view.perTier;
  return (
    <div
      className="pass-bar"
      role="progressbar"
      aria-valuemin={0}
      aria-valuemax={view.perLap}
      aria-valuenow={lapEarned}
      aria-label={`${lapEarned} / ${view.perLap}`}
    >
      {tiers.map((tier) => {
        // How much of this tier's five Stars is earned: full, part, or none.
        const into = Math.max(0, Math.min(perTier, lapEarned - (tier.stars - perTier)));
        const fill = into / perTier;
        return (
          <span
            key={tier.tier}
            className={`pass-bar__seg${tier.milestone ? ' pass-bar__seg--milestone' : ''}${fill >= 1 ? ' pass-bar__seg--full' : ''}`}
          >
            <span className="pass-bar__fill" style={{ width: `${Math.round(fill * 100)}%` }} />
          </span>
        );
      })}
    </div>
  );
}

/** What a tier drops, in words. */
function useTierWords() {
  const { t, number } = useI18n();
  return useCallback(
    (tier: PassTier) => {
      switch (tier.kind) {
        case 'cases':
          return tier.caseName
            ? t('pass.kind.cases').replace('{count}', number(tier.count ?? 0)).replace('{name}', tier.caseName)
            : t('pass.kind.casesUnknown').replace('{count}', number(tier.count ?? 0));
        case 'stars':
          return t('pass.kind.stars').replace('{n}', number(tier.count ?? 0));
        case 'classified':
          return t('pass.kind.classified');
        case 'covert':
          return t('pass.kind.covert');
        default:
          // Two skins on the new track's tiers 5, 12 and 18 (20 Dec 2026).
          return (tier.count ?? 1) > 1
            ? t('pass.kind.collectionMany').replace('{count}', number(tier.count ?? 0))
            : t('pass.kind.collection');
      }
    },
    [t, number],
  );
}

function TierCard({
  tier,
  image,
  busy,
  onClaim,
}: {
  tier: PassTier;
  image: string | undefined;
  busy: boolean;
  onClaim: (tier: PassTier) => void;
}) {
  const { t, number, count } = useI18n();
  const words = useTierWords();
  const rarity = tier.kind === 'classified' ? 'classified' : tier.kind === 'covert' ? 'covert' : tier.kind === 'cases' ? rarityClass(tier.rarity ?? '') : 'accent';
  const detail =
    tier.kind === 'cases'
      ? tier.value && (tier.valueCents ?? 0) > 0
        ? t('pass.detail.cases').replace('{value}', tier.value)
        : t('pass.detail.casesUnpriced')
      : tier.kind === 'stars'
        ? t('pass.detail.stars')
        : tier.kind === 'classified'
          ? t('pass.detail.classified')
          : tier.kind === 'covert'
            ? t('pass.detail.covert')
            : (tier.count ?? 1) > 1
              ? t('pass.detail.collectionMany').replace('{count}', number(tier.count ?? 0))
              : t('pass.detail.collection');
  return (
    <article
      className={`pass-tier pass-tier--${tier.state}${tier.milestone ? ' pass-tier--milestone' : ''} pass-tier--${rarity}`}
      aria-label={`${t('pass.tier').replace('{n}', number(tier.tier))}: ${words(tier)}`}
    >
      <header className="pass-tier__head">
        <span className="overline pass-tier__number">{t('pass.tier').replace('{n}', number(tier.tier))}</span>
        <span className="pass-tier__stars">
          <Star className="pass-tier__star-glyph" /> {number(tier.stars)}
        </span>
      </header>

      <div className="pass-tier__art">
        {tier.kind === 'cases' && (
          <>
            {image ? <img src={image} alt="" /> : <span className="pass-tier__art-blank" />}
            <span className="pass-tier__count">&times;{number(tier.count ?? 0)}</span>
          </>
        )}
        {tier.kind === 'stars' && <Star className="pass-tier__glyph pass-tier__glyph--stars" />}
        {(tier.kind === 'collection' || tier.kind === 'classified' || tier.kind === 'covert') && (
          <Collection className="pass-tier__glyph pass-tier__glyph--collection" />
        )}
        {tier.kind === 'collection' && (tier.count ?? 1) > 1 && (
          <span className="pass-tier__count">&times;{number(tier.count ?? 0)}</span>
        )}
        {tier.milestone && <span className="pass-tier__milestone">{t('pass.milestone')}</span>}
      </div>

      <p className="pass-tier__name" title={words(tier)}>{words(tier)}</p>
      <p className="pass-tier__detail">{detail}</p>

      <footer className="pass-tier__foot">
        {tier.state === 'claimable' && (
          <Button variant="primary" className="pass-tier__claim" disabled={busy} onClick={() => onClaim(tier)}>
            {busy ? t('pass.claiming') : t('pass.claim')}
          </Button>
        )}
        {tier.state === 'claimed' && (
          <span className="pass-tier__claimed">
            <span aria-hidden="true">✓</span> {t('pass.claimed')}
          </span>
        )}
        {tier.state === 'locked' && (
          <span className="pass-tier__locked">
            {count('pass.locked', tier.starsToGo).replace('{n}', number(tier.starsToGo))}
          </span>
        )}
      </footer>
    </article>
  );
}

export function SeasonPass({ status, admin = false }: SeasonPassProps) {
  const { t, number, count } = useI18n();
  const [view, setView] = useState<PassView | null>(null);
  const [error, setError] = useState<string | null>(null);
  // The preview (an admin's launcher, while the host has no pass): on or
  // off, and the Stars the track is drawn from.
  const [preview, setPreview] = useState(false);
  const [previewEarned, setPreviewEarned] = useState(37);
  const [busy, setBusy] = useState<ReadonlySet<number>>(new Set());
  const [claimingAll, setClaimingAll] = useState(false);
  const [notice, setNotice] = useState<string | null>(null);
  // What the last claims gave, newest first, drawn as cards under the header.
  const [given, setGiven] = useState<TradeItem[]>([]);
  const { images, request } = useItemImages();
  // One request key per press of Claim per tier, kept while the tier is
  // still claimable, so a retry after a lost answer is the same claim.
  const keys = useRef<Map<number, string>>(new Map());
  const loadOrder = useRef({ started: 0, shown: 0 });

  const load = useCallback(() => {
    loadOrder.current.started += 1;
    const ticket = loadOrder.current.started;
    const params = preview ? { preview: true, previewEarned } : undefined;
    bridge
      .invoke('pass/state', params)
      .then((result) => {
        if (ticket < loadOrder.current.shown) return;
        loadOrder.current.shown = ticket;
        setView(result);
        setError(null);
      })
      .catch((reason: unknown) => {
        if (ticket < loadOrder.current.shown) return;
        setError(reason instanceof Error ? reason.message : String(reason));
      });
  }, [preview, previewEarned]);

  useEffect(() => {
    if (status !== 'ready') return undefined;
    load();
    // A mission claim pays Stars, a match result may complete one: the
    // track is read again on both, and when the account changes.
    //
    // Not while the page is hidden behind a game (10 Nov 2026), the same
    // rule as the rest of the launcher (useBridge.ts, whenShown): a match's
    // drops send a run of inventory notices, and each one used to read the
    // whole track again on a page nobody could see. A notice that arrives
    // while hidden only marks a read as due, and that one read runs the
    // moment the page is shown again.
    let due = false;
    const readWhenShown = () => {
      if (document.visibilityState === 'hidden') {
        due = true;
        return;
      }
      load();
    };
    const onShow = () => {
      if (document.visibilityState === 'hidden' || !due) return;
      due = false;
      load();
    };
    document.addEventListener('visibilitychange', onShow);
    const stops = [
      bridge.on('missions.changed', readWhenShown),
      bridge.on('inventory.changed', readWhenShown),
      bridge.on('auth.changed', readWhenShown),
    ];
    return () => {
      for (const stop of stops) stop();
      document.removeEventListener('visibilitychange', onShow);
    };
  }, [status, load]);

  // The cases' pictures, for the tiers that have one.
  const artKeys = useMemo(
    () => (view?.tiers ?? []).map((tier) => tier.artKey ?? '').filter((key) => key !== ''),
    [view],
  );
  useEffect(() => {
    if (artKeys.length > 0) request(artKeys);
  }, [artKeys, request]);
  useEffect(() => {
    const keysOfGiven = given.map((item) => item.artKey).filter((key) => key !== '');
    if (keysOfGiven.length > 0) request(keysOfGiven);
  }, [given, request]);

  // Claims a step of the pass.
  const claim = useCallback(
    (tier: PassTier) => {
      if (view?.preview) {
        setNotice(t('pass.previewNoClaim'));
        return;
      }
      let key = keys.current.get(tier.tier);
      if (!key) {
        key = newRequestKey();
        keys.current.set(tier.tier, key);
      }
      setBusy((previous) => new Set(previous).add(tier.tier));
      setNotice(null);
      return bridge
        .invoke('pass/claim', { tier: tier.tier, requestKey: key })
        .then((result) => {
          keys.current.delete(tier.tier);
          setNotice(result.message);
          if (result.items.length > 0) {
            setGiven((previous) => [...result.items, ...previous].slice(0, 12));
          }
          load();
        })
        .catch((reason: unknown) => {
          setNotice(reason instanceof Error ? reason.message : String(reason));
          // A claim refused as already claimed means the track is stale.
          load();
        })
        .finally(() => {
          setBusy((previous) => {
            const next = new Set(previous);
            next.delete(tier.tier);
            return next;
          });
        });
    },
    [view, load, t],
  );

  // Claim all: one claim after another, in tier order, stopping at the
  // first refusal (its reason stays on screen).
  const claimAll = useCallback(async () => {
    if (!view?.tiers || claimingAll) return;
    if (view.preview) {
      setNotice(t('pass.previewNoClaim'));
      return;
    }
    setClaimingAll(true);
    try {
      for (const tier of view.tiers) {
        if (tier.state !== 'claimable') continue;
        let key = keys.current.get(tier.tier);
        if (!key) {
          key = newRequestKey();
          keys.current.set(tier.tier, key);
        }
        setBusy((previous) => new Set(previous).add(tier.tier));
        try {
          const result = await bridge.invoke('pass/claim', { tier: tier.tier, requestKey: key });
          keys.current.delete(tier.tier);
          setNotice(result.message);
          if (result.items.length > 0) {
            setGiven((previous) => [...result.items, ...previous].slice(0, 12));
          }
        } catch (reason: unknown) {
          setNotice(reason instanceof Error ? reason.message : String(reason));
          break;
        } finally {
          setBusy((previous) => {
            const next = new Set(previous);
            next.delete(tier.tier);
            return next;
          });
        }
      }
    } finally {
      setClaimingAll(false);
      load();
    }
  }, [view, claimingAll, load, t]);

  const words = useTierWords();

  if (status !== 'ready') {
    return (
      <Panel title={t('nav.pass')}>
        <div className="empty-state">
          <p className="overline empty-state__title">{t('itm.common.notConnected')}</p>
          <p className="empty-state__detail">{t('pass.notConnectedDetail')}</p>
        </div>
      </Panel>
    );
  }
  if (error !== null) {
    return (
      <Panel title={t('nav.pass')}>
        <div className="empty-state">
          <p className="overline empty-state__title">{t('pass.unavailable')}</p>
          <p className="empty-state__detail">{error}</p>
        </div>
      </Panel>
    );
  }
  if (view === null) {
    return (
      <Panel title={t('nav.pass')}>
        <div className="empty-state">
          <p className="overline empty-state__title">{t('common.loading')}</p>
          <p className="empty-state__detail">{t('pass.reading')}</p>
        </div>
      </Panel>
    );
  }
  if (!view.signedIn) {
    return (
      <Panel title={t('nav.pass')}>
        <div className="empty-state">
          <p className="overline empty-state__title">{t('itm.common.notSignedIn')}</p>
          <p className="empty-state__detail">{t('pass.signInDetail')}</p>
        </div>
      </Panel>
    );
  }
  if (!view.available) {
    return (
      <Panel title={t('nav.pass')} subtitle={t('pass.subtitle')}>
        <div className="empty-state">
          <p className="overline empty-state__title">{view.notLive ? t('pass.notLive') : t('pass.unavailable')}</p>
          <p className="empty-state__detail">{view.notLive ? t('pass.notLiveDetail') : view.reason}</p>
          {/* An admin can look at the track before the host has it. */}
          {admin && view.notLive && (
            <Button className="pass__preview-button" onClick={() => setPreview(true)}>
              Preview the track
            </Button>
          )}
        </div>
      </Panel>
    );
  }

  const tiers = view.tiers ?? [];
  const nextTier = view.nextDrop ? tiers.find((tier) => tier.tier === view.nextDrop?.tier) : undefined;
  const claimable = view.claimable ?? 0;

  return (
    <>
      <Panel
        title={t('nav.pass')}
        subtitle={t('pass.subtitle')}
        actions={
          <span className="pass__balance" title={t('pass.balanceHint')}>
            <Star className="pass__balance-star" /> {count('pass.balance', view.balance ?? 0).replace('{n}', number(view.balance ?? 0))}
          </span>
        }
      >
        {view.preview && (
          <div className="pass__preview">
            <p className="pass__preview-note">Preview — the host does not have the pass yet. Nothing here can be claimed.</p>
            <label className="pass__preview-slider">
              <span>Stars earned</span>
              <input
                type="range"
                min={0}
                max={260}
                step={1}
                value={previewEarned}
                onChange={(event) => setPreviewEarned(Number(event.target.value))}
              />
              <output>{previewEarned}</output>
            </label>
            <Button onClick={() => setPreview(false)}>Leave preview</Button>
          </div>
        )}

        <div className="pass__summary">
          <div className="pass__lap">
            <span className="pass__lap-number">{t('pass.lap').replace('{n}', number(view.lap ?? 1))}</span>
            <span className="pass__lap-tier">
              {t('pass.tierOf').replace('{tier}', number(view.tierUnlocked ?? 0)).replace('{total}', number(view.tierCount))}
            </span>
          </div>
          <div className="pass__progress">
            <TrackBar view={view} />
            <p className="pass__progress-text">
              <span>
                {t('pass.starsThisLap').replace('{earned}', number(view.lapEarned ?? 0)).replace('{total}', number(view.perLap))}
              </span>
              {view.nextDrop && nextTier && (
                <span className="pass__next">
                  {(view.nextDrop.starsToGo === 1 ? t('pass.nextDropOne') : t('pass.nextDrop'))
                    .replace('{n}', number(view.nextDrop.starsToGo))
                    .replace('{name}', words(nextTier))}
                </span>
              )}
            </p>
          </div>
          <div className="pass__claims">
            {claimable > 0 ? (
              <>
                <span className="pass__to-claim">{t('pass.toClaim').replace('{n}', number(claimable))}</span>
                {claimable > 1 && (
                  <Button variant="primary" className="btn--hero" disabled={claimingAll || busy.size > 0} onClick={() => void claimAll()}>
                    {claimingAll ? t('pass.claiming') : t('pass.claimAll')}
                  </Button>
                )}
              </>
            ) : (
              <span className="pass__to-claim pass__to-claim--none">{t('pass.nothingToClaim')}</span>
            )}
          </div>
        </div>
        {notice && <p className="notice">{notice}</p>}
        <p className="pass__fine">{t('pass.autoClaim')}</p>

        {given.length > 0 && (
          <section className="pass__given">
            <h3 className="pass__given-title">{t('pass.got')}</h3>
            <div className="pass__given-grid">
              {given.map((item, index) => (
                <ItemCard key={`${item.dbItemId}-${index}`} item={{ ...item, stickers: item.stickers ?? [], priceKnown: item.priceKnown ?? false }} images={images} variant="compact" />
              ))}
            </div>
          </section>
        )}
      </Panel>

      <Panel title={t('pass.track')} subtitle={t('pass.trackNote')}>
        <div className="pass-track">
          {tiers.map((tier) => (
            <TierCard
              key={tier.tier}
              tier={tier}
              image={tier.artKey ? images.get(tier.artKey) : undefined}
              busy={busy.has(tier.tier) || claimingAll}
              onClaim={(chosen) => void claim(chosen)}
            />
          ))}
        </div>
      </Panel>
    </>
  );
}
