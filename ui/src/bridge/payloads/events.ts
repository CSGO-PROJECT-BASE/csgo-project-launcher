/**
 * What the launcher tells the page without being asked, and the shape of the messages themselves.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

import type { BridgeResponse } from './connection';
import type { QuickOpenProgress, QuickOpenResult } from './quickOpen';
import type { TradeUpAutoResult } from './tradeUps';

/**
 * Every event the launcher pushes, and what each one carries.
 *
 * `void` means the event is a pure nudge: it says something changed and the
 * page re-reads the command that owns that state. That is the discipline the
 * coordinator's own /events channel already uses -- `mm.state` and
 * `party.state` carry no payload at all -- and it is why one inventory item
 * changing sends one item rather than a thousand.
 */
export interface BridgeEvents {
  /** The launcher's Steam/backend state changed; re-read `client/status`. */
  'client.status-changed': void;

  /**
   * The display CURRENCY changed. Re-read anything that shows money.
   *
   * Every money field on this bridge crosses as a finished string, formatted
   * natively at the launcher's own rate -- which is what stops two screens
   * writing the same amount two ways. The cost of that is exactly this event:
   * a page holding "£12.30" cannot turn it into euros, because it has neither
   * the rate nor the formatter, so the only correct response to the setting
   * moving is to ask again.
   *
   * Not emitted for a language change. Translated strings are resolved on the
   * page from the catalog, so the render that follows already has them.
   */
  'settings.changed': void;

  /**
   * An admin changed the shop or the season calendar: a flash round made or
   * cancelled, the season shelf saved, the name change price, a season's
   * dates or name. Re-read `shop/catalog` and `season-rewards/table`.
   * The launcher drops its own caches for both on this event.
   */
  'shop.changed': void;

  /**
   * Queue or lobby state moved: a search started, players joined, a match was
   * found, a ban landed. Re-read `mm/state`.
   *
   * Emitted by the launcher's own poll, and only when the snapshot actually
   * differs. The coordinator's `mm.state` is a nudge that brings that poll
   * forward -- it is NOT what this page reacts to, because it is best-effort
   * and a lobby forming while it goes missing is exactly the failure that made
   * a player sit on "searching" while everyone else reached the veto.
   */
  'mm.changed': void;

  /**
   * Only the public figures on the Play page moved: players online and
   * searching, matches running, typical wait, servers. Re-read `mm/state` and
   * nothing else. These move whenever anybody anywhere does something, so
   * this player's missions, team, rating and history must not follow it.
   */
  'mm.counts': void;

  /**
   * A newly scored match is at the top of this player's history. The launcher
   * has dropped its kept rating, ladder and profile answers; re-read whatever
   * a match moves.
   */
  'matches.changed': void;

  /** The "come and play" pop-up appeared, changed or went away. Re-read `mm/idle-nudge`. */
  'mm.idle-nudge': void;

  /**
   * This player's items changed on the community host -- a trade the other
   * side accepted, an admin grant, an unbox in the classic client. Re-read
   * `inventory/list`.
   *
   * Emitted after the launcher has already ADOPTED the new inventory, so a
   * read that arrives immediately sees the new items rather than the old.
   */
  'inventory.changed': void;

  /**
   * A quick open (inventory/quick-open) moved on to its next container. `done`
   * of `total` asked so far, `opened` of them successfully, and the `name`
   * of the one about to be opened (empty when the run has finished).
   */
  'inventory.quick-open.progress': QuickOpenProgress;
  /** A quick open finished; the payload is its QuickOpenResult (items, failures, message). */
  'inventory.quick-open.finished': QuickOpenResult;
  /** An auto trade-up moved on to its next contract. */
  'tradeup.progress': { done: number; total: number; opened: number; name: string };
  /** An auto trade-up finished; the payload is its TradeUpAutoResult. */
  'tradeup.finished': TradeUpAutoResult;

  /**
   * An admin changed what a mission pays. Re-read `missions/list` -- the
   * effective reward is on every card. Local to the launcher that made the
   * edit; other launchers see it on their next visit to the board.
   */
  'missions.changed': void;

  /**
   * The community host minted something -- an unbox, a contract, a store
   * purchase, a gift. Re-read `admin/mint-activity`.
   *
   * A NUDGE WITH NO PAYLOAD, and that is not laziness. Coordinator events
   * reach every launcher on the backend, so a payload naming the player and
   * the item would tell the whole community what everyone else just unboxed.
   * The page re-reads instead, and the `mints` action is admin-gated on the
   * server -- which is where that decision belongs.
   *
   * Not emitted for a replayed mint (a lost response re-sent), because nothing
   * new was rolled.
   */
  'mint.event': void;

  /**
   * Somebody signed in or out. Re-read `auth/state` -- and everything else,
   * because a different account is a different inventory, party and roster.
   *
   * Emitted after the launcher has finished the whole sequence (ClientState
   * login, inventory adoption, coordinator session), so a read that arrives
   * immediately sees the finished state rather than a half-built one. It is
   * also emitted when a sign-in is REFUSED, because being refused changes what
   * the page should show.
   */
  'auth.changed': void;

  /**
   * The set of trade offers is not what it was. Re-read `trade/list`.
   *
   * Somebody SENDING you an offer changes no inventory and no friendship, so
   * `inventory.changed` never fires for it -- and the backend broadcasts
   * nothing when a trade is created, only when one is accepted. The launcher
   * fingerprints the offer list on its ten-second poll and emits this when it
   * differs, which is what makes an incoming offer appear without the player
   * going to look for it.
   */
  'trade.changed': void;

  /**
   * A price lookup landed. Re-read `inventory/list`.
   *
   * Emitted by the launcher's price worker when a CSFloat lookup resolves. It
   * is also what keeps the total value honest while lookups are in flight --
   * the number climbs as they settle rather than jumping at the end.
   */
  'inventory.prices': void;

  /** 22 Dec 2026: something went wrong with the game. Re-read `game/problem`. */
  'game.problem': void;

  /**
   * The 5v5 team mode: the release gate, a season, a roster, a request or a
   * match changed on the host (forwarded from the coordinator's own
   * team.update). Every team hook re-reads on it; team/features drops its
   * cache on it.
   */
  'team.update': void;
  /** The host: a listing, bid, settlement or config change in the auction house (10 Oct 2026). */
  'auction.update': void;
  /** The Weekly Cup moved: a sign-up, a check-in, a result (25 Oct 2026). */
  'cup.update': void;
  /** The Wednesday 2v2 cup (24 Dec 2026). */
  'cup2.update': void;
  /** Honour duels: a challenge, an answer, a score or a result somewhere (2 Nov 2026). */
  'duel.update': void;
  /** This launcher listed, bid or cancelled; the auction pages re-read. */
  'auction.changed': void;

  /**
   * The Discord link changed -- connected or disconnected. Re-read
   * `discord/status`.
   *
   * Emitted by the launcher when IT changed the link. It is NOT emitted when
   * the player finishes authorising in their browser, because that happens in
   * a process this one cannot see; the connect flow polls instead. See
   * useDiscord.
   */
  'discord.changed': void;

  /**
   * The party roster or your invites moved. Re-read `party/state`.
   *
   * Emitted by the launcher's poll, like `mm.changed`. An invite is the one
   * thing that arrives entirely unprompted -- someone else acts and this client
   * has to notice -- so it is polled rather than left to a best-effort nudge.
   */
  'party.changed': void;

  /**
   * The community roster changed -- someone accepted, removed you, or came
   * online. Re-read `friends/list`.
   *
   * Emitted by the launcher's own ten-second poll, and only when the roster
   * actually moved. The page never polls: a setInterval would have re-fetched
   * forever whether or not anything happened.
   */
  'social.changed': void;

  // -- forwarded from the coordinator's /events channel --------------------
  //
  // These names are the coordinator's own, unchanged, and this list is the
  // allow-list the native side filters against (see forward_coordinator_event
  // in web_view_host_events.cpp). Adding one here means adding it there too; an event
  // the native side does not recognise is logged and dropped rather than
  // passed through.

  /** The coordinator accepted the subscription. */
  'coordinator.hello': void;
  /** The coordinator recovered after a bootstrap failure. */
  'bootstrap.health': void;
  /** The coordinator is unreachable; the client continues offline. */
  'bootstrap.warning': void;
  /** A coordinator session was created. */
  'session.created': void;
  'lobby.created': void;
  'lobby.joined': void;
  'steam.connected': void;
  'steam.error': void;
  /** Matchmaking state changed server-side; re-fetch, do not trust a payload. */
  'mm.state': void;
  /** Party roster or invites changed server-side; re-fetch. */
  'party.state': void;
  /** This player's inventory changed on the host. Filtered to this Steam id. */
  'inv.update': void;
  /** This player was banned. Filtered to this Steam id. */
  'player.banned': void;
}

export type EventName = keyof BridgeEvents;

export type EventPayload<E extends EventName> = BridgeEvents[E];

/** Native -> React push, as it comes over postMessage. */
export interface BridgeEvent {
  event: EventName;
  payload?: unknown;
}

export type BridgeMessage = BridgeResponse | BridgeEvent;

export function isBridgeResponse(message: BridgeMessage): message is BridgeResponse {
  return typeof (message as BridgeResponse).id === 'number';
}
