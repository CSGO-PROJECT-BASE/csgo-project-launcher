/**
 * The single channel React uses to talk to C++.
 *
 * Everything goes over WebView2's postMessage: one typed request/response path
 * and one event path. React never opens a socket and never re-implements
 * backend logic — it asks the native side to do things and listens for what
 * changed.
 *
 * Outside WebView2 (a browser during `npm run dev`) `window.chrome.webview` is
 * absent. Rather than inventing data, the bridge reports `unavailable` and the
 * UI says so. That keeps the dev build honest: a page that looks populated is
 * populated by the real client.
 */

import type {
  BridgeEvent,
  BridgeMessage,
  BridgeResponse,
  BridgeStatus,
  CommandName,
  CommandParams,
  CommandResult,
  EventName,
} from './types';
import { isBridgeResponse } from './types';
import { plainConnectionWords } from '../connectionWords';

interface WebViewHost {
  postMessage(message: unknown): void;
  addEventListener(type: 'message', handler: (event: { data: unknown }) => void): void;
  removeEventListener(type: 'message', handler: (event: { data: unknown }) => void): void;
}

declare global {
  interface Window {
    chrome?: { webview?: WebViewHost };
  }
}

type Pending = {
  resolve: (value: unknown) => void;
  reject: (reason: Error) => void;
  timer: ReturnType<typeof setTimeout>;
  /** May have changed something (see Bridge.epoch). */
  changes: boolean;
};

/** Never change anything a shared read could show. */
const isQuietCommand = (command: CommandName): boolean =>
  SHAREABLE_READS.has(command) ||
  REUSABLE_READS[command] !== undefined ||
  command.startsWith('sound/') ||
  command.startsWith('stats/');

type EventHandler = (payload: unknown) => void;
type StatusHandler = (status: BridgeStatus) => void;

/** Native calls should never hang the UI; a stuck request fails loudly instead. */
const REQUEST_TIMEOUT_MS = 15_000;

/**
 * Commands that are allowed longer than that, because the native side is
 * itself waiting on the network for longer.
 *
 * update/check downloads a ~2.5 MB manifest with a 20-second timeout per
 * attempt, and can try up to three ways (https, https without certificate
 * checks, plain http) before it gives up. Cutting it off at 15 seconds showed
 * "Could not check for updates" to anyone on a slow line, even though the
 * check went on to succeed: on 23 September 2026 the owner's PC took 42
 * seconds and the answer was "up to date".
 */
const LONG_REQUEST_TIMEOUT_MS: Partial<Record<CommandName, number>> = {
  'update/check': 90_000,
  // 7 Oct 2026: reading a recording takes seconds, and the Clips page reads
  // one per clip the first time it renames clips with an old kind of name.
  'clips/find': 60_000,
  'clips/list': 120_000,
  // 10 Nov 2026: getting a recording ready to watch can mean copying a few
  // hundred megabytes and asking the host for the server's starting values.
  'demos/watch': 120_000,
  'demos/list': 60_000,
  // 28 Nov 2026: the Montage page reads a whole recording for its kills, and
  // filming reads it too when the page has not just done so.
  'montage/read': 240_000,
  'montage/film': 240_000,
  'montage/film-list': 240_000,
  'montage/previews': 30_000,
  'montage/camera-start': 120_000,
  'montage/access': 30_000,
  'montage/list': 60_000,
  'montage/movie-again': 60_000,
  'montage/movie-clear': 120_000,
  // Opens a file picker and then finds the song's beat: the player may take a while to choose.
  'montage/pick-music': 300_000,
  'montage/server-recordings': 30_000,
  'montage/get-recording': 30_000,
  // 22 Oct 2026: a quick sell of a hundred skins is a trip to the host plus a
  // few seconds of its database work; the launcher itself now waits a minute.
  'quicksell/quote': 65_000,
  'quicksell/sell': 65_000,
  // 28 Dec 2026: longer than the launcher itself can take (search_steps.hpp),
  // so the page never says a search failed that then goes through.
  'mm/search': 120_000,
  'mm/search-team': 120_000,
  'mm/search-wingman': 120_000,
  'mm/search-nudge': 120_000,
  'mm/search-wingman-nudge': 120_000,
};

/**
 * Reads that several parts of the screen ask for at the same moment.
 *
 * The header, the home page, the party card, the news panel and the accept
 * prompt each keep their own copy of things like the player summary or the
 * queue state, and each asks for it when it appears and when the launcher says
 * it changed. At start-up and on every queue change that was the same question
 * sent two, three or five times in the same instant -- each one a separate
 * trip, most of them a network request on the launcher's side, all queued on
 * the same six worker threads as the reads that actually matter.
 *
 * Now, a read on this list that is asked again with the same parameters in the
 * SAME instant (the same burst of work: one screen appearing, or one change
 * notice being handed out) is sent once and every asker gets the answer. It is
 * never shared across two different moments: a read asked a moment later is
 * sent fresh, so nobody can be handed an answer from before a change they were
 * told about.
 *
 * 22 Oct 2026: and at most ONE of each is on its way at a time. A read asked
 * while the same read is still out joins it when nothing has changed since it
 * was sent; when a change notice has arrived since, it waits for that one to
 * land and is then sent once for everybody who asked in the meantime -- still
 * never an answer from before a change, but a quick open's stream of
 * inventory notices no longer fires a dozen copies of the missions board, the
 * team page and the float medals at a launcher already busy opening cases.
 *
 * Only plain reads are on the list. Anything that changes something is always
 * sent as asked.
 */
const SHAREABLE_READS: ReadonlySet<CommandName> = new Set<CommandName>([
  'host/status',
  'client/status',
  'auth/state',
  'player/summary',
  'elo/profile',
  'party/state',
  'mm/state',
  'friends/list',
  'news/list',
  'missions/list',
  'trade/list',
  'season-rewards/table',
  'community/fair-play',
  'inventory/currencies',
  'discord/status',
  'team/features',
  'team/home',
  'team/seasons',
  'team/lft-list',
  'settings/get',
  'matches/recent',
  // 22 Oct 2026: reads that follow the inventory or the auction house, each
  // asked by more than one part of the screen on every change notice.
  // The whole backpack (thousands of rows, read on the window's own thread):
  // a quick open's notices asked for it twenty times in a second.
  'inventory/list',
  'inventory/float-ranks',
  'home/big-drops',
  'trade/no-offers',
  'auction/mine',
  'auction/outbid',
  'auction/features',
  'auction/list',
  'shop/catalog',
  'referral/view',
  'players/avatars',
  'items/history',
]);

/**
 * Reads whose answer may be handed out again for a short while (7 Oct 2026).
 *
 * Opening one match asked for its analysis twice (the clip bar and the
 * analysis under the scoreboard, a large answer each time) and for the
 * player's perks twice more; the Clips page asked for the perks again. The
 * shared-reads list above only joins questions asked in the very same
 * instant, and these are asked a moment apart.
 *
 * A read on this list, asked again with the same parameters within the time
 * given, gets the answer (or the still-pending question) of the first. A
 * failed answer is never kept. Everything kept is dropped when the account
 * or a setting changes, because the perks answer depends on both.
 *
 * The analysis is kept for less than the 8 seconds between the checks made
 * while an analysis is still being worked out, so those checks stay fresh.
 */
const REUSABLE_READS: Partial<Record<CommandName, number>> = {
  'profile/perks': 60_000,
  'matches/analysis': 5_000,
};

class Bridge {
  private host: WebViewHost | undefined;
  /** Recent answers to the reads in REUSABLE_READS, by command and parameters. */
  private recent = new Map<string, { at: number; life: number; request: Promise<unknown> }>();
  /**
   * Shareable reads on their way: what was sent, at which change count, and
   * the one follow-up waiting behind it (see SHAREABLE_READS).
   */
  private inflight = new Map<string, { request: Promise<unknown>; epoch: number; next?: Promise<unknown> }>();
  /** Bumped by every change notice from the launcher. */
  private epoch = 0;
  private nextId = 1;
  private pending = new Map<number, Pending>();
  private handlers = new Map<string, Set<EventHandler>>();
  private statusHandlers = new Set<StatusHandler>();
  private currentStatus: BridgeStatus = 'connecting';

  constructor() {
    this.host = typeof window !== 'undefined' ? window.chrome?.webview : undefined;
    if (!this.host) {
      this.setStatus('unavailable');
      return;
    }
    this.host.addEventListener('message', this.onMessage);
    this.setStatus('ready');
  }

  get status(): BridgeStatus {
    return this.currentStatus;
  }

  /**
   * Drops a kept answer from REUSABLE_READS so the next ask goes to the
   * launcher (19 Nov 2026: after a clip is made, so "clips left today"
   * is not a minute out of date).
   */
  forget(command: CommandName): void {
    for (const key of [...this.recent.keys()]) {
      if (key === command || key.startsWith(`${command} `)) this.recent.delete(key);
    }
  }

  private setStatus(status: BridgeStatus): void {
    if (this.currentStatus === status) return;
    this.currentStatus = status;
    for (const handler of [...this.statusHandlers]) {
      try {
        handler(status);
      } catch (error) {
        console.error('[bridge] a status handler failed:', error);
      }
    }
  }

  onStatusChange(handler: StatusHandler): () => void {
    this.statusHandlers.add(handler);
    return () => this.statusHandlers.delete(handler);
  }

  private onMessage = (event: { data: unknown }): void => {
    // WebView2 delivers postMessage payloads already parsed when the native
    // side used PostWebMessageAsJson; tolerate a string for the other form.
    let message: BridgeMessage;
    try {
      message = typeof event.data === 'string'
        ? (JSON.parse(event.data) as BridgeMessage)
        : (event.data as BridgeMessage);
    } catch {
      return;
    }
    if (!message) return;

    if (isBridgeResponse(message)) {
      this.settle(message);
      return;
    }
    const { event: name, payload } = message as BridgeEvent;
    // Before the handlers run: the reads they ask for are after this change.
    this.epoch += 1;
    if (name === 'auth.changed' || name === 'settings.changed') this.recent.clear();
    const handlers = this.handlers.get(name);
    if (!handlers) return;
    // Each handler on its own: one that throws must not stop the rest. Before
    // this, a failing mm.changed listener anywhere meant the ones after it
    // (the accept prompt among them) never heard that the queue moved.
    // Copied first, because a handler may unsubscribe while this loop runs.
    for (const handler of [...handlers]) {
      try {
        handler(payload);
      } catch (error) {
        console.error(`[bridge] a handler for '${name}' failed:`, error);
      }
    }
  };

  private settle(response: BridgeResponse): void {
    const pending = this.pending.get(response.id);
    if (!pending) return;
    this.pending.delete(response.id);
    clearTimeout(pending.timer);
    // The page's own purchase, sale or claim is a change too, even before the
    // launcher's notice about it arrives: a read asked after it is sent fresh.
    if (pending.changes) this.epoch += 1;
    if (response.ok) pending.resolve(response.result);
    else pending.reject(new Error(plainConnectionWords(response.error ?? 'Native call failed.')));
  }

  /**
   * Asks the native side to do something. Never blocks; always a promise.
   *
   * Typed against BridgeCommands, so `bridge.invoke('client/statuss')` is a
   * compile error rather than a promise that rejects at runtime with
   * "not implemented" -- and the resolved value's type comes from the same
   * table, so callers do not cast.
   *
   * `params` is an ordinary optional argument rather than a conditional rest
   * tuple. The tuple form reads better at concrete call sites but cannot be
   * resolved inside a generic wrapper (useCommandOnce), where K is still open;
   * an optional parameter enforces the same thing -- a command whose params are
   * `void` rejects any argument -- and stays usable generically.
   */
  invoke<K extends CommandName>(
    command: K,
    params?: CommandParams<K>,
  ): Promise<CommandResult<K>> {
    const life = REUSABLE_READS[command];
    if (life !== undefined) {
      const key = params === undefined ? command : `${command} ${JSON.stringify(params)}`;
      const now = Date.now();
      const kept = this.recent.get(key);
      if (kept && now - kept.at < life) return kept.request as Promise<CommandResult<K>>;
      // Old entries go, so a session of opened matches does not pile up.
      for (const [other, entry] of this.recent) {
        if (now - entry.at >= entry.life) this.recent.delete(other);
      }
      const request = this.send(command, params);
      this.recent.set(key, { at: now, life, request });
      request.then(undefined, () => {
        if (this.recent.get(key)?.request === request) this.recent.delete(key);
      });
      return request;
    }
    if (!SHAREABLE_READS.has(command)) return this.send(command, params);
    const key = params === undefined ? command : `${command} ${JSON.stringify(params)}`;
    const current = this.inflight.get(key);
    if (current) {
      // Nothing has changed since it was sent: its answer is current.
      if (current.epoch === this.epoch) return current.request as Promise<CommandResult<K>>;
      // Something has: one fresh read, sent when this one lands, for everybody.
      if (!current.next) {
        current.next = current.request.then(
          () => this.sendShared(key, command, params),
          () => this.sendShared(key, command, params),
        );
      }
      return current.next as Promise<CommandResult<K>>;
    }
    return this.sendShared(key, command, params);
  }

  private sendShared<K extends CommandName>(
    key: string,
    command: K,
    params?: CommandParams<K>,
  ): Promise<CommandResult<K>> {
    const request = this.send(command, params);
    const entry: { request: Promise<unknown>; epoch: number; next?: Promise<unknown> } = { request, epoch: this.epoch };
    this.inflight.set(key, entry);
    const done = () => {
      // A follow-up already queued behind it takes its place when it is sent.
      if (this.inflight.get(key) === entry && !entry.next) this.inflight.delete(key);
    };
    request.then(done, done);
    return request;
  }

  private send<K extends CommandName>(
    command: K,
    params?: CommandParams<K>,
  ): Promise<CommandResult<K>> {
    if (!this.host) {
      return Promise.reject(new Error('The launcher bridge is not available.'));
    }
    const id = this.nextId++;
    const host = this.host;
    return new Promise<CommandResult<K>>((resolve, reject) => {
      const timer = setTimeout(() => {
        this.pending.delete(id);
        console.warn(`[bridge] no answer to '${command}' in time`);
        reject(new Error(plainConnectionWords(`Native call '${command}' timed out.`)));
      }, LONG_REQUEST_TIMEOUT_MS[command] ?? REQUEST_TIMEOUT_MS);
      this.pending.set(id, {
        resolve: resolve as (value: unknown) => void,
        reject,
        timer,
        changes: !isQuietCommand(command),
      });
      host.postMessage({ id, command, params });
    });
  }

  /** Subscribes to a native push. Returns an unsubscribe function. */
  on(event: EventName, handler: EventHandler): () => void {
    let handlers = this.handlers.get(event);
    if (!handlers) {
      handlers = new Set();
      this.handlers.set(event, handlers);
    }
    handlers.add(handler);
    return () => {
      handlers.delete(handler);
      // Only drop the map entry if it is still THIS set. An unsubscribe that
      // runs twice, after a newer subscriber made a fresh set for the same
      // event, used to delete that newer set -- silently unsubscribing
      // somebody else.
      if (handlers.size === 0 && this.handlers.get(event) === handlers) this.handlers.delete(event);
    };
  }
}

export const bridge = new Bridge();
