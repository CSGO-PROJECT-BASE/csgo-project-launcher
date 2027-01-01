import { useCallback, useEffect, useMemo, useRef, useState } from 'react';

import { bridge } from './bridge/bridge';
import { useBridgeEvent, useFriends, useParty, useTeamHome, useTrades } from './bridge/useBridge';
import type { BridgeStatus, RatingNotice } from './bridge/types';
import type { MessageKey } from './i18n/catalog';
import { auctionScope, onlyPoolOrRules } from './auctionScope';

/**
 * The notification centre.
 *
 * COMPOSED, NOT FETCHED. There is deliberately no `notifications/list` bridge
 * command, because there is nothing for it to return that the launcher does not
 * already send:
 *
 *   friend request  ->  friends/list   .requests[incoming]   (social.changed)
 *   party invite    ->  party/state    .invites              (party.changed)
 *   trade offer     ->  trade/list     .pending[incoming]    (trade.changed)
 *
 * A fourth command would be a fourth copy of the same three facts, kept in step
 * with the other three by hope. Composing them here means every notification is
 * live for free -- each source hook already re-reads itself on its own event --
 * and the accept/decline actions are the same commands the Friends page, the
 * party rail and the trade centre already use, so a notification and the page
 * it mirrors can never disagree about what happened.
 *
 * "Game invites" are party invites. The launcher has one invite concept: you
 * are invited to a PARTY, and the party queues. There is no separate
 * invite-to-a-match, and inventing a category for one would be a row that could
 * never appear.
 *
 * MOUNTED ONCE. This hook lives in App.tsx above the page switch and is handed
 * down, so the unread set survives navigation -- which is the whole point.
 * Mounted per page, the badge would reset to "everything is new" on every nav
 * click, and each of the three source commands would be re-read on every click
 * too.
 */

export type NotificationKind =
  | 'friend-request' | 'party-invite' | 'trade-offer'
  // The 5v5 team mode: an invite waiting on the player, or (for a manager)
  // a join request waiting on their team. Both come from team/home.
  | 'team-invite' | 'team-request'
  // 6 Dec 2026: rating given back or taken back after a cheater's ban.
  // Nothing to answer: the row just says what happened.
  | 'rating-adjusted';

export interface Notification {
  /**
   * Stable across re-reads, and unique across kinds.
   *
   * Stability is what makes "seen" mean anything: the id is built from the
   * launcher's own identifier for the thing (steam id, party id, trade id),
   * never from an array index or a timestamp, so a poll that returns the same
   * offer does not resurrect it as unread.
   */
  id: string;
  kind: NotificationKind;
  /** Who it is from, in the launcher's words. May be empty for an anonymous invite. */
  from: string;
  /** Their Steam id, where there is one -- this is what opens their profile. */
  steamId: string;
  /**
   * The row's sentence, as a catalog key plus the values for its {placeholders}.
   * Translated where it is drawn (components/Notifications.tsx), so the text
   * follows a language change without the list being rebuilt.
   */
  detailKey: MessageKey;
  detailParams: Record<string, string>;
  /** Unix seconds, or 0 where the source does not record one. */
  at: number;
}

/**
 * How many live items each badge-carrying nav destination owns.
 *
 * A COUNT OF WORK, NOT OF NEWS. This is deliberately NOT the unread count the
 * bell shows. The bell answers "is there anything you have not looked at",
 * which is why opening it clears the badge; a sidebar badge answers "is there
 * anything waiting for you to act", which an offer still is after you have
 * glanced at it. So these count live incoming items and go out only when the
 * offer or request itself does -- accepted, declined, or withdrawn.
 *
 * Derived from the same `items` list the panel renders, so a badge and the row
 * behind it cannot disagree: there is no second read and no second rule about
 * what counts as incoming.
 */
export interface NavCounts {
  /** Incoming trade offers awaiting an answer. */
  trades: number;
  /** Open auctions where somebody has outbid the player (10 Oct 2026). */
  auctions: number;
  /** Incoming friend requests awaiting an answer. */
  friends: number;
  /** Team row: pending invites (players) or join requests (managers). Step 2 fills it. */
  team: number;
}

export interface NotificationsState {
  items: Notification[];
  unread: number;
  /** Per-destination counts for the sidebar badges. See NavCounts. */
  counts: NavCounts;
  /** Marks everything currently listed as seen. Called when the panel opens. */
  markAllSeen: () => void;
  /** Accept / decline, routed to whichever command owns that kind. */
  act: (item: Notification, action: 'accept' | 'decline') => Promise<void>;
  /** True while an action on that id is in flight. */
  busy: ReadonlySet<string>;
}

const SEEN_RATING_KEY = 'cs.seenRatingNotices';

function readSeenRating(): ReadonlySet<string> {
  try {
    const stored = JSON.parse(window.localStorage.getItem(SEEN_RATING_KEY) ?? '[]') as unknown;
    return new Set(Array.isArray(stored) ? stored.filter((id): id is string => typeof id === 'string') : []);
  } catch {
    return new Set();
  }
}

function writeSeenRating(seen: ReadonlySet<string>) {
  try {
    const ids = [...seen].filter((id) => id.startsWith('rating:')).slice(-200);
    window.localStorage.setItem(SEEN_RATING_KEY, JSON.stringify(ids));
  } catch {
    // Storage can be unavailable; the bell then lights once per launch.
  }
}

export function useNotifications(status: BridgeStatus, teamMode = false): NotificationsState {
  const { roster, refresh: refreshFriends } = useFriends(status);
  const { party } = useParty(status);
  const { trades, refresh: refreshTrades } = useTrades(status);
  // Read only while the host's gate is open for this account; a shut gate
  // means no team rows and no team badge, because nothing team-shaped exists
  // for this player as far as the launcher is concerned.
  const { home: teamHome, refresh: refreshTeam } = useTeamHome(status, teamMode);

  // Ids the player has already been shown. A ref would not re-render the
  // badge, and state that is only ever added to is cheap: the set is bounded
  // by the number of open requests, which is bounded by the backend.
  const [seen, setSeen] = useState<ReadonlySet<string>>(() => readSeenRating());
  const [busy, setBusy] = useState<ReadonlySet<string>>(new Set());

  // The auction house (10 Oct 2026): how many open auctions the player has
  // been outbid on, for the sidebar badge. Read from auction/mine on every
  // auction event and on a slow poll; an older host without the route (or
  // a closed one) simply reads as none.
  const [outbidCount, setOutbidCount] = useState(0);
  // 22 Oct 2026: the badge asks for the outbid ids alone. auction/mine builds
  // both lists of this player's auctions with their items (~60 KB) on the
  // host, and every launcher asked for it every minute and on every bid
  // anywhere. A host or launcher without auction/outbid is remembered for the
  // session and asked the old way.
  const outbidUnsupported = useRef(false);
  // Reads in how many auctions you were outbid.
  const readOutbid = useCallback(() => {
    if (status !== 'ready') return;
    const viaMine = () =>
      bridge
        .invoke('auction/mine')
        .then((mine) => setOutbidCount(mine.outbidAuctionIds.length))
        .catch(() => setOutbidCount(0));
    if (outbidUnsupported.current) {
      void viaMine();
      return;
    }
    bridge
      .invoke('auction/outbid')
      .then((answer) => setOutbidCount(answer.outbidAuctionIds.length))
      .catch((reason: unknown) => {
        const text = reason instanceof Error ? reason.message : String(reason);
        if (/unknown auction action|not implemented by this launcher/i.test(text)) {
          outbidUnsupported.current = true;
          void viaMine();
        } else {
          setOutbidCount(0);
        }
      });
  }, [status]);
  useEffect(() => {
    readOutbid();
    // Not while the page is hidden behind a game (22 Oct 2026); an auction
    // event, or the next tick after it is shown, catches it up.
    const timer = window.setInterval(() => {
      if (document.visibilityState !== 'hidden') readOutbid();
    }, 60000);
    return () => window.clearInterval(timer);
  }, [readOutbid]);
  // Not for the pool or the rules (22 Oct 2026): neither moves an outbid,
  // and every quick sell anywhere used to send every launcher back to read
  // its whole side of the auction house just to recount this badge.
  const readOutbidOnUpdate = useCallback(
    (payload: unknown) => {
      if (!onlyPoolOrRules(payload) && auctionScope(payload) !== 'listed') readOutbid();
    },
    [readOutbid],
  );
  useBridgeEvent('auction.update', readOutbidOnUpdate);
  useBridgeEvent('auction.changed', readOutbid);

  // 6 Dec 2026: rating changes from cheater bans. Read now, after a match,
  // and every two minutes while the launcher is on screen. A launcher or host
  // without the route reads as none.
  const [ratingNotices, setRatingNotices] = useState<RatingNotice[]>([]);
  const readRating = useCallback(() => {
    if (status !== 'ready') return;
    bridge
      .invoke('rating/notices')
      .then((answer) => setRatingNotices(answer.notices ?? []))
      .catch(() => setRatingNotices([]));
  }, [status]);
  useEffect(() => {
    readRating();
    const timer = window.setInterval(() => {
      if (document.visibilityState !== 'hidden') readRating();
    }, 120000);
    return () => window.clearInterval(timer);
  }, [readRating]);
  useBridgeEvent('mm.changed', readRating);
  useBridgeEvent('matches.changed', readRating);

  const items = useMemo<Notification[]>(() => {
    const list: Notification[] = [];

    for (const request of roster?.requests ?? []) {
      // Outgoing requests are not notifications: you already know you sent it.
      if (!request.incoming) continue;
      list.push({
        id: `friend:${request.steamId}`,
        kind: 'friend-request',
        from: request.persona,
        steamId: request.steamId,
        detailKey: request.persona ? 'sys.notif.friend.named' : 'sys.notif.friend.anon',
        detailParams: { name: request.persona },
        at: request.addedAt,
      });
    }

    for (const invite of party?.invites ?? []) {
      list.push({
        id: `party:${invite.partyId}`,
        kind: 'party-invite',
        from: invite.from,
        steamId: '',
        detailKey: invite.from ? 'sys.notif.party.named' : 'sys.notif.party.anon',
        detailParams: { name: invite.from },
        at: 0,
      });
    }

    const nowSeconds = Math.floor(Date.now() / 1000);
    for (const offer of trades?.pending ?? []) {
      // An offer YOU sent is pending too, and is not news to you.
      if (!offer.incoming) continue;
      // Nor is one that has expired and not yet been swept off the list:
      // the host refuses it, so a bell that asks you to answer it is wrong.
      if (offer.expiresAt > 0 && offer.expiresAt <= nowSeconds) continue;
      const giving = offer.giving.length;
      const getting = offer.getting.length;
      list.push({
        id: `trade:${offer.tradeId}`,
        kind: 'trade-offer',
        from: offer.with,
        steamId: offer.withSteamId,
        detailKey: offer.with ? 'sys.notif.trade.named' : 'sys.notif.trade.anon',
        detailParams: { name: offer.with, get: String(getting), give: String(giving) },
        at: offer.createdAt,
      });
    }

    // Newest first, and a source with no timestamp (party invites) sorts to
    // the top rather than the bottom: an invite is the most time-sensitive
    // thing in the list, because a party forms and queues without you.
    for (const invite of teamHome?.myInvites ?? []) {
      list.push({
        id: `team-invite:${invite.inviteId}`,
        kind: 'team-invite',
        from: invite.invitedByName,
        steamId: invite.invitedBy,
        detailKey: invite.invitedByName ? 'sys.notif.teamInvite.named' : 'sys.notif.teamInvite.anon',
        detailParams: { name: invite.invitedByName, team: invite.teamName, tag: invite.teamTag },
        at: invite.createdAt,
      });
    }
    const teamName = teamHome?.team?.name ?? '';
    for (const request of teamHome?.requests ?? []) {
      const detailKey: MessageKey = request.name
        ? teamName ? 'sys.notif.teamRequest.named' : 'sys.notif.teamRequest.namedOwn'
        : teamName ? 'sys.notif.teamRequest.anon' : 'sys.notif.teamRequest.anonOwn';
      list.push({
        id: `team-request:${request.requestId}`,
        kind: 'team-request',
        from: request.name,
        steamId: request.steamId,
        detailKey,
        detailParams: { name: request.name, team: teamName },
        at: request.createdAt,
      });
    }

    // Only the last 14 days in the bell; the host keeps 30.
    const ratingSince = Math.floor(Date.now() / 1000) - 14 * 86400;
    for (const notice of ratingNotices) {
      if (notice.at < ratingSince || notice.amount === 0) continue;
      const amount = Math.abs(notice.amount);
      list.push({
        id: `rating:${notice.id}${notice.undone ? ':undone' : ''}`,
        kind: 'rating-adjusted',
        from: notice.cheater,
        steamId: '',
        detailKey: notice.undone
          ? 'sys.notif.rating.undone'
          : notice.kind === 'taken'
            ? 'sys.notif.rating.taken'
            : 'sys.notif.rating.given',
        detailParams: { name: notice.cheater || '?', amount: String(amount) },
        at: notice.at,
      });
    }

    return list.sort((a, b) => (b.at || Number.MAX_SAFE_INTEGER) - (a.at || Number.MAX_SAFE_INTEGER));
  }, [roster, party, trades, teamHome, ratingNotices]);

  const unread = items.reduce((count, item) => (seen.has(item.id) ? count : count + 1), 0);

  // Party invites get no badge: there is no Party row in the sidebar to put
  // one on, and the party rail is already on screen on every page.
  const counts = useMemo<NavCounts>(
    () => ({
      trades: items.reduce((count, item) => (item.kind === 'trade-offer' ? count + 1 : count), 0),
      auctions: outbidCount,
      friends: items.reduce((count, item) => (item.kind === 'friend-request' ? count + 1 : count), 0),
      // Invites waiting on the player, or requests waiting on their team --
      // whichever the host counted for this account (team/home `badge`).
      team: teamHome?.badge ?? 0,
    }),
    [items, teamHome, outbidCount],
  );

  // The set of ids currently listed, as a string, so markAllSeen can be a
  // stable callback that still sees the current list.
  const itemsRef = useRef(items);
  itemsRef.current = items;

  const markAllSeen = useCallback(() => {
    setSeen((previous) => {
      const next = new Set(previous);
      for (const item of itemsRef.current) next.add(item.id);
      // Drop ids that are no longer listed, so the set cannot grow forever
      // across a long session.
      const live = new Set(itemsRef.current.map((item) => item.id));
      for (const id of next) if (!live.has(id)) next.delete(id);
      // Rating notices stay listed for days, so their "seen" is kept between
      // launches (the others are answered and go away).
      writeSeenRating(next);
      return next;
    });
  }, []);

  const act = useCallback(
    async (item: Notification, action: 'accept' | 'decline') => {
      setBusy((previous) => new Set(previous).add(item.id));
      try {
        if (item.kind === 'friend-request') {
          await bridge.invoke(action === 'accept' ? 'friends/accept' : 'friends/remove', {
            steamId: item.steamId,
          });
          refreshFriends();
        } else if (item.kind === 'party-invite') {
          const partyId = item.id.slice('party:'.length);
          await bridge.invoke(action === 'accept' ? 'party/accept' : 'party/decline', { partyId });
          // party/state re-reads itself on party.changed, which the launcher
          // emits from its own poll; the command also answers with the new
          // snapshot, which PartyCard applies. Nothing to do here.
        } else if (item.kind === 'team-invite') {
          const inviteId = item.id.slice('team-invite:'.length);
          await bridge.invoke('team/invite-resolve', { inviteId, accept: action === 'accept' });
          refreshTeam();
        } else if (item.kind === 'team-request') {
          const requestId = item.id.slice('team-request:'.length);
          await bridge.invoke('team/request-resolve', { requestId, accept: action === 'accept' });
          refreshTeam();
        } else {
          const tradeId = item.id.slice('trade:'.length);
          await bridge.invoke(action === 'accept' ? 'trade/accept' : 'trade/decline', { tradeId });
          refreshTrades();
        }
      } finally {
        setBusy((previous) => {
          const next = new Set(previous);
          next.delete(item.id);
          return next;
        });
      }
    },
    [refreshFriends, refreshTrades, refreshTeam],
  );

  return { items, unread, counts, markAllSeen, act, busy };
}
