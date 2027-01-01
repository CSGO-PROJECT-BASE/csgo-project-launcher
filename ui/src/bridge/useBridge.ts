// The reads every page uses: matchmaking, inventory, friends, trades, teams,
// profile and more, keeping the last good answer.

import { useCallback, useEffect, useRef, useState } from 'react';
import { YEAR_2026, seasonStatsScope } from '../season';
import { bridge } from './bridge';
import type {
  NewsFeed,
  AuthState,
  CommandTiming,
  StartupTiming,
  ProfileView,
  BridgeStatus,
  CommandName,
  CommandResult,
  EloProfile,
  EventName,
  FriendsView,
  CurrencyOption,
  HostInfo,
  HostStatus,
  InventorySort,
  InventoryView,
  Ladder,
  LadderMode,
  LadderRow,
  MatchmakingState,
  MissionsView,
  PartyView,
  TradeView,
  PlayerSummary,
  ProfileStats,
  StatsMode,
  RecentMatches,
  SeasonRewardTable,
  TeamFeatures,
  TeamHome,
  TeamSeasonsView,
  TeamView,
  LftListView,
} from './types';

/** Shared empty array, so a hook with no refresh events keeps a stable identity. */
const EMPTY_EVENTS: readonly EventName[] = [];

/**
 * The last answer each screen-level read got (22 Oct 2026), shown straight
 * away the next time a page that reads it opens, while the fresh read is on
 * its way. Opening Friends, Missions or the inventory used to start from an
 * empty page every time even though the header and the notifications had read
 * the same things a moment before; now it opens on what was last known and
 * updates in place. Dropped on a sign-in or settings change (the money in
 * these answers is formatted in the chosen currency).
 */
const lastAnswers = new Map<string, unknown>();
function rememberAnswer(key: string, value: unknown): void {
  lastAnswers.set(key, value);
}
function lastAnswer<T>(key: string): T | null {
  return (lastAnswers.get(key) as T | undefined) ?? null;
}
bridge.on('auth.changed', () => lastAnswers.clear());
bridge.on('settings.changed', () => lastAnswers.clear());

/**
 * Re-reads that wait while the page is hidden (22 Oct 2026).
 *
 * While a game covers the launcher, the launcher hides its page (see
 * web_view_host_game_watch.cpp, update_page_visibility) so it stops drawing. Change
 * notices still arrive -- a match's drops alone send a run of inventory
 * notices -- and each one used to re-read and re-render the whole backpack,
 * the missions board and the rest on a page nobody could see, on the CPU the
 * game was using. Now a notice that arrives while the page is hidden only
 * marks the read as due, and every due read runs once, the moment the page
 * is shown again. Reads asked for while visible are unchanged.
 */
const waitingForShow = new Set<() => void>();
if (typeof document !== 'undefined') {
  document.addEventListener('visibilitychange', () => {
    if (document.visibilityState === 'hidden' || waitingForShow.size === 0) return;
    const due = [...waitingForShow];
    waitingForShow.clear();
    for (const run of due) run();
  });
}
/**
 * The community host window's own re-reads (8 Nov 2026).
 *
 * The host window said "Not hosting" and "Backend: Offline" while it was
 * hosting: it had read its status once, before the database connected, and
 * the change notice that should have made it read again never got through
 * (a window nobody is looking at on a VPS, or a page that had not reported
 * ready yet). The host window is the one place where a stale status sends
 * somebody looking for a fault that is not there, so there these two cheap
 * reads are simply asked again every few seconds, whether the window is in
 * front or not. The player launcher never sets this.
 */
let hostWindowPollMs = 0;
const HOST_WINDOW_POLLED: ReadonlySet<CommandName> = new Set<CommandName>(['client/status', 'host/status']);
export function setHostWindowPolling(milliseconds: number): void {
  hostWindowPollMs = milliseconds > 0 ? milliseconds : 0;
}

function whenShown(run: () => void): void {
  if (typeof document !== 'undefined' && document.visibilityState === 'hidden') {
    waitingForShow.add(run);
    return;
  }
  run();
}

/**
 * Keeps answers in the order they were asked for (7 Oct 2026).
 *
 * The launcher answers from several worker threads, so two reads sent a
 * moment apart can come back the wrong way round. Before this, the older
 * answer simply overwrote the newer one and the screen showed a stale queue
 * state, wallet or party until the next change notice.
 *
 * Every read takes a ticket when it is sent. An answer is shown unless one
 * with a later ticket has already been shown. Answers in between are still
 * shown, so a burst of reads cannot leave the screen waiting for the last.
 */
function inOrder(): { start: () => number; accept: (ticket: number) => boolean; supersede: () => void } {
  let started = 0;
  let shown = 0;
  return {
    start: () => {
      started += 1;
      return started;
    },
    accept: (ticket) => {
      if (ticket < shown) return false;
      shown = ticket;
      return true;
    },
    // Something newer than every read still on its way has just been shown.
    supersede: () => {
      started += 1;
      shown = started;
    },
  };
}

/** Current bridge state, so the shell can say plainly when it has no client. */
export function useBridgeStatus(): BridgeStatus {
  const [status, setStatus] = useState<BridgeStatus>(bridge.status);
  useEffect(() => bridge.onStatusChange(setStatus), []);
  return status;
}

/**
 * Subscribes to a native event for the lifetime of the component.
 * Handlers are kept in a ref-free closure on purpose: `on` returns its own
 * unsubscribe, so the effect stays a one-liner and cannot leak.
 */
export function useBridgeEvent(event: EventName, handler: (payload: unknown) => void): void {
  useEffect(() => bridge.on(event, handler), [event, handler]);
}

/**
 * Reads one command when the bridge becomes ready, and again whenever the
 * launcher says that state changed.
 *
 * Not a general-purpose fetcher: no caching, no retry, and deliberately no
 * polling. A hook that quietly re-polled on a timer would paper over a missing
 * event rather than surface it -- and would keep doing work forever for state
 * that changes twice a session.
 */
function useCommandOnce<K extends CommandName>(
  command: K,
  status: BridgeStatus,
  /**
   * The event, or events, that invalidate this read.
   *
   * An array is allowed because state does not always have exactly one owner:
   * `player/summary` carries both the wallet (which moves with the inventory)
   * and the presence (which moves with the client's status), and listing only
   * one of those was a real bug -- changing your status updated nothing on
   * screen, because the command that carries presence was never re-read.
   *
   * Passed as a literal array at every call site, which would be a new
   * identity on every render and re-subscribe forever; `refreshKey` below
   * collapses it to a string so the effect depends on the CONTENTS.
   */
  refreshOn?: EventName | readonly EventName[],
  /**
   * Bumped by a caller to force a re-read.
   *
   * A plain async call from the caller could land after an unmount or out of
   * order with the effect's own read; routing every read through this one
   * effect means one cancellation rule. Same device useFriends and useTrades
   * already use, hoisted here so any command can have it.
   */
  nonce = 0,
): { data: CommandResult<K> | null; error: string | null } {
  const [data, setData] = useState<CommandResult<K> | null>(() => lastAnswer<CommandResult<K>>(command));
  const [error, setError] = useState<string | null>(null);

  const events: readonly EventName[] =
    refreshOn === undefined ? EMPTY_EVENTS : Array.isArray(refreshOn) ? refreshOn : [refreshOn as EventName];
  const refreshKey = events.join('|');

  useEffect(() => {
    if (status !== 'ready') {
      setData(null);
      setError(null);
      return;
    }
    let cancelled = false;
    // 7 Oct 2026: an answer asked for earlier never replaces one asked for later.
    const order = inOrder();

    const read = () => {
      const ticket = order.start();
      bridge
        .invoke(command)
        .then((result) => {
          rememberAnswer(command, result);
          if (!cancelled && order.accept(ticket)) {
            setData(result as CommandResult<K>);
            setError(null);
          }
        })
        .catch((reason: unknown) => {
          if (!cancelled && order.accept(ticket)) {
            setData(null);
            setError(reason instanceof Error ? reason.message : String(reason));
          }
        });
    };

    read();
    // One subscription per event, unsubscribed together. Two events firing
    // close together each schedule a read; the `cancelled` flag and React's
    // own state batching make the extra one harmless, and de-duplicating them
    // would mean holding a timer -- which is the polling this hook exists to
    // avoid, wearing a different hat.
    const readWhenShown = () => whenShown(read);
    const unsubscribes = events.map((event) => bridge.on(event, readWhenShown));
    const pollTimer =
      hostWindowPollMs > 0 && HOST_WINDOW_POLLED.has(command) ? window.setInterval(read, hostWindowPollMs) : 0;
    return () => {
      cancelled = true;
      if (pollTimer) window.clearInterval(pollTimer);
      waitingForShow.delete(read);
      for (const unsubscribe of unsubscribes) unsubscribe();
    };
    // `events` is rebuilt every render; refreshKey is its stable content hash.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [command, status, refreshKey, nonce]);

  return { data, error };
}

/**
 * Identity of the running launcher, straight from C++ (`host/status`).
 *
 * Every field is read from the native side -- the build stamp CMake baked into
 * the exe, whether this is the admin build, the coordinator URL the client
 * actually resolved. Nothing here is a constant typed into the web app.
 */
export function useHostInfo(status: BridgeStatus): {
  info: HostInfo | null;
  error: string | null;
} {
  const { data, error } = useCommandOnce('host/status', status);
  return { info: data, error };
}

/**
 * The 5v5 team mode's release gate, as the HOST answers it for this account.
 *
 * `null` while unanswered; a page or a sidebar row that depends on it renders
 * nothing until the answer lands, and nothing at all when `teamMode` is false
 * -- not a disabled row, not a greyed button: the DOM does not carry it. The
 * launcher holds a 30-second cache and drops it on team.update (an admin
 * flipped a key) and on a sign-in change; those are also this hook's refresh
 * events, so the sidebar follows the host within a second of a flip.
 */
export function useTeamFeatures(status: BridgeStatus): {
  features: TeamFeatures | null;
  /** Shorthand for `features?.teamMode === true`. */
  teamMode: boolean;
  /** 24 Dec 2026: the answer could not be read (not a real "no"); being asked again. */
  unreadable: boolean;
} {
  const [nonce, setNonce] = useState(0);
  const { data, error } = useCommandOnce(
    'team/features',
    status,
    ['team.update', 'auth.changed', 'client.status-changed'],
    nonce,
  );
  // 24 Dec 2026 (review): an answer the host could not give is asked again
  // every READ_RETRY_MS until a real one lands. The launcher never caches it.
  const unreadable = status === 'ready' && (error !== null || data?.unreadable === true);
  useEffect(() => {
    if (!unreadable) return;
    const retry = window.setInterval(() => setNonce((value) => value + 1), READ_RETRY_MS);
    return () => window.clearInterval(retry);
  }, [unreadable]);
  return { features: data, teamMode: data?.teamMode === true, unreadable };
}

/** How soon a failed read that decides the Major pick is asked again. */
export const READ_RETRY_MS = 15_000;

/**
 * The signed-in player's team situation (team/home): their team and roster,
 * or the invites and requests waiting on them. Re-reads on team.update and
 * on a sign-in change; `enabled` false (the gate is shut) reads nothing.
 */
export function useTeamHome(status: BridgeStatus, enabled = true): {
  home: TeamHome | null;
  error: string | null;
  refresh: () => void;
} {
  const [nonce, setNonce] = useState(0);
  const refresh = useCallback(() => setNonce((value) => value + 1), []);
  const { data, error } = useCommandOnce(
    'team/home',
    enabled ? status : 'connecting',
    ['team.update', 'auth.changed', 'inventory.changed', 'mm.changed', 'matches.changed'],
    nonce,
  );
  return { home: data, error, refresh };
}

/** One team by id (team/get). Re-reads on team.update. */
export function useTeamView(status: BridgeStatus, teamId: string): {
  view: TeamView | null;
  error: string | null;
  refresh: () => void;
} {
  const [view, setView] = useState<TeamView | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [nonce, setNonce] = useState(0);
  const refresh = useCallback(() => setNonce((value) => value + 1), []);

  useEffect(() => {
    if (status !== 'ready' || !teamId) {
      setView(null);
      setError(null);
      return;
    }
    let cancelled = false;
    const read = () => {
      bridge
        .invoke('team/get', { teamId })
        .then((result) => {
          if (!cancelled) {
            setView(result);
            setError(null);
          }
        })
        .catch((reason: unknown) => {
          if (!cancelled) setError(reason instanceof Error ? reason.message : String(reason));
        });
    };
    read();
    const stop = bridge.on('team.update', read);
    return () => {
      cancelled = true;
      stop();
    };
  }, [status, teamId, nonce]);

  return { view, error, refresh };
}

/** Everyone looking for a team (team/lft-list). Re-reads on team.update. */
export function useLftList(status: BridgeStatus, enabled = true): {
  list: LftListView | null;
  error: string | null;
} {
  const { data, error } = useCommandOnce('team/lft-list', enabled ? status : 'connecting', 'team.update');
  return { list: data, error };
}

/** The team seasons a player may see. Re-reads on team.update. */
export function useTeamSeasons(status: BridgeStatus, enabled = true): {
  seasons: TeamSeasonsView | null;
  error: string | null;
} {
  const { data, error } = useCommandOnce('team/seasons', enabled ? status : 'connecting', 'team.update');
  return { seasons: data, error };
}

/**
 * The launcher's own Steam/database/backend state (`client/status`), read from
 * the same InventoryManager::Status the GDI client reads. This is what gates
 * the admin navigation: the flag comes from the host's admin_whitelist table,
 * and the server re-checks it on every request regardless of what the UI shows.
 */
export function useClientStatus(status: BridgeStatus): {
  client: HostStatus | null;
  error: string | null;
} {
  // The backend connects seconds after the window opens, so the first read
  // catches a client that has only detected Steam. The nudge is what turns
  // that into the finished picture without polling for it.
  const { data, error } = useCommandOnce('client/status', status, 'client.status-changed');
  return { client: data, error };
}

/**
 * A running tally of coordinator events, for the Diagnostics page.
 *
 * Counting is all it does. Each of these is a nudge with no payload, so there
 * is nothing to display but the fact that the channel is alive -- and that is
 * exactly what someone reading a diagnostics page wants to know.
 */
export function useCoordinatorEvents(status: BridgeStatus): {
  count: number;
  last: EventName | null;
} {
  const [state, setState] = useState<{ count: number; last: EventName | null }>({
    count: 0,
    last: null,
  });

  useEffect(() => {
    if (status !== 'ready') {
      setState({ count: 0, last: null });
      return;
    }
    const names: EventName[] = [
      'coordinator.hello',
      'bootstrap.health',
      'bootstrap.warning',
      'session.created',
      'lobby.created',
      'lobby.joined',
      'steam.connected',
      'steam.error',
      'mm.state',
      'party.state',
      'inv.update',
      'player.banned',
    ];
    const stops = names.map((name) =>
      bridge.on(name, () => {
        setState((previous) => ({ count: previous.count + 1, last: name }));
      }),
    );
    return () => {
      for (const stop of stops) stop();
    };
  }, [status]);

  return state;
}

/** The signed-in player. Re-read when the launcher says its state changed. */
export function usePlayerSummary(status: BridgeStatus): {
  player: PlayerSummary | null;
  error: string | null;
} {
  // This one command carries three things that move independently, so it
  // follows all three:
  //
  //   walletCredits  - a trade or an admin grant  -> inventory.changed
  //   presence       - the status picker, or the launcher observing a match
  //                    or a queue                 -> client.status-changed
  //   friendCount    - somebody accepting or removing you -> social.changed
  //
  // Only `inventory.changed` was listed, which is why the presence picker
  // appeared to do nothing: presence/set succeeded, the launcher emitted
  // client.status-changed, and the one command that carries the new presence
  // was never re-read -- so the dot and the label kept showing the old state
  // until something unrelated happened to touch the inventory.
  const { data, error } = useCommandOnce('player/summary', status, [
    'inventory.changed',
    'client.status-changed',
    'social.changed',
    // The wallet on this view is a string the launcher formatted, so a
    // currency change makes it stale in a way no re-render can fix.
    'settings.changed',
  ]);
  return { player: data, error };
}

/**
 * The community news feed.
 *
 * Read once per session. News is written by a human on a website; it does not
 * change while somebody is looking at a launcher, and there is no event for it
 * -- so this neither polls nor subscribes. Reopening the launcher is the
 * refresh, which is also how every other client in this genre treats it.
 */
export function useNews(status: BridgeStatus): {
  news: NewsFeed | null;
  error: string | null;
} {
  const { data, error } = useCommandOnce('news/list', status);
  return { news: data, error };
}

/**
 * The skill-rating profile.
 *
 * Read once. It changes when a match ends, and the launcher has no event for
 * that yet -- so rather than poll, the page shows what it read and says
 * nothing it cannot support.
 */
export function useEloProfile(status: BridgeStatus): {
  elo: EloProfile | null;
  error: string | null;
} {
  const { data, error } = useCommandOnce('elo/profile', status);
  return { elo: data, error };
}

/**
 * The end-of-season reward table.
 *
 * Read once. It changes when an admin edits it, which is rare and which no
 * event announces -- so rather than poll a table that moves twice a year, the
 * tab shows what it read when it was opened. Re-opening it re-reads.
 */
export function useSeasonRewards(status: BridgeStatus): {
  rewards: SeasonRewardTable | null;
  error: string | null;
} {
  // Read once per visit, plus whenever the display currency moves: every
  // figure in this table is money the launcher formatted.
  // An admin moving the season's dates announces it as shop.changed.
  const { data, error } = useCommandOnce('season-rewards/table', status, ['settings.changed', 'shop.changed']);
  return { rewards: data, error };
}

/**
 * The mission board.
 *
 * A read of the host's answer -- progress from elo_history, claims from the
 * wallet ledger, rewards from the admin table -- and nothing else, so it is
 * safe to re-read on every nudge that could have moved any of the three: a
 * match ending (mm.changed, matches.changed), the wallet moving (inventory.changed), an admin
 * changing a reward (missions.changed), the currency changing.
 */
export function useMissions(status: BridgeStatus): {
  board: MissionsView | null;
  error: string | null;
  refresh: () => void;
} {
  // Follows the inventory: the wallet is on this view, and claiming a mission
  // moves it. `refresh` is for the claim itself, which needs the board re-read
  // the moment it lands rather than whenever the event arrives.
  const [nonce, setNonce] = useState(0);
  const refresh = useCallback(() => setNonce((value) => value + 1), []);
  const { data, error } = useCommandOnce(
    'missions/list',
    status,
    ['inventory.changed', 'settings.changed', 'mm.changed', 'matches.changed', 'missions.changed'],
    nonce,
  );
  return { board: data, error, refresh };
}

/**
 * The community roster.
 *
 * Unlike every other hook here this one exposes `refresh`, because the page has
 * two reasons to re-read and they are not the same reason. The launcher's poll
 * pushes `social.changed` when someone else does something; `refresh` is for
 * when YOU just did something and should not wait up to ten seconds to see it.
 *
 * Still no polling on this side. Both paths are edge-triggered.
 */
export function useFriends(status: BridgeStatus): {
  roster: FriendsView | null;
  error: string | null;
  refresh: () => void;
} {
  const [roster, setRoster] = useState<FriendsView | null>(() => lastAnswer<FriendsView>('friends/list'));
  const [error, setError] = useState<string | null>(null);
  // Bumped to force the effect to re-run. A plain async call from the caller
  // could land after an unmount or out of order with the effect's own read;
  // routing every read through one effect means one cancellation rule.
  const [nonce, setNonce] = useState(0);

  const refresh = useCallback(() => setNonce((value) => value + 1), []);

  useEffect(() => {
    if (status !== 'ready') {
      setRoster(null);
      setError(null);
      return;
    }
    let cancelled = false;
    // 7 Oct 2026: an answer asked for earlier never replaces one asked for later.
    const order = inOrder();

    const read = () => {
      const ticket = order.start();
      bridge
        .invoke('friends/list')
        .then((result) => {
          rememberAnswer('friends/list', result);
          if (cancelled || !order.accept(ticket)) return;
          setRoster(result);
          setError(null);
        })
        .catch((reason: unknown) => {
          if (cancelled || !order.accept(ticket)) return;
          // The roster is left in place on a failed refresh. Blanking a list
          // the player is looking at because one poll failed would be worse
          // than showing the last known good one beside the error.
          setError(reason instanceof Error ? reason.message : String(reason));
        });
    };

    read();
    const unsubscribe = bridge.on('social.changed', () => whenShown(read));
    return () => {
      cancelled = true;
      waitingForShow.delete(read);
      unsubscribe();
    };
  }, [status, nonce]);

  return { roster, error, refresh };
}

/**
 * Queue and lobby state.
 *
 * Re-read when the coordinator says so -- `mm.state` is its own nudge, already
 * forwarded to this page -- and never on a timer. `apply` is how an intent's
 * reply gets in: pressing Find Match returns the new snapshot, so the button
 * does not have to ask again to find out what it did.
 */
export function useMatchmaking(status: BridgeStatus): {
  mm: MatchmakingState | null;
  error: string | null;
  apply: (next: MatchmakingState) => void;
} {
  const [mm, setMm] = useState<MatchmakingState | null>(null);
  const [error, setError] = useState<string | null>(null);
  // 7 Oct 2026: an answer asked for earlier never replaces one asked for
  // later, and a read still on its way when a button's own reply is shown is
  // dropped (it was asked before the button was pressed).
  const [order] = useState(inOrder);

  useEffect(() => {
    if (status !== 'ready') {
      setMm(null);
      setError(null);
      return;
    }
    let cancelled = false;

    const read = () => {
      const ticket = order.start();
      bridge
        .invoke('mm/state')
        .then((result) => {
          if (cancelled || !order.accept(ticket)) return;
          setMm(result);
          setError(null);
        })
        .catch((reason: unknown) => {
          if (cancelled || !order.accept(ticket)) return;
          // THE LAST SNAPSHOT IS KEPT, and the error is shown beside it.
          //
          // This used to `setMm(null)`, reasoning that a queue position which
          // may no longer exist is worse than saying the line went quiet. That
          // is defensible for a queue card and was catastrophic for the accept
          // prompt: MatchAcceptGate renders nothing without a snapshot, so one
          // failed read took the prompt off the screen mid-countdown -- and
          // during a ready check where nobody had accepted yet, no further
          // `mm.changed` was emitted to bring it back. The player was shown
          // nothing and missed the match.
          //
          // Keeping it is safe in both directions now. If the state really did
          // move on, the launcher's poll says so within a second (mm/state is
          // served from that poll's own snapshot, so this read barely touches
          // the network any more), and a prompt for a match that is gone fails
          // on Accept with the host's own words, which the gate already shows.
          // Callers that care render `error` alongside -- Play.tsx already
          // does -- which is strictly more informative than a blank card.
          setError(reason instanceof Error ? reason.message : String(reason));
        });
    };

    read();
    // `mm.changed`, not the coordinator's `mm.state`. The launcher polls and
    // tells this page when the snapshot actually moved, so a missing nudge
    // cannot strand it on a stale phase.
    // `mm.counts` is the public figures on the same snapshot (19 Dec 2026).
    const unsubscribe = bridge.on('mm.changed', read);
    const unsubscribeCounts = bridge.on('mm.counts', read);
    return () => {
      cancelled = true;
      unsubscribe();
      unsubscribeCounts();
    };
  }, [status, order]);

  const apply = useCallback((next: MatchmakingState) => {
    order.supersede();
    setMm(next);
    setError(null);
  }, [order]);

  return { mm, error, apply };
}

/**
 * Recent scored maps.
 *
 * Refreshed when the coordinator reports a state change, because that is when a
 * match has just ended -- which is the only time this list moves.
 */
export function useRecentMatches(status: BridgeStatus): {
  history: RecentMatches | null;
  error: string | null;
} {
  const { data, error } = useCommandOnce('matches/recent', status, ['mm.changed', 'matches.changed']);
  return { history: data, error };
}

/**
 * The party.
 *
 * Same shape as useMatchmaking, and for the same reason: `apply` lets an
 * intent's reply land without a second round trip, and `party.changed` covers
 * what someone else did -- which for a party is most of it.
 */
export function useParty(status: BridgeStatus): {
  party: PartyView | null;
  error: string | null;
  apply: (next: PartyView) => void;
} {
  const [party, setParty] = useState<PartyView | null>(null);
  const [error, setError] = useState<string | null>(null);
  // 24 Dec 2026 (review): a failed read is asked again every READ_RETRY_MS
  // (the last roster is still kept meanwhile).
  const [nonce, setNonce] = useState(0);
  const failing = error !== null;
  useEffect(() => {
    if (!failing) return;
    const retry = window.setInterval(() => setNonce((value) => value + 1), READ_RETRY_MS);
    return () => window.clearInterval(retry);
  }, [failing]);
  // 7 Oct 2026: an answer asked for earlier never replaces one asked for
  // later, and a read still on its way when a button's own reply is shown is
  // dropped (it was asked before the button was pressed).
  const [order] = useState(inOrder);

  useEffect(() => {
    if (status !== 'ready') {
      setParty(null);
      setError(null);
      return;
    }
    let cancelled = false;

    const read = () => {
      const ticket = order.start();
      bridge
        .invoke('party/state')
        .then((result) => {
          if (cancelled || !order.accept(ticket)) return;
          setParty(result);
          setError(null);
        })
        .catch((reason: unknown) => {
          if (cancelled || !order.accept(ticket)) return;
          // Unlike the queue, the last roster is KEPT on a failed read. A
          // party that briefly could not be fetched has not disbanded, and
          // blanking the card would say that it had.
          setError(reason instanceof Error ? reason.message : String(reason));
        });
    };

    read();
    const unsubscribe = bridge.on('party.changed', read);
    return () => {
      cancelled = true;
      unsubscribe();
    };
  }, [status, order, nonce]);

  const apply = useCallback((next: PartyView) => {
    order.supersede();
    setParty(next);
    setError(null);
  }, [order]);

  return { party, error, apply };
}

/**
 * The community ladder, live or for one past season.
 *
 * Read once per visit, and again whenever the season changes. It moves when
 * matches end elsewhere, and there is no event for that -- so rather than poll
 * a table of every ranked player, the page shows what it read. Leaving and
 * returning re-reads it.
 *
 * `season` 0 is the live ladder. A past season's rows never change, so the
 * native cache behind this makes flicking through history free after the first
 * look at each one.
 *
 * The previous rows are KEPT while a new season loads: blanking the table for
 * a frame every time somebody moves the picker reads as the ladder breaking.
 */
export function useLeaderboard(
  status: BridgeStatus,
  season = 0,
  mode: LadderMode = 'competitive',
): { players: LadderRow[] | null; seasons: number[]; loading: boolean; error: string | null } {
  const [ladder, setLadder] = useState<Ladder | null>(null);
  const [loading, setLoading] = useState(false);
  const [error, setError] = useState<string | null>(null);

  useEffect(() => {
    if (status !== 'ready') {
      setLadder(null);
      setError(null);
      return;
    }
    let cancelled = false;
    setLoading(true);
    bridge
      .invoke('elo/leaderboard', { season, mode })
      .then((result) => {
        if (cancelled) return;
        setLadder(result);
        setError(null);
      })
      .catch((reason: unknown) => {
        if (cancelled) return;
        setError(reason instanceof Error ? reason.message : String(reason));
      })
      .finally(() => {
        if (!cancelled) setLoading(false);
      });
    return () => {
      cancelled = true;
    };
  }, [status, season, mode]);

  return {
    // Only the rows for the season and ladder that were asked for; a stale
    // table under a new heading would be worse than an empty one.
    players:
      ladder === null
        ? null
        : ladder.season === season && (ladder.mode ?? 'competitive') === mode
          ? ladder.players
          : null,
    seasons: ladder?.seasons ?? [],
    loading,
    error,
  };
}

/**
 * One player's totals for one season.
 *
 * `season` 0 reads nothing: the all-seasons totals already arrived with
 * profile/view, and asking the host to compute them a second time so the page
 * could ignore the copy it holds would be a round trip for no new fact.
 *
 * `mode` (14 Nov 2026): that mode's totals only (5v5 or Wingman). Without
 * it, every map together, as before.
 */
export function useSeasonStats(
  status: BridgeStatus,
  steamId: string,
  season: number,
  mode?: StatsMode,
): { stats: ProfileStats | null; loading: boolean; error: string | null } {
  const [stats, setStats] = useState<ProfileStats | null>(null);
  const [loading, setLoading] = useState(false);
  const [error, setError] = useState<string | null>(null);

  useEffect(() => {
    setStats(null);
    setError(null);
    if (status !== 'ready' || (season <= 0 && season !== YEAR_2026)) return;
    let cancelled = false;
    setLoading(true);
    bridge
      .invoke('elo/season-stats', { steamId, ...seasonStatsScope(season), ...(mode ? { mode } : {}) })
      .then((result) => {
        if (cancelled) return;
        setStats(result.stats);
        setError(null);
      })
      .catch((reason: unknown) => {
        if (cancelled) return;
        setError(reason instanceof Error ? reason.message : String(reason));
      })
      .finally(() => {
        if (!cancelled) setLoading(false);
      });
    return () => {
      cancelled = true;
    };
  }, [status, steamId, season, mode]);

  return { stats, loading, error };
}

/**
 * The inventory.
 *
 * Re-read when the sort, filter or currency changes, and again whenever a price
 * lookup lands. The filter is DEBOUNCED here rather than in the page: typing
 * "aw" into a thousand-item inventory should not run three native sorts, and
 * the page should not have to know that.
 *
 * The previous list is kept while a re-read is in flight, so changing the sort
 * does not blank the grid for a frame.
 */
export function useInventory(
  status: BridgeStatus,
  sort: InventorySort,
  filter: string,
  currency: string,
): { inventory: InventoryView | null; error: string | null; loading: boolean; refresh: () => void } {
  const [inventory, setInventory] = useState<InventoryView | null>(() =>
    lastAnswer<InventoryView>(`inventory/list ${sort}|${filter}|${currency}`),
  );
  const [error, setError] = useState<string | null>(null);
  const [loading, setLoading] = useState(false);
  const [nonce, setNonce] = useState(0);
  const [debouncedFilter, setDebouncedFilter] = useState(filter);

  useEffect(() => {
    const timer = window.setTimeout(() => setDebouncedFilter(filter), 200);
    return () => window.clearTimeout(timer);
  }, [filter]);

  const refresh = useCallback(() => setNonce((value) => value + 1), []);

  // A price landing must not restart the debounce or clear the grid, so the
  // nudge path re-reads without touching `loading`.
  const quietRead = useRef(false);

  useEffect(() => {
    if (status !== 'ready') {
      setInventory(null);
      setError(null);
      return;
    }
    let cancelled = false;
    // 7 Oct 2026: an answer asked for earlier never replaces one asked for later.
    const order = inOrder();

    const read = () => {
      const ticket = order.start();
      if (!quietRead.current) setLoading(true);
      bridge
        .invoke('inventory/list', { sort, filter: debouncedFilter, currency })
        .then((result) => {
          rememberAnswer(`inventory/list ${sort}|${debouncedFilter}|${currency}`, result);
          if (cancelled || !order.accept(ticket)) return;
          setInventory(result);
          setError(null);
        })
        .catch((reason: unknown) => {
          if (cancelled || !order.accept(ticket)) return;
          setError(reason instanceof Error ? reason.message : String(reason));
        })
        .finally(() => {
          if (!cancelled) setLoading(false);
          quietRead.current = false;
        });
    };

    read();
    // A price landing and the inventory itself changing both mean "read
    // again", and neither should restart the debounce or blank the grid.
    const readQuietly = () => {
      quietRead.current = true;
      read();
    };
    const stops = [
      bridge.on('inventory.prices', () => whenShown(readQuietly)),
      bridge.on('inventory.changed', () => whenShown(readQuietly)),
    ];
    return () => {
      cancelled = true;
      waitingForShow.delete(readQuietly);
      for (const stop of stops) stop();
    };
  }, [status, sort, debouncedFilter, currency, nonce]);

  return { inventory, error, loading, refresh };
}

/** The currency picker's options, read once. */
export function useCurrencies(status: BridgeStatus): CurrencyOption[] {
  const { data } = useCommandOnce('inventory/currencies', status);
  return data ? data.currencies : [];
}

/**
 * The trade centre.
 *
 * `refresh` after every action, because an offer you just accepted has moved
 * from pending to history and both lists change together. `inventory.changed`
 * covers the other half: when somebody else accepts YOUR offer the items move,
 * the launcher notices, and this list is stale for the same reason the grid is.
 *
 * An offer that has only been SENT moves nothing, so the inventory poll cannot
 * see it and the backend broadcasts nothing when a trade is created. The
 * launcher fingerprints the offer list on its ten-second tick instead and emits
 * `trade.changed`; this listens to both.
 *
 * Reads are DEBOUNCED and SINGLE-FLIGHT. `trade/list` is one of the most
 * expensive commands the launcher has (a full backend round trip, and this
 * account's list is large), and `inventory.changed` fires once per unbox --
 * a player opening cases produces a burst of them. Before this guard, every
 * event queued another full read behind the last one; the bridge workers
 * saturated, queue delays passed the 15s call timeout, and every OTHER panel
 * (shop, matchmaking, profiles) reported "timed out". Now a burst collapses
 * to: one read in flight, at most one more remembered for when it settles.
 */
/**
 * One shared wait for every copy of useTrades on screen.
 *
 * The header's notifications keep one copy alive on every page and the Trade
 * Center has its own. Each used to wait 1.5 seconds by itself and then ask,
 * a moment apart, so every change to the offer list cost two full trips to
 * the host for the same answer. Now they wait together and ask in the same
 * instant, which the bridge sends as one request (see SHAREABLE_READS).
 */
const waitingTradeReads = new Set<() => void>();
let tradeReadTimer: number | undefined;

function scheduleTradeRead(read: () => void): void {
  waitingTradeReads.add(read);
  window.clearTimeout(tradeReadTimer);
  tradeReadTimer = window.setTimeout(() => {
    const reads = [...waitingTradeReads];
    waitingTradeReads.clear();
    for (const run of reads) run();
  }, 1500);
}

export function useTrades(status: BridgeStatus): {
  trades: TradeView | null;
  error: string | null;
  refresh: () => void;
} {
  const [trades, setTrades] = useState<TradeView | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [nonce, setNonce] = useState(0);

  const refresh = useCallback(() => setNonce((value) => value + 1), []);

  useEffect(() => {
    if (status !== 'ready') {
      setTrades(null);
      setError(null);
      return;
    }
    let cancelled = false;
    let inFlight = false;
    let dirty = false;

    const read = () => {
      if (cancelled) return;
      if (inFlight) {
        // Remember that the list moved again while we were reading it, and
        // read once more when this one settles -- never queue a third.
        dirty = true;
        return;
      }
      inFlight = true;
      dirty = false;
      bridge
        .invoke('trade/list')
        .then((result) => {
          if (cancelled) return;
          setTrades(result);
          setError(null);
        })
        .catch((reason: unknown) => {
          if (cancelled) return;
          setError(reason instanceof Error ? reason.message : String(reason));
        })
        .finally(() => {
          inFlight = false;
          if (!cancelled && dirty) scheduleRead();
        });
    };

    // Trailing-edge debounce: a burst of change events becomes one read,
    // issued shortly after the burst goes quiet.
    const scheduleRead = () => {
      if (cancelled) return;
      scheduleTradeRead(read);
    };

    // The mount read goes out immediately -- the debounce exists for event
    // bursts, not for the first paint.
    read();
    // NOT `inventory.changed`, and that removal is a measured fix.
    //
    // The reasoning for listening to it was "an inventory change is also a
    // trade change: the offer that moved those items has just left the pending
    // list". True when a trade is accepted. Meaningless for an unbox -- and an
    // unbox is by far the commonest inventory change there is.
    //
    // What it cost, from a 19-unbox soak: `trade/list` is the most expensive
    // command the launcher has (median 290ms, peak 713ms, a full round trip to
    // the host), and this listener fired it ONCE PER UNBOX, 1.5s later. That
    // landed squarely on the next case being opened: every unbox over 300ms in
    // that log sits directly behind a trade/list, the worst at 1073ms against a
    // 193ms median. The debounce and single-flight guard below were added to
    // survive this burst; they made it cheaper without making it necessary.
    //
    // Nothing is lost by dropping it. Accepting or declining calls refresh()
    // directly (TradeCenter), and an offer created, accepted or withdrawn by
    // SOMEBODY ELSE is caught by the launcher's own fingerprint poll, which
    // emits `trade.changed` from the same ten-second tick that would have
    // produced the `inventory.changed` this used to ride on.
    //
    // This hook is also mounted in notifications.ts, so it is live on every
    // page -- which is why the cost was paid whether or not the player was
    // anywhere near the Trade Center.
    //
    // An offer somebody merely SENT moves no items at all, which is why the
    // launcher polls the offer list and says so separately.
    const stopTrades = bridge.on('trade.changed', scheduleRead);
    // Every cash figure on an offer is a formatted string, so the display
    // currency moving is a re-read like any other change to the list.
    const stopSettings = bridge.on('settings.changed', scheduleRead);
    return () => {
      cancelled = true;
      waitingTradeReads.delete(read);
      stopTrades();
      stopSettings();
    };
  }, [status, nonce]);

  return { trades, error, refresh };
}

/**
 * One player's page.
 *
 * Deliberately a single command with a single loading state: four independent
 * reads would be four chances to show a profile half-belonging to whoever was
 * on screen a moment ago. The classic client made the same choice for the same
 * reason (see request_profile_snapshot).
 *
 * `steamId` empty means the signed-in player. Changing it CLEARS the previous
 * snapshot rather than leaving it up while the new one loads -- showing the
 * last player's inventory under a new name is worse than showing nothing, and
 * begin_profile_view says so on the native side too.
 *
 * `inventory.changed` re-reads: a trade or a grant changes what the page is
 * showing, and on your own profile it changes it about you.
 */
export function useProfile(
  status: BridgeStatus,
  steamId: string,
  /**
   * 7 Oct 2026: false for a page that shows none of the backpack (the Stats
   * page). This is the launcher's heaviest read and it carries the whole
   * inventory; following inventory changes there re-ran it on every unbox
   * and every drop for figures that had not moved.
   */
  followInventory = true,
): {
  profile: ProfileView | null;
  loading: boolean;
  error: string | null;
  refresh: () => void;
} {
  const [profile, setProfile] = useState<ProfileView | null>(null);
  const [loading, setLoading] = useState(false);
  const [error, setError] = useState<string | null>(null);
  const [nonce, setNonce] = useState(0);

  const refresh = useCallback(() => setNonce((value) => value + 1), []);

  // 7 Oct 2026: the page is cleared when it is about a DIFFERENT player (or
  // the launcher is not connected), and no longer on every refresh. Refresh,
  // add friend, save bio and rename all blanked the whole page to "Loading"
  // and rebuilt every chart on it; now the old page stays until the new
  // answer replaces it.
  useEffect(() => {
    setProfile(null);
    setError(null);
  }, [steamId]);

  useEffect(() => {
    if (status !== 'ready') {
      setProfile(null);
      setError(null);
      return;
    }
    let cancelled = false;
    // An answer asked for earlier never replaces one asked for later.
    const order = inOrder();

    const read = () => {
      const ticket = order.start();
      setLoading(true);
      bridge
        .invoke('profile/view', { steamId })
        .then((result) => {
          if (cancelled || !order.accept(ticket)) return;
          setProfile(result);
          setError(null);
        })
        .catch((reason: unknown) => {
          if (cancelled || !order.accept(ticket)) return;
          setError(reason instanceof Error ? reason.message : String(reason));
        })
        .finally(() => {
          if (!cancelled) setLoading(false);
        });
    };

    read();
    const stopInventory = followInventory ? bridge.on('inventory.changed', read) : () => undefined;
    // Wallet, MVP payout and every price on the backpack panel are formatted
    // strings; a currency change is a re-read, not a re-render.
    const stopSettings = bridge.on('settings.changed', read);
    return () => {
      cancelled = true;
      stopInventory();
      stopSettings();
    };
  }, [status, steamId, nonce, followInventory]);

  return { profile, loading, error, refresh };
}

/**
 * Who is signed in, if anyone.
 *
 * This is what decides whether the app shows the client or the sign-in screen,
 * so it is read once at startup and again on `auth.changed` -- never polled. A
 * refusal emits that event too: being told "this account is suspended" is a
 * state change even though nobody signed in.
 */
export function useAuth(status: BridgeStatus): {
  auth: AuthState | null;
  error: string | null;
  refresh: () => void;
} {
  const [auth, setAuth] = useState<AuthState | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [nonce, setNonce] = useState(0);

  const refresh = useCallback(() => setNonce((value) => value + 1), []);

  useEffect(() => {
    if (status !== 'ready') {
      setAuth(null);
      return;
    }
    let cancelled = false;
    const read = () => {
      bridge
        .invoke('auth/state')
        .then((result) => {
          if (cancelled) return;
          setAuth(result);
          setError(null);
        })
        .catch((reason: unknown) => {
          if (cancelled) return;
          setError(reason instanceof Error ? reason.message : String(reason));
        });
    };

    read();
    const stopAuth = bridge.on('auth.changed', read);
    // The Steam half of this answer arrives seconds after the window opens,
    // so the first read catches a client that has not detected Steam yet.
    const stopStatus = bridge.on('client.status-changed', read);
    return () => {
      cancelled = true;
      stopAuth();
      stopStatus();
    };
  }, [status, nonce]);

  return { auth, error, refresh };
}

/**
 * The Stage 9 measurements: where startup went, and what each bridge command
 * costs.
 *
 * Read on demand rather than polled. Metrics that refresh on a timer make the
 * page that displays them the busiest client of the thing it is measuring,
 * which is a good way to produce a table about itself.
 */
export function useDiagnosticsTimings(status: BridgeStatus): {
  startup: StartupTiming | null;
  commands: CommandTiming[];
  refresh: () => void;
} {
  const [startup, setStartup] = useState<StartupTiming | null>(null);
  const [commands, setCommands] = useState<CommandTiming[]>([]);
  const [nonce, setNonce] = useState(0);

  const refresh = useCallback(() => setNonce((value) => value + 1), []);

  useEffect(() => {
    if (status !== 'ready') return;
    let cancelled = false;
    void bridge
      .invoke('diag/startup')
      .then((result) => {
        if (!cancelled) setStartup(result);
      })
      .catch(() => {});
    void bridge
      .invoke('diag/bridge-metrics')
      .then((result) => {
        if (!cancelled) setCommands(result.commands);
      })
      .catch(() => {});
    return () => {
      cancelled = true;
    };
  }, [status, nonce]);

  return { startup, commands, refresh };
}
