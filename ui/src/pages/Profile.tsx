import { useCallback, useEffect, useMemo, useState } from 'react';

import { YourYearButton } from '../components/YourYear';
import { Button } from '../components/Button';
import { MatchRow } from '../components/MatchRow';
import { Avatar } from '../components/Avatar';
import { Panel } from '../components/Panel';
import { ReportPanel } from '../components/ReportPanel';
import { Presence } from '../components/Presence';
import { ProfileStatsSection } from '../components/ProfileStats';
import { PlayAnalysis } from '../components/PlayAnalysis';
import { ProfileTeamLine } from '../components/ProfileTeamLine';
import { ProfileSocials } from '../components/ProfileSocials';
import { ProfileProgress } from '../components/ProfileProgress';
import { DuelChallengeButton, ProfileDuels } from '../components/HonourDuels';
import { ItemCard, cardArtKeys, formatCents } from '../components/ItemCard';
import { ItemFilterBar } from '../components/ItemFilterBar';
import { canInspectItem, useItemInspect } from '../components/itemPreview/useInspect';
import { DEFAULT_ITEM_FILTERS, applyItemFilters } from './itemFilters';
import type { ItemFilters } from './itemFilters';
import { bridge } from '../bridge/bridge';
import { useProfile } from '../bridge/useBridge';
import { useItemImages } from './inventoryImages';
import { useProfileNav } from './profileNav';
import { tierClass } from '../rankTier';
import { RankProgressBar } from '../components/RankProgressBar';
import { modeProgress } from '../rankProgress';
import type { BridgeStatus, ProfileView, SeasonStats, StatsMode } from '../bridge/types';
import { StatsModeSwitch } from '../components/StatsModeSwitch';
import { inStatsMode, rememberStatsMode, storedStatsMode } from '../statsMode';
import type { PageId } from '../components/Sidebar';
import { TradeCompose } from './TradeCompose';
import './Profile.css';
import { useT } from '../i18n/i18n';
import { flairMembership, flairNameClass, useFlair } from '../flair';
import type { Flair } from '../flair';

/**
 * Ported from GraphicalClient::draw_profile.
 *
 * Identity, rank, lifetime performance, recent matches, inventory and friends
 * -- one page for any player, your own included. Every panel is fed from one
 * profile/view call, so the page has one loading state rather than five.
 *
 * Two of the classic page's cards did not come over, and are not stubbed:
 * "Account Details" and "Invitation Network" read local invite codes and a
 * locally-modelled inviter graph, which belong to the sign-in and account
 * screens that have not moved yet. What this page shows about your own account
 * -- wallet, MVP stars, premium, moderation -- comes from the launcher and is
 * simply absent for anyone else, because the launcher genuinely does not know
 * it about anyone else.
 */

interface ProfileProps {
  status: BridgeStatus;
  steamId: string;
  /** Opens another page -- here, the Shop, where a locked name is changed. */
  onNavigate?: (page: PageId) => void;
}

/**
 * The showcase (M39, 2026-09-11). A profile used to page through the whole
 * backpack, fifteen cards at a time; it now shows the eight items the owner
 * chose, and the whole inventory is its own page (PlayerInventory) behind
 * "View full inventory". Eight slots, always drawn, so an empty one reads as
 * a place to put something rather than as a smaller grid.
 */
const SHOWCASE_SLOTS = 8;
/** The picker pages the whole backpack; this many per page. */
const PICKER_PAGE = 48;

// `ratio` lived here and computed K/D and ADR for the metric strip. Both moved
// into ProfileStats.tsx with the rest of the performance figures, so that the
// six derivations sit together in one file and cannot drift apart.

/** Rows of match history shown before the list is unfolded. */
const RECENT_MATCHES = 5;

export function Profile({ status, steamId, onNavigate }: ProfileProps) {
  const { profile, loading, error, refresh } = useProfile(status, steamId);
  // Staff and membership, for the name's colour and the badges beside it.
  const flair = useFlair(profile?.steamId);
  const t = useT();
  const { openProfile, openPlayerInventory } = useProfileNav();
  const { images, request } = useItemImages();
  const { inspect, element: inspector } = useItemInspect();

  const [notice, setNotice] = useState<string | null>(null);
  const [busy, setBusy] = useState(false);
  const [reporting, setReporting] = useState(false);
  const [trading, setTrading] = useState(false);
  // Match history shows the last few by default and unfolds on request: a
  // profile is a summary, and a hundred rows of it is a page of its own.
  const [allMatches, setAllMatches] = useState(false);
  useEffect(() => setAllMatches(false), [steamId]);
  // 5v5 or Wingman (14 Nov 2026): the performance charts, Recent play, the
  // match history and the record show one at a time, never both added
  // together. Shared with the Stats page and remembered between visits.
  const [mode, setMode] = useState<StatsMode>(storedStatsMode);
  const pickMode = useCallback((next: StatsMode) => {
    setMode(next);
    setAllMatches(false);
    rememberStatsMode(next);
  }, []);
  // That mode's totals over every season and its newest 50 maps. Read again
  // whenever the profile is (a refresh, a match result).
  const [modeHistory, setModeHistory] = useState<SeasonStats | null>(null);
  const [historyLoading, setHistoryLoading] = useState(false);
  useEffect(() => {
    setModeHistory(null);
    if (status !== 'ready' || profile === null) return;
    let cancelled = false;
    setHistoryLoading(true);
    bridge
      .invoke('elo/season-stats', { steamId, season: 0, mode })
      .then((answer) => {
        if (!cancelled) setModeHistory(answer);
      })
      .catch(() => {
        if (!cancelled) setModeHistory(null);
      })
      .finally(() => {
        if (!cancelled) setHistoryLoading(false);
      });
    return () => {
      cancelled = true;
    };
  }, [status, steamId, mode, profile]);
  // Showcase editing (own profile only): the ids picked so far, in order.
  const [editing, setEditing] = useState(false);
  const [picked, setPicked] = useState<number[]>([]);
  const [pickerFilters, setPickerFilters] = useState<ItemFilters>(DEFAULT_ITEM_FILTERS);
  const [pickerPage, setPickerPage] = useState(0);

  // A different player is a different page: the notice, the picker and any
  // open modal all belong to the profile that was on screen, not to this one.
  useEffect(() => {
    setNotice(null);
    setReporting(false);
    setTrading(false);
    setEditing(false);
  }, [steamId]);

  const items = useMemo(() => profile?.inventory.items ?? [], [profile]);
  const byId = useMemo(() => new Map(items.map((item) => [item.dbItemId, item])), [items]);
  // The showcase as cards, in slot order, ignoring ids the host no longer
  // lists (it filters those itself; this is the belt to that brace).
  const showcase = useMemo(
    () =>
      (profile?.inventory.showcase ?? [])
        .map((id) => byId.get(id))
        .filter((item): item is NonNullable<typeof item> => item !== undefined)
        .slice(0, SHOWCASE_SLOTS),
    [profile, byId],
  );
  const pickerItems = useMemo(() => applyItemFilters(items, pickerFilters), [items, pickerFilters]);
  const pickerPages = Math.max(1, Math.ceil(pickerItems.length / PICKER_PAGE));
  const pickerCurrent = Math.min(pickerPage, pickerPages - 1);
  const pickerVisible = useMemo(
    () => pickerItems.slice(pickerCurrent * PICKER_PAGE, pickerCurrent * PICKER_PAGE + PICKER_PAGE),
    [pickerItems, pickerCurrent],
  );
  useEffect(() => setPickerPage(0), [pickerFilters]);

  // Artwork for what is on screen, and only that: the showcase, plus the
  // picker's page while it is open.
  useEffect(() => {
    request([...showcase, ...(editing ? pickerVisible : [])].flatMap(cardArtKeys));
  }, [showcase, editing, pickerVisible, request]);

  const startEditing = useCallback(() => {
    setPicked(showcase.map((item) => item.dbItemId));
    setPickerFilters(DEFAULT_ITEM_FILTERS);
    setEditing(true);
  }, [showcase]);
  const togglePick = useCallback((dbItemId: number) => {
    setPicked((previous) => {
      if (previous.includes(dbItemId)) return previous.filter((id) => id !== dbItemId);
      if (previous.length >= SHOWCASE_SLOTS) return previous;
      return [...previous, dbItemId];
    });
  }, []);

  const act = useCallback(
    (work: () => Promise<string>) => {
      setBusy(true);
      setNotice(null);
      work()
        .then((message) => setNotice(message))
        .catch((reason: unknown) => {
          setNotice(reason instanceof Error ? reason.message : String(reason));
        })
        .finally(() => {
          setBusy(false);
          refresh();
        });
    },
    [refresh],
  );

  if (status !== 'ready') {
    return (
      <Panel title={t('prf.title')}>
        <div className="empty-state">
          <p className="overline empty-state__title">{t('prf.notConnected')}</p>
          <p className="empty-state__detail">{t('prf.notConnectedDetail')}</p>
        </div>
      </Panel>
    );
  }

  if (profile === null) {
    return (
      <Panel title={t('prf.title')}>
        <p className="empty-state__detail">{error ?? t('prf.loading')}</p>
      </Panel>
    );
  }

  const name = profile.persona || profile.steamId;

  if (trading) {
    return <TradeCompose steamId={profile.steamId} persona={name} onClose={() => setTrading(false)} />;
  }

  const elo = profile.elo;
  // Only the chosen mode's figures (see `mode` above).
  const stats = modeHistory?.stats;
  const modeRows = (modeHistory?.rows ?? profile.matches.rows ?? []).filter((row) => inStatsMode(row, mode));
  const modeName = t(mode === 'wingman' ? 'st.mode.wingman' : 'st.mode.5v5');
  const ratingKnown = elo.known && elo.ratingVisible === true && typeof elo.skillRating === 'number';
  const rating = ratingKnown ? (elo.skillRating as number) : null;
  const tier = ratingKnown ? (elo.rankTier ?? '') : '';
  // Wingman has its own rating and its own placements: a second, smaller line
  // under the competitive one, only when the host sends it.
  const wingman = elo.known ? elo.wingman : undefined;
  const wingmanRating =
    wingman && wingman.ratingVisible && typeof wingman.skillRating === 'number' ? wingman.skillRating : null;
  const wingmanTier = wingmanRating !== null ? (wingman?.rankTier ?? '') : '';
  const placements = elo.known
    ? t('prf.placements')
        .replace('{played}', String(elo.placementsPlayed ?? 0))
        .replace('{required}', String(elo.placementsRequired ?? 10))
    : t('prf.rankUnavailable');

  // Wins and losses come from the Elo host's lifetime totals where it answered,
  // and from the launcher's own record only for your own profile. There is no
  // third source, so a stranger with an unreachable Elo host shows a dash --
  // not a zero, which would read as "has never won".
  const record = stats ? `${stats.wins} / ${stats.losses}` : '—';

  const inventoryValue = items.reduce(
    (total, item) => total + (item.priceKnown && item.priceCents !== null ? item.priceCents : 0),
    0,
  );

  return (
    <>
      <Panel
        title={profile.isOwn ? t('prf.yourProfile') : name}
        subtitle={profile.isOwn ? t('prf.subtitleOwn') : t('prf.subtitleOther')}
        actions={
          <>
            {/* Your 2026 (23 Dec 2026): on their own profile only, never on somebody else's. */}
            {profile.isOwn && <YourYearButton name={name} />}
            <Button onClick={refresh} disabled={loading}>
              {loading ? t('prf.refreshing') : t('prf.refresh')}
            </Button>
          </>
        }
      >
        <div className="identity">
          <Avatar
            steamId={profile.steamId}
            persona={name}
            tone={profile.isOwn ? 'accent' : 'secondary'}
            size="lg"
          />
          <div className="identity__text">
            <ProfileName
              name={name}
              flair={flair}
              canRename={profile.canRename ?? false}
              onRenameInShop={
                profile.renameInShop && onNavigate ? () => onNavigate('shop') : undefined
              }
              steamPersona={profile.steamPersona ?? ''}
              minLength={profile.nameMinLength ?? 2}
              maxLength={profile.nameMaxLength ?? 24}
              allowedExtra={profile.nameAllowedExtra ?? ' _-.'}
              busy={busy}
              onSave={(next) =>
                act(async () => {
                  const result = await bridge.invoke('profile/name-set', { name: next });
                  return result.message;
                })
              }
            />
            <p className="identity__rank">
              {rating !== null ? (
                <>
                  {/* The tier NAME is the Elo host's, never derived here from
                      the number -- the ladder is Star / A1-A3 / B / C / D / E
                      and a second copy of it in TypeScript would be a second
                      ladder. tierClass only picks the colour. */}
                  {tier && <span className={`rank-tier--${tierClass(tier)}`}>{tier}</span>}
                  <span className="identity__rating">{rating}</span>
                </>
              ) : (
                <span className="identity__placements">{placements}</span>
              )}
            </p>
            {wingman && (
              <p className="identity__rank identity__rank--wingman">
                <span className="identity__mode">{t('prf.rank.modeWingman')}</span>
                {wingmanRating !== null ? (
                  <>
                    {wingmanTier && <span className={`rank-tier--${tierClass(wingmanTier)}`}>{wingmanTier}</span>}
                    <span className="identity__rating">{wingmanRating}</span>
                  </>
                ) : (
                  <span className="identity__placements">
                    {t('prf.placements')
                      .replace('{played}', String(wingman.placementsPlayed))
                      .replace('{required}', String(wingman.placementsRequired))}
                  </span>
                )}
              </p>
            )}
            {/* The next rank bar (23 Dec 2026): your own profile only, rated
                modes only -- placements are already said in the line above. */}
            {profile.isOwn && elo.known && (
              <div className="identity__next">
                <RankProgressBar
                  progress={rating !== null ? modeProgress(elo, elo.ladder, elo.winAtLeast) : null}
                  label={wingmanRating !== null ? t('st.mode.5v5') : undefined}
                  compact
                />
                <RankProgressBar
                  progress={wingmanRating !== null ? modeProgress(wingman, elo.ladder, elo.winAtLeast) : null}
                  label={t('st.mode.wingman')}
                  compact
                />
              </div>
            )}
            <p className="identity__id">{t('prf.steamId').replace('{id}', profile.steamId)}</p>
            {/* Admins only (11 Nov 2026): the player's linked Discord name and
                id, so staff can find them. Draws nothing for anyone else. */}
            {/* The 5v5 team mode: which team they are on. Draws nothing
                unless the host's gate is open for the viewer AND the player
                is on a team, so a gated launcher's profile is unchanged. */}
            <ProfileTeamLine status={status} steamId={profile.steamId} />
          </div>
          <div className="identity__side">
            {/* Rendered only when the launcher can actually know it: its own
                account, or a friend the backend reports a status for. */}
            {profile.presence !== null && <Presence label={profile.presence} />}
            {profile.isFriend && <span className="tag tag--friend">{t('prf.tag.friend')}</span>}
            {profile.friendRequestPending && <span className="tag">{t('prf.tag.pending')}</span>}
            {profile.account?.premium && <span className="tag tag--premium">{t('prf.tag.premium')}</span>}
            {profile.account?.banned && <span className="tag tag--banned">{t('prf.tag.suspended')}</span>}
          </div>
        </div>

        {/* What they wrote about themselves. Under the identity row, above
            the account metrics: it is the most human thing on the page and it
            belongs beside the name, not below the numbers. Renders nothing at
            all for a stranger who has not written one. */}
        {/* Commends from teammates. On your own profile they are a tile in
            the strip below; on anyone else's, where that strip is not shown,
            they are this line -- always, including 0, so a player can see the
            feature exists before anyone has commended them. */}
        {!profile.account && profile.commends !== undefined && (
          <p className="row__meta profile__commends">
            <strong>{profile.commends}</strong> {t('profile.commends')}
          </p>
        )}

        <ProfileBio
          bio={profile.bio ?? ''}
          isOwn={profile.isOwn}
          maxLength={profile.bioMaxLength ?? BIO_FALLBACK_MAX}
          busy={busy}
          onSave={(text) =>
            act(async () => {
              const result = await bridge.invoke('profile/bio-set', { bio: text });
              return result.message;
            })
          }
        />

        {/* 19 Nov 2026: their linked social media accounts (Misc, Socials). */}
        <ProfileSocials steamId={profile.steamId} isOwn={profile.isOwn} onNavigate={onNavigate} />

        {/* The four-tile strip of Record / K/D / ADR / Win Rate that used to
            live here is gone: it is the Performance section below, as a trend
            and a shape rather than as four disconnected numbers, and every one
            of those figures is still printed under the radar. See
            ProfileStats.tsx.

            MVP and Wallet stay -- they are account facts rather than
            performance, they only exist on your own profile, and they belong
            beside the identity rather than in a chart. */}
        {profile.account && (
          <div className="metrics">
            <Metric label={`${t('prf.record')} · ${modeName}`} value={record} />
            <Metric label="MVP" value={String(profile.account.mvpStars)} />
            {profile.commends !== undefined && (
              <Metric label={t('profile.commendsLabel')} value={String(profile.commends)} />
            )}
            <Metric label={t('prf.wallet')} value={profile.account.wallet} />
          </div>
        )}

        {!profile.isOwn && (
          <div className="profile-actions">
            <Button
              variant="primary"
              disabled={busy || profile.isFriend || profile.friendRequestPending}
              onClick={() =>
                act(async () => {
                  const result = await bridge.invoke('friends/add', { steamId: profile.steamId });
                  return result.message;
                })
              }
            >
              {profile.isFriend ? t('prf.alreadyFriends') : t('prf.addFriend')}
            </Button>
            <Button onClick={() => setTrading(true)}>{t('prf.trade')}</Button>
            {/* Honour duels (2 Nov 2026). */}
            <DuelChallengeButton steamId={profile.steamId} name={name} />
            {/* Trades overhaul: a block runs both ways and cancels anything
                open between you. Lifted from Trades > Trade settings. */}
            <Button
              variant="danger"
              disabled={busy}
              title={t('prf.blockTitle')}
              onClick={() =>
                act(async () => {
                  const result = await bridge.invoke('trade/block', { steamId: profile.steamId });
                  return result.message;
                })
              }
            >
              {t('prf.block')}
            </Button>
            <Button variant="danger" onClick={() => setReporting(true)}>
              {t('match.report')}
            </Button>
          </div>
        )}

        {profile.account?.banned && (
          <p className="notice notice--warning">
            {profile.account.banExpiresAt === 0
              ? t('prf.suspendedForever')
              : t('prf.suspendedUntil').replace(
                  '{date}',
                  new Date(profile.account.banExpiresAt * 1000).toLocaleString(),
                )}
            {profile.account.banReason.trim() ? ` — ${profile.account.banReason}` : ''}
          </p>
        )}
        {notice && <p className="notice">{notice}</p>}
        {error && <p className="notice notice--warning">{error}</p>}
      </Panel>

      {/* The 5v5 / Wingman switch for everything below it that counts
          matches: the performance charts, Recent play and the match history. */}
      <div className="profile-modes">
        <span className="overline">{t('st.mode.label')}</span>
        <StatsModeSwitch value={mode} onChange={pickMode} />
      </div>

      {/* Skill rating over time, and the playstyle radar. Placed directly
          under the identity card, where the metric strip it replaces was. */}
      <ProfileStatsSection
        status={status}
        steamId={steamId}
        stats={stats}
        seasons={profile.matches.seasons ?? []}
        rows={modeRows}
        elo={profile.elo}
        loading={loading || historyLoading}
        mode={mode}
      />

      {/* 2 Nov 2026: level, XP and Prestige on every profile; on your own,
          this week's XP, XP Overload and your Case Watch history. */}
      <ProfileProgress status={status} steamId={profile.steamId} isOwn={profile.isOwn} />

      {/* Honour duels (2 Nov 2026): won, lost and the last ten. */}
      <ProfileDuels steamId={profile.steamId} isOwn={profile.isOwn} name={name} />

      {/* 4 Oct 2026: aim, utility and duels from the analysed recordings,
          next to the community average. Shows nothing until one exists.
          Not on your own profile: your own figures are the Stats page, and
          here they only made the profile longer. */}
      {!profile.isOwn && <PlayAnalysis steamId={profile.steamId} mode={mode} />}

      {reporting && (
        <ReportPanel
          name={name}
          steamId={profile.steamId}
          onClose={() => setReporting(false)}
          onDone={(message) => {
            setReporting(false);
            setNotice(message);
          }}
        />
      )}

      <Panel
        title={`${t('prf.matches.title')} · ${modeName}`}
        subtitle={modeRows.length > 0 ? t('prf.matches.subtitle') : t('prf.matches.empty')}
      >
        {!profile.matches.known ? (
          <p className="empty-state__detail">
            {profile.matches.error ?? (loading ? t('prf.matches.loading') : t('prf.matches.unavailable'))}
          </p>
        ) : modeRows.length === 0 && historyLoading ? (
          <p className="empty-state__detail">{t('prf.matches.loading')}</p>
        ) : modeRows.length === 0 ? (
          <p className="empty-state__detail">{t('prf.matches.none')}</p>
        ) : (
          <>
            <ul className="matches">
              {(allMatches ? modeRows : modeRows.slice(0, RECENT_MATCHES)).map((match) => (
                <MatchRow key={match.matchId} match={match} />
              ))}
            </ul>
            {modeRows.length > RECENT_MATCHES && (
              <div className="matches__more">
                <Button onClick={() => setAllMatches((open) => !open)}>
                  {allMatches
                    ? t('prf.matches.showLast').replace('{n}', String(RECENT_MATCHES))
                    : t('prf.matches.showAll').replace('{n}', String(modeRows.length))}
                </Button>
              </div>
            )}
          </>
        )}
        {stats && stats.matches > 0 && (
          <p className="lifetime empty-state__detail">
            {t('prf.matches.lifetime')
              .replace('{maps}', String(stats.matches))
              .replace('{kills}', String(stats.kills))
              .replace('{deaths}', String(stats.deaths))
              .replace('{rounds}', String(stats.rounds))}
          </p>
        )}
      </Panel>

      <Panel
        title={profile.isOwn ? t('prf.showcase.yours') : t('prf.showcase.theirs').replace('{name}', name)}
        subtitle={
          items.length > 0
            ? `${t('prf.showcase.inInventory').replace('{n}', String(items.length))}${
                inventoryValue > 0
                  ? ` · ${t('prf.inv.priced').replace('{value}', formatCents(inventoryValue, profile.inventory.money))}`
                  : ''
              }`
            : t('prf.showcase.nothing')
        }
        actions={
          <span className="showcase__actions">
            {profile.isOwn && profile.inventory.known && !editing && (
              <Button disabled={busy || items.length === 0} onClick={startEditing}>
                {showcase.length > 0 ? t('prf.showcase.edit') : t('prf.showcase.choose')}
              </Button>
            )}
            {profile.inventory.known && (
              <Button onClick={() => openPlayerInventory(profile.steamId, name)}>
                {items.length > 0
                  ? t('prf.showcase.viewAllCount').replace('{n}', String(items.length))
                  : t('prf.showcase.viewAll')}
              </Button>
            )}
          </span>
        }
      >
        {!profile.inventory.known ? (
          <p className="empty-state__detail">
            {profile.inventory.error ?? (loading ? t('prf.inv.loading') : t('prf.inv.unavailable'))}
          </p>
        ) : editing ? (
          <div className="showcase__picker">
            <p className="showcase__hint">
              {t('prf.showcase.hint')
                .replace('{max}', String(SHOWCASE_SLOTS))
                .replace('{picked}', String(picked.length))
                .replace('{total}', String(SHOWCASE_SLOTS))}
            </p>
            <ItemFilterBar
              value={pickerFilters}
              onChange={setPickerFilters}
              placeholder={t('prf.showcase.search')}
            />
            {pickerVisible.length === 0 ? (
              <p className="empty-state__detail">{t('prf.noMatches')}</p>
            ) : (
              <div className="profile-grid card-grid card-grid--compact">
                {pickerVisible.map((item) => (
                  <ItemCard
                    key={item.dbItemId}
                    item={item}
                    images={images}
                    variant="compact"
                    selected={picked.includes(item.dbItemId)}
                    busy={busy || (!picked.includes(item.dbItemId) && picked.length >= SHOWCASE_SLOTS)}
                    onToggle={() => togglePick(item.dbItemId)}
                  />
                ))}
              </div>
            )}
            <div className="pager">
              {pickerPages > 1 && (
                <>
                  <Button disabled={pickerCurrent === 0} onClick={() => setPickerPage(pickerCurrent - 1)}>
                    {t('prf.prev')}
                  </Button>
                  <Button
                    disabled={pickerCurrent >= pickerPages - 1}
                    onClick={() => setPickerPage(pickerCurrent + 1)}
                  >
                    {t('prf.next')}
                  </Button>
                  <span className="pager__label">
                    {t('prf.page').replace('{page}', String(pickerCurrent + 1)).replace('{count}', String(pickerPages))}
                  </span>
                </>
              )}
              <span className="showcase__save">
                <Button disabled={busy} onClick={() => setEditing(false)}>
                  {t('common.cancel')}
                </Button>
                <Button
                  variant="primary"
                  disabled={busy}
                  onClick={() =>
                    act(() =>
                      bridge
                        .invoke('profile/showcase-set', { itemIds: picked })
                        .then((result) => {
                          setEditing(false);
                          // 7 Oct 2026: no refresh here. `act` already asks
                          // again when it finishes, so this asked for the
                          // whole profile twice.
                          return result.message;
                        }),
                    )
                  }
                >
                  {t('prf.showcase.save')}
                </Button>
              </span>
            </div>
          </div>
        ) : (
          <div className="showcase card-grid">
            {/* Eight slots, always. An empty slot on somebody else's profile is
                simply empty; on your own it invites a pick. */}
            {Array.from({ length: SHOWCASE_SLOTS }, (_, slot) => {
              const item = showcase[slot];
              return item ? (
                <ItemCard
                  key={item.dbItemId}
                  item={item}
                  images={images}
                  onInspect={canInspectItem(item) ? () => inspect(item) : undefined}
                />
              ) : (
                <div key={`empty-${slot}`} className="showcase__empty" aria-hidden="true">
                  <span>{profile.isOwn ? t('prf.showcase.emptySlot') : ''}</span>
                </div>
              );
            })}
          </div>
        )}
      </Panel>

      <Panel
        title={t('prf.friends.title')}
        subtitle={
          profile.friends.rows
            ? t('prf.friends.count').replace('{n}', String(profile.friends.rows.length))
            : undefined
        }
      >
        {!profile.friends.known ? (
          <p className="empty-state__detail">
            {profile.friends.error ?? (loading ? t('prf.friends.loading') : t('prf.friends.unavailable'))}
          </p>
        ) : (profile.friends.rows?.length ?? 0) === 0 ? (
          <p className="empty-state__detail">
            {profile.isOwn
              ? t('prf.friends.emptyOwn')
              : t('prf.friends.emptyOther')}
          </p>
        ) : (
          <ul className="rows rows--scroll">
            {profile.friends.rows?.map((friend) => (
              <li className="row" key={friend.steamId}>
                <Avatar steamId={friend.steamId} persona={friend.persona} tone="secondary" />
                <div className="row__text">
                  <span className="row__name">{friend.persona || friend.steamId}</span>
                  <Presence label={friend.presence} />
                </div>
                <div className="row__actions">
                  <Button
                    onClick={() => openProfile(friend.steamId, friend.persona)}
                  >
                    {t('prf.friends.profile')}
                  </Button>
                </div>
              </li>
            ))}
          </ul>
        )}
      </Panel>
      {inspector}
    </>
  );
}

/** The fallback when a launcher predates the field. Kept in step with
 *  cs::kMaxBioCharacters, which is what a current launcher SENDS. */
const BIO_FALLBACK_MAX = 240;

/**
 * The name at the top of the profile, and -- on your own -- the control that
 * changes it.
 *
 * Inline: the heading turns into a field where the heading was, so what is
 * being renamed is never in doubt. The host owns the rules (length, unique
 * among chosen names, one change a day) and says why when it refuses; the
 * page only stops the obvious -- too short, too long, unchanged. Saving an
 * empty field goes back to the Steam persona, and the hint says which name
 * that is, so "clear" is never a surprise.
 */
function ProfileName({
  name,
  flair,
  canRename,
  steamPersona,
  minLength,
  maxLength,
  allowedExtra,
  busy,
  onSave,
  onRenameInShop,
}: {
  name: string;
  /** Staff and membership, for the name's colour and the badges beside it. */
  flair: Flair | null;
  canRename: boolean;
  /**
   * Set when the name is already chosen: names are locked, and a change is
   * bought in the Shop. The button goes there instead of opening the editor.
   */
  onRenameInShop?: () => void;
  steamPersona: string;
  minLength: number;
  maxLength: number;
  allowedExtra: string;
  busy: boolean;
  onSave: (name: string) => void;
}) {
  const t = useT();
  const [editing, setEditing] = useState(false);
  const [draft, setDraft] = useState(name);

  useEffect(() => {
    setDraft(name);
    setEditing(false);
  }, [name]);

  if (!editing) {
    return (
      <div className="identity__heading">
        <h3 className={`identity__name ${flairNameClass(flair)}`.trim()}>{name}</h3>
        {flair?.staff && <span className="flair-badge flair-badge--staff">{t('flair.staff')}</span>}
        {flairMembership(flair) && (
          <span
            className={`flair-badge ${flair?.role === 'supporter' ? 'flair-badge--plus' : 'flair-badge--supporter'}`}
          >
            {flairMembership(flair)}
          </span>
        )}
        {canRename && (
          <button
            type="button"
            className="identity__rename"
            onClick={() => {
              setDraft(name);
              setEditing(true);
            }}
          >
            {t('prf.name.change')}
          </button>
        )}
        {!canRename && onRenameInShop && (
          <button
            type="button"
            className="identity__rename"
            title={t('prf.name.lockedHint')}
            onClick={onRenameInShop}
          >
            {t('prf.name.changeInShop')}
          </button>
        )}
      </div>
    );
  }

  const trimmed = draft.trim().replace(/\s+/g, ' ');
  const length = [...trimmed].length;
  const clearing = trimmed === '';
  const usingSteamName = steamPersona !== '' && name === steamPersona;
  const unchanged = trimmed === name || (clearing && usingSteamName);
  const tooShort = !clearing && length < minLength;
  const tooLong = length > maxLength;
  // ASCII letters, digits and the launcher's short list of extras; anything
  // else is refused here as it is typed, and by the host again on save. The
  // name goes onto the game server as the player's actual in-game name, so
  // it has to be something chat, the console and a config file all carry.
  const badCharacters = [...trimmed].filter(
    (ch) => !/^[A-Za-z0-9]$/.test(ch) && !allowedExtra.includes(ch),
  );
  const badCharacterList = [...new Set(badCharacters)].join(' ');
  const canSave = !busy && !unchanged && !tooShort && !tooLong && badCharacters.length === 0;

  const submit = () => {
    if (canSave) onSave(trimmed);
  };

  return (
    <div className="identity__heading identity__heading--editing">
      <div className="identity__rename-row">
        <input
          className="field identity__rename-input"
          type="text"
          value={draft}
          maxLength={maxLength + 8}
          spellCheck={false}
          autoComplete="off"
          autoFocus
          aria-label={t('prf.name.aria')}
          placeholder={steamPersona || t('prf.name.placeholder')}
          onChange={(event) => setDraft(event.target.value)}
          onKeyDown={(event) => {
            if (event.key === 'Enter') submit();
            if (event.key === 'Escape') setEditing(false);
          }}
        />
        <Button variant="primary" disabled={!canSave} onClick={submit}>
          {clearing ? t('prf.name.useSteam') : t('prf.save')}
        </Button>
        <Button disabled={busy} onClick={() => setEditing(false)}>
          {t('common.cancel')}
        </Button>
      </div>
      <p className={`identity__rename-hint${tooShort || tooLong || badCharacters.length > 0 ? ' identity__rename-hint--bad' : ''}`}>
        {badCharacters.length > 0
          ? t('prf.name.badChars').replace('{chars}', badCharacterList)
          : tooLong
          ? t('prf.name.tooLong').replace('{n}', String(maxLength))
          : tooShort
            ? t('prf.name.tooShort').replace('{n}', String(minLength))
            : clearing
              ? usingSteamName
                ? t('prf.name.alreadySteam')
                : steamPersona
                  ? t('prf.name.backToSteamNamed').replace('{name}', steamPersona)
                  : t('prf.name.backToSteam')
              : t('prf.name.rules').replace('{min}', String(minLength)).replace('{max}', String(maxLength))}
      </p>
    </div>
  );
}

/** Mirrors cs::kMaxBioLines. Only used to warn as the editor approaches it --
 *  the launcher is what actually enforces it, on the way in. */
const BIO_MAX_LINES = 8;

/**
 * What a player wrote about themselves.
 *
 * BELOW the identity row rather than inside it. The name line is one nowrap
 * line by design -- it has to stay one line next to an avatar of fixed height
 * -- and two sentences do not go in it. A block underneath can wrap, and is
 * the width of the card.
 *
 * ABSENT, NOT EMPTY, when there is nothing to show. A stranger with no bio
 * gets no block at all rather than a box saying "no bio": a profile is not
 * incomplete for having none, and an empty state on every profile in the
 * launcher is noise on all of them to serve the few that are filled in.
 * Your own empty profile is the one exception -- it gets a quiet invitation,
 * because you are the only person who can do anything about it.
 *
 * The editor SAVES rather than validates. The launcher sanitises what arrives
 * -- control characters out, blank runs collapsed, trimmed to a few lines and
 * cut on a character boundary -- so there is no refusal to explain and no way
 * to get the box into a state that will not save. The counter is there to set
 * an expectation, not to police one, which is why it never blocks the button.
 *
 * LINE BREAKS SURVIVE. Enter does what Enter does, here and on the profile
 * that displays it (white-space: pre-wrap). The launcher bounds the height by
 * counting lines rather than by flattening them, which is what it used to do
 * and which turned a bio written as three lines into one run-on sentence.
 */
function ProfileBio({
  bio,
  isOwn,
  maxLength,
  busy,
  onSave,
}: {
  bio: string;
  isOwn: boolean;
  maxLength: number;
  busy: boolean;
  onSave: (text: string) => void;
}) {
  const t = useT();
  const [editing, setEditing] = useState(false);
  const [draft, setDraft] = useState(bio);

  // The draft follows the profile, not the other way round: a save, a refresh
  // or a navigation to a different player must not leave the box holding text
  // that is no longer anybody's bio.
  useEffect(() => {
    setDraft(bio);
    setEditing(false);
  }, [bio]);

  if (editing) {
    const remaining = maxLength - draft.length;
    const lines = draft.split('\n').length;
    return (
      <div className="bio bio--editing">
        <label className="bio__field">
          <span className="overline">{t('prf.bio.about')}</span>
          {/* A textarea, and Enter is left alone: no key handler intercepts it
              to submit, because this is a field people format. */}
          <textarea
            className="field bio__input"
            rows={4}
            maxLength={maxLength}
            placeholder={t('prf.bio.placeholder')}
            value={draft}
            onChange={(event) => setDraft(event.target.value)}
          />
        </label>
        <div className="bio__editing-foot">
          {/* Counts DOWN, and only starts warning near the end. A counter that
              is loud from the first character reads as a restriction on a
              field almost nobody will fill. */}
          <span
            className={`bio__count${remaining <= 20 ? ' bio__count--close' : ''}`}
          >
            {t('prf.bio.left').replace('{n}', String(remaining))}
            {/* Said only once it is nearly relevant. Most bios are one or two
                lines and never meet this limit; announcing it to everybody
                would make a free-text box feel like a form. */}
            {lines > BIO_MAX_LINES - 2 &&
              ` \u00b7 ${t('prf.bio.maxLines').replace('{n}', String(BIO_MAX_LINES))}`}
          </span>
          <div className="bio__actions">
            <Button variant="primary" disabled={busy} onClick={() => onSave(draft)}>
              {busy ? t('prf.bio.saving') : t('prf.save')}
            </Button>
            <Button
              disabled={busy}
              onClick={() => {
                setDraft(bio);
                setEditing(false);
              }}
            >
              {t('common.cancel')}
            </Button>
          </div>
        </div>
      </div>
    );
  }

  if (bio === '') {
    // Nothing written. Yours gets an invitation; a stranger's gets nothing --
    // see the docstring.
    if (!isOwn) return null;
    return (
      <div className="bio bio--empty">
        <p className="bio__prompt">
          {t('prf.bio.prompt')}
        </p>
        <Button onClick={() => setEditing(true)}>{t('prf.bio.add')}</Button>
      </div>
    );
  }

  return (
    <div className="bio">
      {/* Plain text, and the launcher has already stripped anything that is
          not. React escapes it besides -- this is somebody else's writing on
          your screen, and it is never markup. */}
      <p className="bio__text">{bio}</p>
      <div className="bio__actions">
        {isOwn && <Button onClick={() => setEditing(true)}>{t('prf.bio.edit')}</Button>}
      </div>
    </div>
  );
}

function Metric({ label, value }: { label: string; value: string }) {
  return (
    <div className="metric">
      <p className="overline metric__label">{label}</p>
      <p className="metric__value">{value}</p>
    </div>
  );
}

export type { ProfileView };
