/**
 * Every command a page can ask the launcher for, with what it sends and what comes back.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

import type { MoneyFormat } from '../../money';
import type { BackendMode, HostStatus } from '../generated';
import type { JoinAnswer, JoinForm } from './joinLauncher';
import type { Auction, AuctionDetail, AuctionFeatures, AuctionMine, AuctionPage } from './auction';
import type { CharmMark, CharmPatternQuote, CharmPlacement, WeaponCharm, WeaponCharmsView } from './charms';
import type { ClipFile, DemoFile } from './clipsAndDemos';
import type { AuthState, CommandTiming, GameLaunched, GameProblem, GameState, HostInfo, ResizeEdge, SignupStep, StartupTiming, UpdateCheck } from './connection';
import type { CupState } from './cup';
import type { DuelAsk, DuelRecord, DuelState } from './duels';
import type { FriendsView, PlayerMatch, PresenceLabel } from './friends';
import type { ClearByPlan, ClearUnderPlan, CurrencyOption, EquipTeam, FloatRankEntry, InventorySort, InventoryView, StoredContents } from './inventory';
import type { ItemHistory, ItemPreview, ItemPreviewLoadout, StickerModelResult } from './itemPreview';
import type { MajorRange, MajorState } from './major';
import type { BigDropsFeed, MatchDetail, MatchDrop, RecentMatches } from './matches';
import type { MatchmakingState, PoolMap } from './matchmaking';
import type { MissionsView, ReferralView } from './missions';
import type { MontageCameraSession, MontageDownload, MontageFile, MontageKill, MontageListItem, MontageMovieParts, MontageOptions, MontageServerRecording, MontageStatus } from './montage';
import type { NewsFeed } from './news';
import type { LfgView, PartyView } from './party';
import type { PassClaimResult, PassView } from './pass';
import type { EloProfile, PlayerSummary } from './player';
import type { BonusStatus, ProfileView, ProgressView, WatchHistoryView } from './profile';
import type { QuickOpenInstaRules, QuickOpenItem, QuickOpenResult, QuickOpenScope } from './quickOpen';
import type { QuickSellQuote, QuickSellResult } from './quickSell';
import type { Ladder, LadderMode, RatingNotice, SeasonStats, StatsMode } from './ratings';
import type { SeasonRewardTable } from './seasons';
import type { PublicServers } from './servers';
import type { LauncherSettings, SettingApplied } from './settings';
import type { ShopCatalog, ShopContents } from './shop';
import type { SkinDatabaseChoiceList, SkinDatabaseChoices, SkinDatabaseList, SkinDatabaseQuery } from './skinDatabase';
import type { CraftResult, CraftStickerPick, StickerPlacement, StudioStickerSearch } from './stickers';
import type { LftListView, PlayerSearchResult, TeamAvailabilityBlock, TeamFeatures, TeamHome, TeamLeaderboard, TeamListView, TeamMatchDetail, TeamMatchesPage, LeagueMatchesPage, TeamOfView, TeamRewards, TeamScheduledMatch, TeamSeasonsView, TeamStats, TeamSummary, TeamView } from './teams';
import type { TradeUpAutoResult, TradeUpEligible, TradeUpGrouping, TradeUpMode, TradeUpPreview } from './tradeUps';
import type { BlockedPlayer, CatalogDefinition, TradeItem, TradeSettings, TradeView, TradeWant, TradeWantMatch } from './trading';
import type { WarmupLog, WarmupMap, WarmupMoveRefusal, WarmupMovement, WarmupRoutine } from './warmup';

/**
 * Every command the launcher answers, and what each one returns.
 *
 * This is the single list. It mirrors register_bridge_commands() in
 * src/bridge_commands.cpp; adding a command means adding it in both places, and
 * the compiler enforces that any call site uses a name that appears here.
 *
 * `params: void` means the command takes none. The native side treats absent
 * params as null, so a command that grows optional parameters later does not
 * break existing callers.
 */
export interface BridgeCommands {
  /**
   * Told once, after the app's event handlers are registered. Until it
   * arrives, the launcher HOLDS events rather than delivering them into a
   * void -- sign-in, the session, and coordinator.hello all happen while the
   * page is still loading, and eager delivery loses them.
   */
  'ui/ready': {
    /**
     * The page's own startup marks, in milliseconds from the navigation.
     * Sent on the call the page already makes rather than through a channel
     * invented for them -- see StartupTrace.
     */
    params: { bootMs: number; renderMs: number };
    result: null;
  };

  'stats/screen': { params: { screen: string }; result: null };

  /** Build stamp, build type and coordinator URL of the running launcher. */
  'host/status': { params: void; result: HostInfo };

  /** The launcher's own Steam/database/backend state. */
  'client/status': { params: void; result: HostStatus };

  /** The signed-in player, for the Home page. */
  'player/summary': { params: void; result: PlayerSummary };

  /**
   * Sets your visible status.
   *
   * Only the three a player may CHOOSE. "In match" and "queueing" are things
   * the launcher observes, not things anyone announces about themselves.
   */
  'presence/set': {
    params: { presence: 'online' | 'away' | 'offline' };
    result: { presence: PresenceLabel; message: string };
  };

  /**
   * The skill-rating profile. `skillRating` is null until placements are
   * finished -- the Elo service omits it, and nothing on this side invents a
   * substitute.
   */
  'elo/profile': { params: void; result: EloProfile };

  /**
   * The mission board. The catalog, the progress arithmetic and the completion
   * rule all live in C++ (`mission_catalog`, `mission_progress_value`,
   * `mission_is_complete`) -- the same functions the classic launcher calls --
   * so the two front ends cannot disagree about whether a mission is done.
   */
  'missions/list': { params: void; result: MissionsView };

  /**
   * Pays one finished mission.
   *
   * Idempotent: the mission id goes into the same `completedMissionIds` ledger
   * the classic launcher's automatic sweep writes, so a double-click pays
   * once and a player who claims here is not paid again in the classic client.
   *
   * Fails with a reason when the mission is unfinished, already claimed, or
   * not in the catalog -- all three decided natively, so the page is never the
   * thing that judges whether a reward is owed.
   */
  'missions/claim': {
    params: { missionId: number };
    result: {
      /** What this claim paid. */
      awardedCents: number;
      awarded: string;
      /** Season Pass Stars this claim paid (6 Nov 2026); 0 or absent for none. */
      stars?: number;
      /** The balance after it, when the host said. */
      walletCents?: number;
      wallet?: string;
      currency: string;
      message: string;
    };
  };

  /**
   * What the shop stocks, and the prices: the season's four cases, its
   * capsules, and whatever flash rounds are live at this instant.
   *
   * A curated shelf, not every container in the item catalog: what a shop
   * sells is a merchandising decision, made per season in the admin panel and
   * stored on the backend. A season nobody has stocked falls back to the
   * launcher's built-in shelf (kShopCatalog in shop_rows.hpp) rather than
   * rendering an empty shop. Every row is resolved against the real item
   * catalog before it is offered, so the shop can never list something the
   * grant path cannot create.
   *
   * PRICES COME FROM THE PRICE SHEET. Every container is quoted at what the
   * sheet says it is worth, in US cents, nudged by at most ten percent by
   * whoever stocked the shelf -- the same valuation the inventory grid shows
   * for the same item. Nothing here is a number somebody typed.
   */
  'shop/catalog': { params: void; result: ShopCatalog };

  /**
   * What a container can drop (22 Oct 2026), for the shop's hover card: read
   * from the same items_game.txt the host unboxes from. `items` are its
   * grades (Mil-Spec up, or a capsule's stickers), `rare` its rare special
   * items -- the knives or gloves -- kept apart as the game shows them.
   * Each with a picture key for `items/images`.
   */
  'shop/contents': { params: { name: string }; result: ShopContents };

  /**
   * Buys one container, off the shelf or out of a flash round.
   *
   * The page sends a NAME -- and, for a flash round, its id -- and never a
   * price: the launcher re-prices from the backend, because a client that
   * could name its own price would. The stock claim, the balance check, the
   * debit, the grant and the undo-on-failure all happen natively, in that
   * order, so the failure mode is a refund rather than a free item and a unit
   * of a limited round is never consumed by a purchase that did not happen.
   *
   * `flashId` is '' for an ordinary shelf purchase.
   */
  'shop/purchase': {
    params: {
      name: string;
      flashId: string;
      /**
       * How many, 1-100. Clamped launcher-side to the same bounds the stepper
       * holds, so a value from anywhere else lands inside them rather than
       * erroring. Absent means one.
       */
      quantity?: number;
      /**
       * 7 Oct 2026: one key per purchase attempt (up to 64 of A-Z a-z 0-9 and
       * hyphen), sent again unchanged when the player presses Buy again for
       * the same purchase, so a purchase whose answer was lost is not made
       * twice. An older launcher ignores it.
       */
      requestKey?: string;
      /**
       * 20 Dec 2026: the unit price the card showed, in US cents. The host
       * refuses the purchase if its own price is higher. Absent: the
       * launcher's own figure is sent instead.
       */
      expectedCents?: number;
    };
    result: {
      name: string;
      /**
       * How many were actually bought. The buy goes to the host in chunks of
       * at most 64 units; a chunk refused after an earlier one landed leaves
       * this below `requested`, and `message` says so.
       */
      quantity: number;
      /** How many were asked for (clamped to the stepper's bounds). */
      requested: number;
      /** What ONE costs. The shelf price, unchanged by the count. */
      priceCents: number;
      price: string;
      /**
       * What this purchase cost in total. Sent as its own figure rather than
       * left as price x quantity, because money arithmetic on the page is the
       * one thing this bridge does not ask the page to do.
       */
      totalCents: number;
      total: string;
      walletCents: number;
      wallet: string;
      currency: string;
      /** Echoes the round the purchase came out of, or '' off the shelf. */
      flashId: string;
      /** Units left in that round after this purchase. 0 off the shelf. */
      stockRemaining: number;
      message: string;
    };
  };

  /**
   * What each rank tier is paid when the season ends.
   *
   * THE SAME TABLE THE ADMIN EDITS, read through the same repository, so this
   * page can never disagree with what is actually paid. That is the whole
   * reason it is a command rather than a copy of the numbers here.
   *
   * Not admin-gated: every player has to be able to see what a season is
   * worth. What it deliberately does not carry is the case pool and the run
   * history -- the pool is the shape of what has not been granted yet, and the
   * runs are somebody else's business.
   */
  'season-rewards/table': { params: void; result: SeasonRewardTable };

  /**
   * The community roster: accepted friends and open friend requests, from the
   * shared database. Not Steam friends.
   */
  'friends/list': { params: void; result: FriendsView };

  /** Registered players whose persona matches. */
  'friends/search': { params: { query: string }; result: { players: PlayerMatch[] } };

  /** Sends a friend request to a Steam id. */
  'friends/add': { params: { steamId: string }; result: { message: string } };

  /** Commends a teammate from a recent match. The host checks every rule. */
  'player/commend': { params: { steamId: string; matchId: string }; result: { message: string } };

  /** Accepts an incoming request. */
  'friends/accept': { params: { steamId: string }; result: { message: string } };

  /**
   * Deletes the relationship in both directions -- which is decline, cancel and
   * remove all at once, exactly as the classic launcher does it. The wording
   * shown to the player is the page's, because only the page knows which row
   * was pressed.
   */
  'friends/remove': { params: { steamId: string }; result: { message: string } };

  /**
   * Queue and lobby state, re-read from the coordinator.
   *
   * Every one of these returns a fresh snapshot: the coordinator answers an
   * intent WITH the new state, so pressing Find Match and learning what
   * happened are one round trip, not two.
   */
  'mm/state': { params: void; result: MatchmakingState };
  'mm/search': { params: void; result: MatchmakingState };
  /**
   * The team queue: the same search with team=1. The host checks the party
   * is exactly five active members of one team and refuses with the reason
   * otherwise ("X is not on Y", "no team season is running", ...).
   */
  'mm/search-team': { params: void; result: MatchmakingState };
  /** Wingman, 2v2: the same search in its own queue. Parties of up to 2. */
  'mm/search-wingman': { params: void; result: MatchmakingState };
  'referral/view': { params: void; result: ReferralView };
  'referral/set': { params: { code: string }; result: { message: string } };
  'lfg/list': { params: void; result: LfgView };
  'lfg/post': { params: { maps: string[]; mode: 'competitive' | 'wingman' }; result: LfgView };
  'lfg/remove': { params: void; result: LfgView };
  /** Pings every game server from this PC: the best ping and the packet loss. */
  'mm/ping': {
    params: void;
    result: {
      known: boolean;
      bestMs: number;
      lossPercent: number;
      servers: { bestMs: number; averageMs: number; lossPercent: number }[];
    };
  };
  'servers/list': { params: void; result: PublicServers };
  /**
   * Joins a casual server from the list. Refused for match servers, for a
   * full or unreachable one, and while a ready check or a match lobby needs
   * this player.
   */
  'servers/join': { params: { id: string }; result: { message: string } };
  /** Accounts banned in the last 30 days and in total (the host's public figures). */
  'community/fair-play': { params: void; result: { bannedLast30Days: number; bannedTotal: number } };
  'mm/fill-alert': { params: { mode: 'competitive' | 'wingman' | 'off' }; result: { fillAlert: 'competitive' | 'wingman' | 'off' } };
  /**
   * The "come and play" card (18 Nov 2026): shown after 30 minutes in the
   * launcher without searching, while people are searching. action "later"
   * is Not now (gone for an hour), "dismiss" takes it down after Join.
   */
  /** Search from the "come and play" card: the host pays 2 cases (once a day) when the match is finished. */
  'mm/search-nudge': { params: void; result: MatchmakingState };
  'mm/search-wingman-nudge': { params: void; result: MatchmakingState };
  'mm/idle-nudge': {
    params: { action?: 'get' | 'later' | 'dismiss' };
    result: { pending: boolean; mode: '' | 'competitive' | 'wingman'; searching: number; needed: number };
  };
  'mm/cancel': { params: void; result: MatchmakingState };
  /** Answers the anti-AFK prompt. Ignoring it drops you from the queue. */
  'mm/confirm': { params: void; result: MatchmakingState };

  /**
   * The ready check: "I am at my launcher."
   *
   * The coordinator starts nothing -- no veto, no map pool, no server -- until
   * every player on the matched roster has sent one of these. Accepting twice
   * is harmless and returns the current snapshot rather than an error, because
   * the popup's job is to close on the state that comes back.
   */
  'mm/accept': { params: void; result: MatchmakingState };
  /**
   * Ends the ready check.
   *
   * Everyone who already accepted goes straight back in the queue; the
   * decliner and everyone still silent lose their place. Ignoring the prompt
   * until it expires does the same thing.
   */
  'mm/decline': { params: void; result: MatchmakingState };

  /**
   * Bans a map, BY INDEX into the pool the launcher holds. Never by name: a
   * page that could name a map could name one outside this lobby's pool.
   */
  'mm/ban': { params: { mapIndex: number }; result: MatchmakingState };

  /**
   * Sends a line to YOUR TEAM'S chat during the veto. The host files it under
   * your team and only ever sends a player their own team's lines, so the
   * opposing team cannot see it. Refused when sent too quickly.
   */
  'mm/chat': { params: { text: string }; result: MatchmakingState };

  /**
   * Starts the game against the match server.
   *
   * The address is never sent to this page -- the launcher is what starts the
   * game, and it supplies the server it was told about with the final state.
   */
  'mm/connect': { params: void; result: GameLaunched };

  /**
   * The party. Every one of these answers WITH the new snapshot, so acting and
   * seeing the result are one round trip.
   */
  'party/state': { params: void; result: PartyView };
  'party/create': { params: void; result: PartyView };
  'party/leave': { params: void; result: PartyView };
  /** Invites a friend. The display name is resolved natively, not sent. */
  'party/invite': { params: { steamId: string }; result: PartyView };
  /** Leader only; the host re-checks. */
  'party/kick': { params: { steamId: string }; result: PartyView };
  /** Addressed by PARTY id -- two people can invite you at once. */
  'party/accept': { params: { partyId: string }; result: PartyView };
  'party/decline': { params: { partyId: string }; result: PartyView };

  /** Recent scored maps and the lifetime aggregate, from the Elo host. */
  /** `fresh` skips the launcher's short cache: the after-match screen, waiting on a result. */
  'matches/recent': { params: { fresh?: boolean }; result: RecentMatches };
  /** The signed-in player's own match drops since a unix time (host clock). */
  'matches/my-drops': { params: { since: number }; result: { drops: MatchDrop[] } };
  /** Every player's match drops worth GBP 500 or more, the last seven days. */
  'home/big-drops': { params: void; result: BigDropsFeed };
  /** The maps matchmaking plays, in pool order, with the art for each. */
  'maps/pool': { params: void; result: { competitive: PoolMap[]; wingman: PoolMap[] } };
  /** One map's full scoreboard, opened from a history row. */
  'matches/detail': { params: { matchId: string }; result: MatchDetail };
  /** The public page for one map, for the scoreboard's Share button. */
  'matches/share-link': { params: { matchId: string }; result: { url: string } };
  /** 4 Oct 2026: the analysis of one map, read from its recording. See analysis.ts. */
  'matches/analysis': { params: { matchId: string }; result: import('../../analysis').MatchAnalysisResult };
  /** A player's last analysed maps next to the community average (yours when no id is given). */
  'profile/analysis': {
    params: { steamId?: string; from?: number; to?: number; mode?: StatsMode };
    result: import('../../analysis').PlayerAnalysisResult;
  };
  /** The 2D replay of one map. Big, so only asked for when the Replay tab opens. */
  'matches/replay': { params: { matchId: string }; result: import('../../analysis').ReplayResult };
  /** Staff, whether this account holds a membership, and whether it may make clips. */
  'profile/perks': { params: void; result: import('../../analysis').Perks };
  /** 19 Nov 2026: a player's linked social media accounts (yours when no steamId). */
  'socials/get': {
    params: { steamId?: string };
    /** broughtIn: players who used this player's creator code, -1 when not a creator. Only the number. */
    result: { socials: import('../../socials').Socials; broughtIn?: number };
  };
  /** 19 Nov 2026: uploading clips. Which sites are set up and connected. */
  'uploads/accounts': { params: void; result: import('../../uploads').UploadAccounts };
  /** Opens the site's sign-in in the player's browser; poll uploads/accounts. */
  'uploads/connect': { params: { provider: import('../../uploads').UploadSite }; result: Record<string, never> };
  'uploads/disconnect': { params: { provider: import('../../uploads').UploadSite }; result: Record<string, never> };
  /** Starts sending a clip from cs_clips; poll uploads/status. */
  'uploads/start': {
    params: { provider: import('../../uploads').UploadSite; file: string; title: string; description: string; privacy: string };
    result: Record<string, never>;
  };
  'uploads/status': { params: void; result: import('../../uploads').UploadStatus };
  /** Saves yours; answers what was stored. */
  'socials/set': { params: { socials: import('../../socials').Socials }; result: { socials: import('../../socials').Socials } };
  /** Level, XP and Prestige for a player (yours when no id is given). */
  'profile/progress': { params: { steamId?: string }; result: ProgressView };
  /** Your own Case Watch cases and how you have done. */
  'profile/watch': { params: void; result: WatchHistoryView };
  /** Which membership each of these players holds and whether they are staff, for name colours. */
  'players/flair': {
    params: { steamIds: string[] };
    result: { players: { steamId: string; role: string; staff: boolean }[] };
  };
  /**
   * Your best highlight of a match as your own recording has it: what the
   * clip will be of, for drawing its title card. Takes a few seconds.
   */
  'clips/find': {
    /** A match by map and end time, or (10 Nov 2026) one recording from demos/list by its `file`. */
    params: { map: string; endedAt: number } | { demo: string };
    result: {
      round: number;
      kills: number;
      versus: number;
      kind: 'ace' | 'multiKill' | 'clutch';
      title: string;
      tags: string[];
    };
  };
  /**
   * Makes a video of your best highlight of a match, on this PC, in the
   * background. Staff and supporter roles. `card` is the title card for the
   * start of the clip: a 1920 by 1080 PNG in base64, drawn by clipCard.ts.
   */
  'clips/make': {
    params: ({ map: string; endedAt: number } | { demo: string }) & { card?: string };
    result: import('../../analysis').ClipStatus;
  };
  'clips/status': { params: void; result: import('../../analysis').ClipStatus };
  /** The finished video of this match's highlight on this PC; file is '' when none has been made. */
  'clips/existing': { params: { map: string; endedAt: number } | { demo: string }; result: { file: string } };
  /** Opens that video in the player's usual video player. */
  'clips/open': { params: { map: string; endedAt: number } | { demo: string }; result: { file: string } };
  /** 7 Oct 2026, the Clips page: every finished clip on this PC, newest first. */
  /** `tidying` is true while clips with an old kind of name are being renamed; ask again in a moment. */
  'clips/list': { params: void; result: { clips: ClipFile[]; folder: string; tidying?: boolean } };
  /** The web address the clips can be played from ("https://csgoproject.clips/"); '' when it cannot be done. */
  'clips/player': { params: void; result: { base: string } };
  /** One clip by its file name: opened in the usual video player, or shown in its folder. */
  'clips/open-file': { params: { file: string; show?: boolean }; result: { file: string } };
  'clips/delete': { params: { file: string }; result: Record<string, never> };
  /**
   * 10 Nov 2026, the Demos page (Misc menu): every match recording on this
   * PC, newest first. `gameSet` is false when the game's place is not set.
   */
  'demos/list': { params: void; result: { demos: DemoFile[]; folder: string; gameSet: boolean } };
  /**
   * Opens a recording in the game: the open game is told to play it, or the
   * game is started straight into it (`started`). `note` is something to tell
   * the player ('' for nothing). Refused during a match.
   */
  'demos/watch': { params: { demo: string }; result: { message: string; note: string; started: boolean } };
  /** Shows a recording in its folder. */
  'demos/show': { params: { demo: string }; result: Record<string, never> };
  'demos/delete': { params: { demo: string }; result: Record<string, never> };
  /**
   * 28 Nov 2026, the Montage page (Misc menu): raw footage for frag movies.
   * Supporter and above, and staff. `signedIn` is false while the launcher is
   * still signing in (ask again in a moment).
   */
  'montage/access': { params: void; result: { allowed: boolean; signedIn: boolean } };
  /**
   * Every kill you made in one recording from demos/list. Takes a few seconds.
   * `server` says it is a game server's own recording: only those can be
   * filmed from any view but your own eyes.
   */
  'montage/read': {
    params: { demo: string };
    result: { map: string; player: string; tickRate: number; rounds: number; kills: MontageKill[]; server: boolean };
  };
  /**
   * Films the picked kills out of sight; follow it with montage/status.
   * `preview` (29 Nov 2026) films the same kills and view quickly, small and
   * at 30 pictures a second, to check the camera before the long film.
   */
  'montage/film': {
    params: { demo: string; ticks: string[]; options: MontageOptions; preview?: boolean; label?: string };
    result: MontageStatus;
  };
  /**
   * The film list (29 Nov 2026): kills from several recordings filmed one
   * after another with the same settings. Each recording keeps its own view
   * and camera points. Follow it with montage/status.
   */
  'montage/film-list': { params: { items: MontageListItem[]; options: MontageOptions }; result: MontageStatus };
  /** The latest preview's videos, and one played in the PC's video player (29 Nov 2026). */
  'montage/previews': { params: void; result: { files: MontageFile[] } };
  'montage/watch-preview': { params: { file: string }; result: Record<string, never> };
  /**
   * Camera points set inside the game (29 Nov 2026): a server recording opens
   * in the game with K bound to save where the camera is and J to take the
   * last one back. Once the game is closed, montage/camera-status gives the
   * points.
   */
  'montage/camera-start': { params: { demo: string }; result: MontageCameraSession };
  'montage/camera-status': { params: void; result: MontageCameraSession };
  'montage/status': { params: void; result: MontageStatus };
  /** The finished footage on this PC (csgo\\cs_montage), newest first. */
  'montage/list': { params: void; result: { files: MontageFile[]; folder: string; movie?: MontageMovieParts } };
  /**
   * The frag movie (12 Dec 2026). movie-again edits the last movie's filmed
   * clips again with these settings, without filming; follow it with
   * montage/status. movie-clear deletes those filmed clips.
   */
  'montage/movie-again': { params: { options: MontageOptions }; result: MontageStatus };
  'montage/movie-clear': { params: void; result: Record<string, never> };
  /**
   * The evening of 12 Dec 2026: the player picks a song for the frag movie in
   * the window's own file dialog; the launcher copies it into cs_montage\_music
   * and finds its beat. `file` goes into MontageOptions.movieMusic.
   */
  'montage/pick-music': {
    params: void;
    result: { cancelled: boolean; file?: string; message?: string; seconds?: number; bpm?: number };
  };
  /** Opens the footage folder, with one piece of footage picked out when `file` names it. */
  'montage/show': { params: { file?: string }; result: Record<string, never> };
  'montage/delete': { params: { file: string }; result: Record<string, never> };
  /** Brings up Windows' "How do you want to open this file?" window for one video, to send it to an editing program. */
  'montage/open-with': { params: { file: string }; result: Record<string, never> };
  /**
   * Your recent matches that the game servers have a recording of (the last
   * two weeks). Every view but your own eyes needs the server's recording.
   * Supporter and above, and staff; asked of the host.
   */
  'montage/server-recordings': { params: void; result: { recordings: MontageServerRecording[] } };
  /** Downloads one of them into the game folder, in the background; follow it with montage/get-recording-status. */
  'montage/get-recording': { params: { file: string }; result: MontageDownload };
  'montage/get-recording-status': { params: void; result: MontageDownload };

  /**
   * Warm-up routines (29 Nov 2026, pages/Warmup.tsx). `document` is the page's
   * own JSON (the player's routines and past runs), kept on this PC; empty
   * when there is none yet. `maps` is every map in the game. `last` is what
   * the game wrote about the routine that ran last.
   */
  'warmup/read': { params: void; result: { document: string; maps: WarmupMap[]; gameSet: boolean; last: WarmupLog } };
  'warmup/save': { params: { document: string }; result: Record<string, never> };
  /** unreadable (review round 3): the movements file is there but could not be read; it is kept as it is.
   *  damagedRemoved (22 Dec 2026): a damaged movements file was removed; sent once. */
  'warmup/moves': { params: void; result: { moves: WarmupMovement[]; refused?: WarmupMoveRefusal[]; unreadable?: boolean; damagedRemoved?: boolean } };
  'warmup/move_refused_clear': { params: void; result: Record<string, never> };
  'warmup/move_delete': { params: { id: string }; result: { moves: WarmupMovement[] } };
  'warmup/move_rename': { params: { id: string; name: string }; result: { moves: WarmupMovement[] } };
  'warmup/move_import': { params: { code: string }; result: { moves: WarmupMovement[]; added: string; name: string; map: string } };
  /** The routine that is running, or ran last, read from the game's console log. */
  'warmup/status': { params: void; result: WarmupLog };
  /** Writes the routine into the game and loads it: in the open game, or a new one (`started`). */
  'warmup/start': { params: { routine: WarmupRoutine }; result: { message: string; started: boolean; token: number } };

  /**
   * The community ladder, ordered by rating by the service.
   *
   * `season` asks for a PAST season's final standing instead of the live table;
   * omitted (or 0) means the ladder as it stands now. The number is the
   * INTERNAL season number -- see season.ts, where "Season 1" is 9.
   */
  /** `mode` 'wingman' is the Wingman ladder (its own rating); otherwise competitive. */
  'elo/leaderboard': { params: { season?: number; mode?: LadderMode }; result: Ladder };

  /**
   * One player's totals for ONE season.
   *
   * Deliberately not part of profile/view: that command clears and refetches
   * the whole page (inventory, friends, persona), and moving a season picker
   * should cost one small read rather than a rebuilt profile.
   */
  'elo/season-stats': {
    /**
     * `mode` (14 Nov 2026, the Stats page's 5v5 / Wingman switch): the totals
     * cover that mode only and `rows` carries its newest 50 maps. `season` 0
     * is every season.
     */
    /** year (23 Dec 2026): 2026 is the calendar year, for the Stats page's "2026" choice. */
    params: { steamId?: string; season: number; year?: number; mode?: StatsMode };
    result: SeasonStats;
  };

  /**
   * The whole inventory, sorted and filtered natively.
   *
   * Not paged. The sort is a total order the launcher computes, so paging it
   * across the bridge would mean re-sorting per request or trusting an index
   * the page could get wrong. The metadata is small; artwork and prices come
   * separately, and only for what is on screen.
   */
  /**
   * The game's item limit (6 Dec 2026): how many items the game would load
   * (the backpack, without storage unit contents), the most it may be given,
   * and whether this player is over it. Searching and starting the game are
   * refused while over.
   */
  'inventory/game-limit': {
    params: void;
    result: { count: number; limit: number; over: boolean };
  };
  /**
   * The inventory limit (6 Dec 2026): what "quick sell the cheapest items
   * down to the limit" would sell. `need` is how many must go, `sellCount`
   * how many of those the host can quick sell, `shortBy` how many would be
   * left to sort out by hand. `totalCents` is roughly what it pays.
   */
  'inventory/limit-quote': {
    params: void;
    result: {
      available: boolean;
      enabled: boolean;
      count: number;
      limit: number;
      over: boolean;
      need: number;
      sellCount: number;
      shortBy: number;
      totalCents: number;
      valueCents: number;
      money: MoneyFormat;
    };
  };
  /** Sells the next part (up to 1,000 items) of that list. Refused while the game runs. */
  'inventory/limit-sell': {
    params: void;
    result: {
      soldCount: number;
      totalCents: number;
      count: number;
      remaining: number;
      done: boolean;
      nothingLeftToSell: boolean;
      money: MoneyFormat;
    };
  };

  'inventory/list': {
    params: { sort?: InventorySort; filter?: string; currency?: string };
    result: InventoryView;
  };

  /**
   * Float medals: which of the signed-in player's skins are the No.1, No.2
   * and No.3 lowest float of that exact skin across EVERY player on the
   * host. The host ranks; this only carries the answer. An item with no
   * entry has no medal. `contenders` is how many copies of the skin exist on
   * the host, for the tooltip.
   */
  'inventory/float-ranks': { params: void; result: { ranks: FloatRankEntry[] } };

  /**
   * Artwork for items the page has been shown, asked for BY KEY.
   *
   * Keys are opaque and only ever ones the launcher handed out, so the page
   * cannot ask for artwork for an item it was never shown. One command covers
   * all three sources: your inventory, a trade partner's, and an offer's items.
   *
   * The first call resolves a multi-megabyte item sheet over the network, which
   * is exactly why it is not part of the lists -- the grid would have waited on
   * it before drawing anything.
   */
  'items/images': { params: { keys: string[] }; result: { images: Record<string, string> } };
  /**
   * Everything the 3D viewer needs for one item, extracted from the player's
   * own game files into the preview cache (see ItemPreview). By inventory id,
   * or by name + float + pattern for an item you do not own. Slow the first
   * time a weapon is opened (textures are converted), instant after.
   */
  'items/preview': {
    params:
      | { itemId: number }
      | {
          name: string;
          floatValue?: number | null;
          pattern?: number | null;
          /** `placement`: where a moved sticker sits (free sticker placement); absent on its slot's spot. */
          stickers?: { slot: number; kit: number; wear: number; placement?: StickerPlacement }[];
          /** Draws the StatTrak counter, showing statTrakKills (0 when left out). */
          statTrak?: boolean;
          statTrakKills?: number;
        };
    result: ItemPreview;
  };
  /**
   * The Loadout combo (20 Oct 2026): a weapon held in first person, in the
   * side's gloves -- the equipped pair, or the side's default gloves when
   * `gloveItemId` is 0 or left out. Both meshes come back in the weapon's
   * model space, posed: the weapon's viewmodel in the first frame of its
   * idle, the gloves' first-person arms bone-merged onto it as the game
   * does. `arms` is null when there were no gloves to show or they could
   * not be merged; `debug.armsError` says why.
   */
  'items/preview-loadout': {
    params: { weaponItemId: number; gloveItemId?: number; team: 'T' | 'CT' };
    result: ItemPreviewLoadout;
  };
  /**
   * The sticker studio (22 Oct 2026): the model the game will make for one
   * sticker placed on the player's gun, made by the game's own code. By the
   * gun's inventory id; `placement` in the slot's own frame, as the item
   * keeps it (StudioHandle.slotPlacement).
   */
  'items/sticker-model': {
    params: { itemId: number; slot: number; placement: StickerPlacement };
    result: StickerModelResult;
  };
  /**
   * Who has held an item: its present holder and every hand before, newest
   * first, for the 3D preview's ownership strip. Takes the HOST item id
   * (`dbItemId`), which both an inventory row and a trade row carry. As
   * public as the item itself.
   */
  'items/history': { params: { dbItemId: number }; result: ItemHistory };

  /**
   * One page of every skin on the server, through the host from the website's
   * Skins Database (19 Dec 2026). Why there is none is an answer (`problem`),
   * not a failure, so the page can say it in the player's language.
   */
  'skindb/list': { params: SkinDatabaseQuery; result: SkinDatabaseList };
  /** The choices for one of its filters. */
  'skindb/choices': { params: { list: SkinDatabaseChoiceList }; result: SkinDatabaseChoices };

  /** Pending offers and recent history, split into what you give and get. */
  'trade/list': { params: void; result: TradeView };
  /** Someone else's inventory, for building an offer. Not gated on friendship. */
  'trade/partner': {
    params: { steamId: string };
    result: { steamId: string; items: TradeItem[]; money: MoneyFormat };
  };
  /**
   * Your own tradeable items, in the same shape as a partner's.
   *
   * Carries your WALLET too, because the composer needs a ceiling to hold its
   * cash field to and a second command for it could disagree with this one.
   * Deliberately not sent for a partner: what somebody else can pay is between
   * them and the host, which re-checks it when the offer is accepted.
   */
  'trade/mine': {
    params: void;
    result: {
      items: TradeItem[];
      wallet: string;
      walletCents: number;
      currency: string;
      /**
       * The display currency itself, because the composer derives two figures
       * no command can precompute: a side's running total as items are
       * ticked, and the cash typed into the money field -- which is typed in
       * THIS currency and converted to wallet cents with its rate.
       */
      money: MoneyFormat;
    };
  };
  /**
   * Proposes an offer. The host validates and reserves every item.
   *
   * `giveCents`/`receiveCents` put money on either side, in CENTS -- the page
   * never sends a formatted amount, because parsing "$1,250.00" back into a
   * number is how a decimal place eventually goes missing. Nothing is taken
   * from a wallet here; the money moves, atomically with the items, on accept.
   */
  'trade/create': {
    params: {
      steamId: string;
      give: number[];
      receive: number[];
      giveCents?: number;
      receiveCents?: number;
      /**
       * A storage unit is on either side. The host expands a unit into its
       * contents itself; this only makes the launcher ask with a verb a host
       * that predates unit contents refuses out loud, instead of moving an
       * empty box.
       */
      carriesUnits?: boolean;
      /** Up to 200 characters shown to the receiver. The host counts too. */
      note?: string;
      /**
       * Makes this a COUNTER to an offer you received: the host resolves
       * that one as "countered" and creates this one in the same transaction.
       * The trade id string every offer row carries.
       */
      counterOf?: string;
    };
    result: { message: string };
  };
  /** Executes an offer you received. Atomic: all of it, or none. */
  'trade/accept': { params: { tradeId: string }; result: { message: string } };
  /** Declines one you received, or cancels one you sent -- the host decides which. */
  'trade/decline': { params: { tradeId: string }; result: { message: string } };

  // -- trades overhaul (2026-09-14) -------------------------------------------
  // All host round trips. On a community host that predates them the launcher
  // answers with one sentence ("This community host has not been updated for
  // ... yet") rather than the host's "Unknown action.".

  /** Block a player: neither of you can offer the other, and open offers between you are cancelled. */
  'trade/block': { params: { steamId: string }; result: { message: string } };
  'trade/unblock': { params: { steamId: string }; result: { message: string } };
  /** The players YOU blocked. Who blocked you is never listed. */
  'trade/blocks': { params: void; result: { blocks: BlockedPlayer[] } };
  /** Who may send you offers, and whether the reverse Looking-for view is on. */
  'trade/settings': { params: void; result: TradeSettings };
  'trade/settings-set': { params: TradeSettings; result: { message: string } };
  /** Catalog search for the Looking-for composer. Empty query = no rows. */
  'trade/definition-search': {
    params: { query: string };
    result: { definitions: CatalogDefinition[] };
  };
  /** Your Looking-for list. */
  'trade/wants': { params: void; result: { wants: TradeWant[] } };
  'trade/want-add': {
    params: { definitionId: string; wearMin: number; wearMax: number; statTrak: number };
    result: { message: string };
  };
  'trade/want-remove': { params: { wantId: string }; result: { message: string } };
  /**
   * Who owns what you are looking for, right now. `wanted` is the reverse:
   * who is looking for what you own -- empty unless you turned that on.
   */
  'trade/want-matches': {
    params: void;
    result: { matches: TradeWantMatch[]; wanted: TradeWantMatch[]; money: MoneyFormat };
  };
  /** Your not-for-trade items (host item ids). */
  'trade/no-offers': { params: void; result: { itemIds: number[] } };
  /** Replaces the whole not-for-trade set. */
  'trade/no-offers-set': { params: { itemIds: number[] }; result: { message: string } };

  /** Every currency the launcher offers, from the list its conversion uses. */
  'inventory/currencies': { params: void; result: { currencies: CurrencyOption[] } };

  /**
   * What is inside ONE storage unit, on demand.
   *
   * `inventory/list` sends a unit's contents as a count and a value only:
   * hovering a unit is rare and a unit can hold hundreds of items, so the
   * common case does not pay for the rare one. `unitId` is the unit's own
   * `InventoryEntry.id`. The rows come in the trade shape so the popover draws
   * the same compact card an offer row does.
   */
  'inventory/stored': { params: { unitId: number }; result: StoredContents };

  /** Locking an item is what makes Clear Inventory spare it (cases are spared regardless). */
  'inventory/lock': { params: { itemId: number }; result: { message: string } };
  /** 18 Oct 2026: lock (or unlock) a whole selection, one persist. Not a toggle. */
  'inventory/lock-many': { params: { itemIds: number[]; locked: boolean }; result: { message: string } };
  /**
   * Storage units from the launcher (9 Oct 2026). `inventory/store` puts the
   * items (local ids) into the unit; `inventory/retrieve` takes the named rows
   * (host ids, as the popover lists them) or everything out. Both refused
   * while the game runs. A unit cannot hold a unit, keys and equipped items
   * stay out, and a unit holds at most 1000.
   */
  /**
   * The filtered clear (9 Oct 2026): the one Clear inventory button. Every
   * filter optional and ANDed; amounts in `currency`; `dryRun` plans only.
   * Locked and equipped items, storage units and their contents are always
   * kept; an item still being priced is never deleted; an unpriced one only
   * with `includeUnpriced` and no price range.
   */
  'inventory/clear-by': {
    params: {
      types: string[];
      rarities: string[];
      collections: string[];
      floatMin: number;
      floatMax: number;
      priceMin: number;
      priceMax: number;
      currency: string;
      includeUnpriced: boolean;
      query: string;
      dryRun: boolean;
      /**
       * 18 Oct 2026: SELECT instead of clear -- the answer carries `itemIds`
       * for the grid and nothing is deleted. Equipped items are included;
       * locked ones unless `skipLocked` (default true).
       */
      select?: boolean;
      skipLocked?: boolean;
      /** Select only: a storage unit itself may match (the standing filter panel). */
      includeUnits?: boolean;
    };
    result: ClearByPlan;
  };
  'inventory/store': { params: { itemIds: number[]; unitId: number }; result: { message: string } };
  'inventory/retrieve': {
    params: { unitId: number; dbItemIds?: number[]; itemIds?: number[] };
    result: { message: string };
  };
  /**
   * M38: equip an item for a team from the launcher ("none" unequips). Refused
   * while the game is running -- it owns the loadout then -- and for anything
   * that is not a weapon, knife or glove.
   */
  'inventory/equip': { params: { itemId: number; team: EquipTeam }; result: { message: string } };

  /**
   * 30 Nov 2026: three loadouts to switch between. `active` is the one that
   * is on. `items` is how many items a loadout that is off holds (the page
   * counts the one that is on from the inventory); `used` is false for a
   * loadout never switched to, which starts as a copy of what is on. `name`
   * is the player's own name for it, empty when not named (the page then
   * shows "Loadout 1" and so on).
   */
  'loadout/sets': {
    params: void;
    result: { active: number; sets: Array<{ id: number; used: boolean; items: number; name: string }> };
  };

  /**
   * Names loadout `id` (1 to 3). An empty name takes the name off. Answers
   * the name as stored: trimmed, at most 24 characters. Only the player
   * ever sees it.
   */
  'loadout/rename': { params: { id: number; name: string }; result: { id: number; name: string } };

  /**
   * Switches to loadout `to` (1 to 3). What is on now is kept under the
   * loadout being left. `fresh`: `to` had never been used, so nothing changed
   * and it starts as a copy. `changed`: something was put on. `missing`:
   * items it held that are gone or in a storage unit (those slots are stock).
   * Refused while the game is running, like an equip.
   */
  'loadout/switch': {
    params: { to: number };
    result: { active: number; fresh: boolean; changed: boolean; missing: number };
  };

  /**
   * Permanent, and it reaches the in-game inventory. The page confirms; the
   * native side does not track an armed state, because a command that deletes
   * is a command that deletes.
   */
  'inventory/delete': { params: { itemIds: number[] }; result: { message: string } };
  'inventory/clear': { params: void; result: { message: string } };
  /**
   * Clear every LOOSE item whose settled price is under `max`, given in the
   * display currency `currency`. Items with no price -- none known, or a
   * lookup still running -- are never deleted, whatever the amount; locked,
   * equipped, cases, storage units and their contents are spared as in a clear.
   * `dryRun` answers with the plan and deletes nothing (the page's preview).
   */
  'inventory/clear-under': {
    params: { max: number; currency: string; dryRun: boolean };
    result: ClearUnderPlan;
  };
  /**
   * The sticker studio's Make craft (21 Oct 2026): puts up to ten of the
   * player's own sticker items on one of their guns in ONE host transaction
   * and uses the sticker items up -- nothing is applied one at a time, and a
   * refusal leaves everything as it was. `itemId` is the gun's local id;
   * each sticker names a free slot (0-9), the sticker item (local id) that
   * goes on, its kit, and where it goes (`placement` absent: the slot's own
   * spot). Refused while the game is running (the GC does not adopt a
   * launcher change to an item it already knows mid-session), when a slot is
   * taken, and with the host's reason when it says no (a pending trade, a
   * list gone stale). The answer carries the gun's stickers as the host now
   * holds them; the inventory is reloaded by `inventory.changed`.
   */
  'inventory/craft': {
    params: {
      itemId: number;
      stickers: CraftStickerPick[];
      /**
       * Slots whose sticker comes off in the same transaction, scraped as the
       * game scrapes it (destroyed, not handed back). A scraped slot may take
       * a new sticker; a craft may only scrape.
       */
      scrape?: number[];
      /**
       * The page's key for this composition (6 Nov 2026): the idempotency
       * keys of any bought stickers are made from it, so pressing Make craft
       * again after a lost answer is the same purchase to the host, not a
       * second one. Up to 64 of A-Z a-z 0-9 and hyphen.
       */
      requestKey?: string;
    };
    result: CraftResult;
  };

  /**
   * Charms and sticker slabs on guns (6 Dec 2026): which of the player's guns
   * carry one, and what a Dog Tag and a sticker slab cost. Also hands the list
   * to the launcher, which writes it into the game's inventory file.
   */
  'inventory/charms': { params: void; result: WeaponCharmsView };
  /**
   * Puts a charm on one of the player's guns, moves it, or takes it off
   * (`charmId` 0). A Dog Tag is bought from the Wallet as it goes on; a sticker
   * slab uses up one of the player's stickers (`stickerItemId`, local id) plus a
   * small fee. Putting a new charm on, or taking one off, destroys the old one.
   * Moving the charm already on costs nothing. Refused while the game runs.
   */
  'inventory/charm': {
    params: {
      itemId: number;
      charmId: number;
      stickerItemId?: number;
      placement?: CharmPlacement;
      requestKey?: string;
      /** A CS2 charm's pattern, 0 to 100000 (8 Dec 2026). */
      pattern?: number;
      /** The price the studio showed for it (inventory/charm-price); the host refuses a higher one. */
      expectedCents?: number;
    };
    result: { message: string; charm: WeaponCharm | null };
  };
  /**
   * What a CS2 charm costs in a pattern (8 Dec 2026): the host's price, from
   * CSFloat listings of that charm near that pattern, the same one
   * inventory/charm is charged. Missing from an older launcher.
   */
  'inventory/charm-price': { params: { charmId: number; pattern: number }; result: CharmPatternQuote };
  /**
   * Which of these items carry a charm or a sticker slab (11 Dec 2026), by
   * their permanent ids, whoever owns them: the mark on an item card. Items
   * without one are left out. Missing from an older launcher.
   */
  'inventory/charm-marks': { params: { dbItemIds: number[] }; result: { marks: CharmMark[] } };

  /**
   * The Season Pass (6 Nov 2026): the player's reward track. `preview`
   * (an admin's launcher only) builds the model locally from `previewEarned`
   * Stars so the page can be seen before the host has the pass.
   */
  'pass/state': { params: { preview?: boolean; previewEarned?: number } | void; result: PassView };
  /** Claims one unlocked, unclaimed tier of the current lap. */
  'pass/claim': { params: { tier: number; requestKey?: string; preview?: boolean }; result: PassClaimResult };

  /**
   * The sticker studio's shop (6 Nov 2026): every sticker in the catalog,
   * searched by `query` (ranked, at most `limit`, with artwork) and/or priced
   * exactly by `names` (no artwork). Every answer carries the wallet.
   */
  'studio/sticker-search': {
    params: { query?: string; names?: string[]; limit?: number };
    result: StudioStickerSearch;
  };

  /** Starts the game. Fails with a reason the player can act on. */
  'game/launch': { params: void; result: GameLaunched };

  /** Whether a game started by THIS launcher is still running. */
  'game/state': { params: void; result: GameState };

  /**
   * 22 Dec 2026: what last went wrong with the game, for the window over every
   * page (GameProblemDialog). "files": it closed within a minute with exit
   * code 1 (damaged game files). "crash": it crashed; where the crash file is
   * kept on this PC, and whether a ticket was already opened for this kind of
   * crash. Null when there is nothing to show. "game.problem" says to re-read.
   */
  'game/problem': { params: void; result: { problem: GameProblem | null } };
  'game/problem-dismiss': { params: { id: number }; result: null };
  /** "Bring it to the front": the open game. */
  'game/front': { params: void; result: { open: boolean; hasWindow: boolean } };
  /** "Close it": every open copy of the game, up to 15 seconds. */
  'game/close': { params: void; result: { closed: number; allExited: boolean } };
  /**
   * Check and fix files: opens the installer on its own screen and closes the
   * launcher. Fails with "installer-missing" or "installer-refused".
   */
  'game/check-files': { params: void; result: null };
  /** Whether the installer starts Check and fix files by itself (--repair). */
  'game/installer-repair': { params: void; result: { repair: boolean } };
  /** Opens the folder with the crash file (or its .txt) picked. */
  'crash/show-file': { params: { which: 'dump' | 'log' }; result: null };
  /**
   * "Open a ticket for me" (crash_tickets.hpp on the host). Only text is sent,
   * never the file. Fails with the host's words.
   */
  'crash/ticket': {
    params: void;
    result: { state: 'new' | 'waiting' | 'soon' | 'no_discord' | 'busy'; ticket: string; wait: number; soonKind?: '' | 'recent' | 'limit' };
  };
  /** Has the bot opened it? Asked every 10 seconds for at most 2 minutes. */
  'crash/ticket-state': {
    params: { ticket: string };
    result: { state: 'new' | 'posted' | 'not_in_server' | 'failed' | 'unknown'; channel: string };
  };

  /**
   * Avatar URLs for players on screen, keyed by Steam id.
   *
   * The URL only -- the browser fetches and caches the image. A player with no
   * public avatar is simply absent from the answer, which is how the page
   * knows to keep their monogram rather than showing a broken image.
   */
  'players/avatars': {
    params: { steamIds: string[] };
    result: { avatars: Record<string, string> };
  };

  /** Where startup time went. Diagnostics only. */
  'diag/startup': { params: void; result: StartupTiming };
  /** Per-command bridge timings, slowest total first. Diagnostics only. */
  'diag/bridge-metrics': { params: void; result: { commands: CommandTiming[] } };

  /**
   * Whether anyone is signed in, and what the launcher can see about Steam.
   *
   * There is no password anywhere in this flow. Both tabs authenticate through
   * the Steam client running on the machine; Sign Up differs only in consuming
   * an invitation code where the community runs in closed mode.
   */
  'auth/state': { params: void; result: AuthState };
  /**
   * Signs in, or signs up. Rejects with a reason a player can act on -- an
   * invite gate and a suspension are not the same news, and the classic client
   * says which.
   */
  'auth/sign-in': {
    params: { register: boolean; inviteCode: string; rememberMe: boolean };
    result: { message: string };
  };
  'auth/sign-out': { params: void; result: null };
  /**
   * 14 Nov 2026: "Open a ticket" on the identity lock screen. Leaves a request
   * for a moderator to reset this account's identity token; the Discord bot
   * opens the ticket. state: "new" (sent), "waiting" (one was already open),
   * "soon" (one was sent in the last 15 minutes) or "fine" (the lock is gone,
   * press Try again). "vps" (22 Dec 2026): an admin's, which only somebody on
   * the host's own PC can say yes to, for when Steam is down.
   */
  'auth/identity-ticket': {
    params: { note: string };
    result: {
      ticket: string;
      state: 'new' | 'waiting' | 'soon' | 'fine' | 'vps';
      discordLinked: boolean;
      /** 22 Dec 2026: staff ask the player for this, so a stranger's request stands out. */
      matchCode?: string;
    };
  };

  /**
   * "Sign in through Steam" on the lock screen (22 Dec 2026). start opens the
   * browser; ask for status once a second; when it says ready, sign in as
   * usual and the launcher sends the proof along. Somebody who is signed in
   * already (an admin whose rights need it) asks for "send" instead.
   */
  'auth/steam-proof': {
    params: { what: 'start' | 'status' | 'cancel' | 'send' };
    result: { state: 'idle' | 'waiting' | 'ready' | 'failed'; error: string };
  };

  /**
   * 22 Dec 2026: where this Steam account's request for an invitation code is
   * up to. Fails when the host cannot say (an older host, no connection).
   */
  'auth/invite-state': {
    params: void;
    result: {
      state: 'player' | 'code' | 'checking' | 'staff' | 'fix' | 'denied' | 'none';
      /** For denied: when they may try again, epoch seconds; 0 = not said. */
      retryAt: number;
      /** The website's page to verify without Discord; "" until it is live (or an older host). */
      webVerifyUrl?: string;
      /** The host has join in the launcher on (29 Dec 2026). Missing = off. */
      join?: boolean;
      /**
       * True when this PC proved the account through Steam, so the answer is
       * the whole one. Without it staff and fix read as checking, and a check
       * that did not pass reads as none.
       */
      proven?: boolean;
    };
  };
  /** A code on the clipboard if there is exactly one, else "". Nothing else of the clipboard. */
  /** auto: looking by itself, so only a code with its dashes counts. */
  'auth/clipboard-code': { params: { auto: boolean }; result: { code: string } };
  /**
   * A code from the website's csgoproject://invite/ link, taken once; ""
   * when none, or when this launcher is signed in already.
   */
  'auth/pending-invite': { params: void; result: { code: string } };
  /**
   * 22 Dec 2026: whether this signed-in player must accept the terms, and the
   * versions and lowest age to show. Fails when the host cannot say (the
   * launcher then lets them carry on and asks next start).
   */
  'auth/legal-state': {
    params: void;
    result: {
      needed: boolean;
      /** They accepted an older version before: the "we've changed our terms" wording. */
      changed: boolean;
      terms: string;
      eula: string;
      privacy: string;
      minAge: number;
      /** One or two English lines on what changed; may be empty. */
      changeNote: string;
      /** The FPS switch is shown only once the launcher really collects FPS. */
      fps: boolean;
      /** Only the FPS question is new: collecting started after they accepted. */
      fpsOnly: boolean;
      /** Where the switch starts: off only after a real earlier "off". */
      fpsOn: boolean;
      /** A real "yes" is saved, so FPS may be collected from this player. */
      fpsCollect: boolean;
      /** The account the screen is shown for; sent back with the accept. */
      steamId: string;
    };
  };
  /**
   * Fails with a code only: legal_changed (fetch the pages again),
   * legal_account (the Steam account changed), legal_busy, legal_settings,
   * legal_ticks. The page words them in the player's language.
   */
  'auth/legal-accept': {
    params: {
      steamId: string;
      terms: string;
      eula: string;
      privacy: string;
      minAge: number;
      acceptTerms: boolean;
      readPrivacy: boolean;
      oldEnough: boolean;
      fpsOnly: boolean;
      /** notAsked whenever the switch was not shown. */
      fps: 'on' | 'off' | 'notAsked';
    };
    result: null;
  };
  /** 23 Dec 2026: the Settings switch for FPS sharing (saved on the host). Fails with a code only. */
  'auth/fps-set': { params: { on: boolean }; result: null };
  /**
   * 23 Dec 2026: how many posts are unread on the website's Messages page for
   * the signed-in player. The number only, never message text. Fails when the
   * host cannot say (an older host): the button then shows no number.
   */
  'messages/unread': { params: void; result: { open: boolean; unread: number } };
  /** 27 Dec 2026: unread important staff messages (ImportantMessagePopup.tsx). */
  'messages/important': { params: void; result: { open: boolean; important: number } };
  /** One sign-up step for the numbers (install id only, no names). */
  'auth/signup-step': { params: { step: SignupStep }; result: null };
  // 27 Dec 2026: join in the launcher, no code (joinLauncher.ts).
  'auth/join-state': { params: void; result: JoinAnswer };
  'auth/join-apply': { params: JoinForm; result: JoinAnswer };
  'auth/join-answer': { params: { text: string }; result: JoinAnswer };

  /**
   * csgo_project_controller.cfg, as the Settings page needs it.
   *
   * Not here: the language selection. It only changes strings the classic
   * client draws, and this interface is English until it is translated -- a
   * control that appears to do something it cannot is worse than one that is
   * absent. The stored value is left alone.
   */
  'settings/get': { params: void; result: LauncherSettings };
  /**
   * What the game will actually be started with, and what Save would correct.
   * Computed natively: this is the command line, and a preview derived
   * separately in TypeScript is a promise the launcher has not made.
   */
  'settings/preview-args': {
    params: { args: string };
    result: { commandLine: string; corrections: string[] };
  };
  'settings/save-path': { params: { path: string }; result: { path: string; message: string } };
  /**
   * Opens the platform's file dialog. `cancelled` is not a failure -- the
   * player just decided something.
   */
  'settings/browse-path': {
    params: void;
    result: { cancelled: boolean; path: string; message: string };
  };
  'settings/save-args': { params: { args: string }; result: { args: string; message: string } };
  /** Volume and mute together; an omitted field is left as it was. */
  'settings/sound': {
    params: { volume?: number; enabled?: boolean };
    result: {
      volume: number;
      enabled: boolean;
      /**
       * Whether the audio device actually took the new level, as opposed to
       * whether the launcher stored it.
       *
       * These are different facts and used to be conflated. MCI's
       * `setaudio ... volume` can be refused outright depending on the
       * machine's mpegvideo codec, and SoundPlayer discarded that error -- so
       * the slider moved, the readout updated, the config file was written,
       * and every clip kept playing at the old level. This is that error,
       * finally surfaced.
       *
       * False is NOT a failed command: the setting is saved, and every clip
       * re-asserts the level as it plays, so the next sound is usually right
       * anyway. It exists so Settings can say something true instead of
       * something reassuring.
       */
      volumeApplied: boolean;
      message: string;
    };
  };
  /** Fails with a reason when muted or silent, rather than playing nothing. */
  'settings/sound-test': { params: void; result: null };
  /**
   * Play or stop a named launcher sound. `id` names one clip
   * ('accept-timer' | 'match-found' | 'click' | 'message' | 'notification');
   * an unknown id is ignored rather than an error. `sound/stop` exists for the
   * one clip that is not fire-and-forget -- the ready-check countdown, which
   * has to be silenced the instant everyone accepts so it never overlaps the
   * match-found sting. See MatchAcceptGate.tsx and SoundPlayer.
   */
  'sound/play': { params: { id: string }; result: null };
  'sound/stop': { params: { id: string }; result: null };
  /**
   * Play one of the GAME's own UI sounds by event name (20 Oct 2026): the
   * tile rollover, button press, case reveal by grade, contract typing. The
   * launcher reads it out of the player's own install (pak01) the first time
   * and caches it; nothing of Valve's ships with the launcher. Ids are the
   * GameSoundId union in gameSounds.ts. Never fails: a sound the install
   * cannot supply answers played=false with the reason, and plays nothing.
   */
  'sound/play-game': { params: { id: string }; result: { played: boolean; reason?: string } };
  /**
   * Rank tier and rating for a handful of players at once.
   *
   * Shaped like `players/avatars`, and used the same way: ask once per player
   * per session, from the shared cache in `ranks.ts`, never per render.
   *
   * A player the skill service does not know, or one still in placements, is
   * OMITTED from `ratings` rather than returned with a zero. Absent means "no
   * rank to show"; a rating of 0 would render as a real and terrible rank, and
   * during placements the service deliberately withholds the number so no
   * client can leak it.
   *
   * Capped at five ids -- the party size. The Elo host has no batch route yet,
   * so the launcher makes one request per id; a longer list wants the
   * leaderboard, not this.
   */
  'elo/ratings': {
    params: { steamIds: string[] };
    result: { ratings: Record<string, { skillRating: number; rankTier: string }> };
  };

  /**
   * Whether this Steam account is linked to a Discord account, and to whom.
   *
   * `linked: false` is a NORMAL answer, not an error -- it is the state the
   * forced-link interstitial exists for. The command fails only when the
   * backend could not be asked at all, and the page shows that as "could not
   * check" rather than as "not linked": defaulting an unknown link state to
   * unlinked would push a linked player back through the flow every time the
   * backend hiccuped.
   *
   * `known: false` with a `reason` covers the two states that are not
   * failures either -- no Steam account signed in, no community configured.
   */
  'discord/status': {
    params: void;
    result: {
      known: boolean;
      linked: boolean;
      /** A snowflake: 64-bit, so a STRING. JS numbers lose the tail. */
      discordUserId: string;
      discordUsername: string;
      /** Why the link state is unknown. Empty when `known`. */
      reason: string;
      /**
       * 22 Dec 2026: verified on our website instead of Discord, so the link
       * step may be skipped ("Link Discord later if you can"). The host decides.
       */
      optional?: boolean;
      /**
       * 23 Dec 2026: the host has not clearly said yet whether this account may
       * skip. The Discord screen stays (no Later) and the page asks again.
       */
      optionalPending?: boolean;
    };
  };

  /**
   * Starts the Discord connect flow.
   *
   * Asks the backend for an authorise URL and opens it in the player's own
   * BROWSER -- never in this WebView. An OAuth consent screen inside a
   * chromeless window with no address bar is indistinguishable from a phishing
   * page, and teaching players to type Discord credentials into our window is
   * the habit that gets their accounts taken.
   *
   * Answering does NOT mean the link succeeded: the player still has to
   * authorise in a window this process cannot see. Poll `discord/status`.
   */
  'discord/connect': { params: void; result: { opened: boolean; message: string } };

  /** Drops the link. The backend owns the row; this asks it to delete one. */
  'discord/unlink': { params: void; result: { message: string } };

  /**
   * Verifies this install against the community's current release, before the
   * sign-in screen is usable.
   *
   * NEVER FAILS AS A COMMAND. Every outcome -- including "we could not reach
   * the server" -- is a successful answer describing a state, so the page has
   * one shape to render rather than a result and a rejection that mean
   * overlapping things.
   *
   * Three statuses, and they are not interchangeable:
   *
   *   'up-to-date'    the two manifests describe the same release
   *   'out-of-date'   they do not; the player must run the installer, and
   *                   sign-in stays locked
   *   'check-failed'  the check could not run -- offline, no local manifest,
   *                   the server did not answer. RETRYABLE, and deliberately
   *                   not folded into 'out-of-date': telling somebody with a
   *                   flaky connection to reinstall is how a working install
   *                   gets destroyed.
   *
   * The comparison is the installer's own -- the release manifest against the
   * copy of it the installer left in the install root. Nothing is hashed; see
   * update_manifest.hpp for why that is the right check and not a cheap one.
   */
  'update/check': { params: void; result: UpdateCheck };

  /**
   * "Update now" on the out-of-date screen.
   *
   * Starts the installer's copy in the game folder with --update --then-play
   * (Windows asks the player for permission) and closes the launcher, whose
   * files are about to change; the installer opens it again when it is done.
   * Fails, and the launcher stays open, when the copy is missing or the player
   * says no to the Windows prompt.
   */
  'update/run': { params: void; result: null };

  /**
   * Opens a web address in the player's own BROWSER.
   *
   * Never in this WebView: navigating the launcher's WebView to a web page
   * replaces the launcher with a web page, in a window with no address bar and
   * no back button.
   *
   * Only http and https are honoured. Anything else -- `file:`, `javascript:`,
   * `data:` -- is refused with a reason, because the page can ask for any
   * string and those three are, respectively, reading the player's disk and
   * two spellings of script injection.
   */
  'shell/open-external': { params: { url: string }; result: null };

  /**
   * The community's news feed, for the right rail.
   *
   * Fetched by the launcher from the coordinator (GET /v1/news) and reshaped,
   * so the page never sees the backend's wire format.
   *
   * NEVER FAILS FOR A MISSING FEED. A community that has not configured one
   * answers `available: false` with a `reason` the panel prints -- that is a
   * state, not an error. The command fails only when it could not run at all.
   * Nothing is ever invented: there is no sample article, because a
   * placeholder headline in a news panel is indistinguishable from real news.
   */
  'news/list': { params: { limit?: number }; result: NewsFeed };

  /**
   * Re-runs the launcher's backend connection (`InventoryManager::connect_backend`).
   *
   * Diagnostics could say the inventory service was unreachable and offer
   * nothing to do about it -- the only remedy was restarting the launcher,
   * which also drops the session, the party and the queue.
   *
   * The result describes the state AFTER the attempt, so the page can show
   * connected-or-failed without a second read. It fails only when the command
   * itself could not run; an unreachable service is a successful call with
   * `connected: false`, because "we tried and it is down" is an answer.
   *
   * `message` never contains the service address -- see the note on the
   * success line in InventoryManager::connect_backend.
   */
  'inventory/reconnect': {
    params: void;
    result: { connected: boolean; backendMode: BackendMode; message: string };
  };

  /**
   * Sets the language, the currency, or both.
   *
   * An EMPTY string means "follow the system" and is stored as empty rather
   * than resolved -- see LauncherSettings.language for why that distinction
   * matters. Written to the same controller config the classic client reads
   * its `language` from, so the choice follows the player between front ends.
   */
  'settings/locale': {
    params: { language?: string; currency?: string };
    result: {
      language: string;
      currency: string;
      systemLanguage: string;
      systemCurrency: string;
      message: string;
    };
  };

  'settings/steam-bridge': {
    params: { enabled: boolean };
    result: { enabled: boolean; message: string };
  };
  /**
   * Whether the in-game inventory writes each skin's float on its tile.
   * Handed to the game as a cvar at launch, so it applies from the next start.
   */
  'settings/item-floats': {
    params: { enabled: boolean };
    result: { enabled: boolean; applied?: SettingApplied; message: string };
  };
  /**
   * Which in-game buy menu shows: the new grid (true) or the original wheel.
   * Handed to the game as a cvar at launch, so it applies from the next start.
   */
  'settings/buy-grid': {
    params: { enabled: boolean };
    result: { enabled: boolean; applied?: SettingApplied; message: string };
  };
  /**
   * Whether the mouse is kept on the game's screen while the game is the
   * active window. Applies to a running game within a couple of seconds.
   */
  'settings/lock-cursor': {
    params: { enabled: boolean };
    result: { enabled: boolean; message: string };
  };
  /**
   * The in-game watermark: on or off, and in the menus too or only during
   * matches. Handed to the game at launch, so it applies from the next start.
   */
  'settings/watermark': {
    params: { enabled: boolean };
    result: { enabled: boolean; applied?: SettingApplied; message: string };
  };
  'settings/watermark-always': {
    params: { enabled: boolean };
    result: { enabled: boolean; applied?: SettingApplied; message: string };
  };
  /** Whether the game saves a recording of every match on this PC. Applies from the next start. */
  'settings/record-matches': {
    params: { enabled: boolean };
    result: { enabled: boolean; applied?: SettingApplied; message: string };
  };
  /** "My connection is bad: smoother players": cl_interp_ratio 2 instead of 1 from the next start. */
  'settings/smooth-players': {
    params: { enabled: boolean };
    result: { enabled: boolean; message: string };
  };
  /**
   * Keep running in the system tray when the launcher is closed. On by
   * default. Applies straight away.
   */
  'settings/close-to-tray': {
    params: { enabled: boolean };
    result: { enabled: boolean; message: string };
  };
  /**
   * Faster into matches (18 Nov 2026): open the game when a match is found
   * and join as soon as the server is ready. On by default.
   */
  /** The "come and play" card (18 Nov 2026). On by default. */
  'settings/idle-nudge': {
    params: { enabled: boolean };
    result: { enabled: boolean; message: string };
  };
  'settings/fast-join': {
    params: { enabled: boolean };
    result: { enabled: boolean; message: string };
  };
  /** "Check my connection" (30 Dec 2026). "seen": it was offered, not by itself again. */

  /**
   * One player's public page, in one call.
   *
   * Blank `steamId` means your own. It is one command rather than four
   * because it is one page with one loading state -- and because four
   * independent reads is four chances to show a profile half-belonging to the
   * player you were looking at before.
   */
  'profile/view': { params: { steamId: string }; result: ProfileView };

  /**
   * Writes YOUR OWN bio. An empty string clears it.
   *
   * NO SUBJECT PARAMETER, deliberately: the signed-in account is the only
   * profile this can write, so there is no shape of the call that puts text on
   * somebody else's page. The launcher sanitises rather than refuses — control
   * characters and newlines go, whitespace runs collapse, anything past
   * ProfileView.bioMaxLength is cut on a character boundary — so a save always
   * succeeds and the page counts down to the limit rather than colliding with
   * it.
   */
  /** M39: replace the signed-in player's showcase (host item ids, in order; empty clears). */
  'profile/showcase-set': { params: { itemIds: number[] }; result: { message: string } };
  'profile/bio-set': {
    params: { bio: string };
    result: { message: string };
  };
  /** 22 Dec 2026: the role the player picks for the personal coach on each side ('' = automatic). Coach and Stats page only. */
  /**
   * 22 Dec 2026: the signed-in player's own personal coach, decided on the host
   * (Supporter and above). matchId: that map; none: the newest; role: their role.
   */
  'profile/coach': {
    /** first (22 Dec 2026): the one free line on the screen after the first 5 matches. */
    params: { matchId?: string; role?: boolean; mode?: string; first?: boolean };
    result: { access: 'open' | 'locked' | 'unknown' | 'first'; coach?: unknown; coachRole?: unknown; line?: unknown };
  };
  /**
   * 22 Dec 2026: the Sunday coaching session (Supporter and above, decided on
   * the host). peek: only whether one is unread. opened: mark them read.
   * enabled false: the host has it switched off (or is older).
   */
  'profile/coaching': {
    params: { peek?: boolean; opened?: boolean; useful?: boolean; week?: number };
    result: {
      access: 'open' | 'locked' | 'unknown';
      enabled: boolean;
      unread: boolean;
      sessions?: unknown;
      lastWeek?: number;
      readyAt?: number;
      saved?: boolean;
    };
  };
  /**
   * 23 Dec 2026, Your 2026: the signed-in player's own year card, decided on
   * the host. show false: nothing to show (switched off, not made, held or
   * banned). failed: the host could not be asked. event: what they did with it.
   */
  'profile/year-card': {
    params: { event?: 'opened' | 'saved' | 'copied' | 'text' | 'report' };
    result: { show: boolean; failed?: boolean; card?: unknown; first?: string; last?: string; staff?: unknown };
  };
  /** 23 Dec 2026, Your 2026: the card's picture (PNG, base64) into the CS:GO Project folder in Pictures. */
  'profile/year-card-save': {
    params: { png: string; year: number };
    result: { path: string };
  };
  'profile/coach-role-set': {
    params: { t: string; ct: string; igl: boolean };
    result: { message: string };
  };
  /**
   * Sets the signed-in player's display name; "" goes back to the Steam
   * persona. The host validates -- length, unique among chosen names, one
   * change a day -- and answers with the name as stored. Shown everywhere at
   * once: header, profile, friends lists, ladder, matchmaking.
   */
  'profile/name-set': {
    params: { name: string };
    result: { name: string; message: string };
  };

  /**
   * The Shop's Name Change (27 Sep 2026). A chosen name is locked, and this
   * is the only way to change it once set; profile/name-set is only for the
   * first, free choice. The page sends the new name and a request key (the
   * same key for a retry of the same purchase, so it is charged once), never
   * a price. The host checks the name, prices it and debits the wallet in
   * one transaction.
   */
  'shop/name-change': {
    params: { name: string; requestKey: string };
    result: { name: string; chargedCents: number; charged: string; message: string };
  };



  /**
   * Files a report. The page sends the PARTS; the launcher composes the body,
   * in the exact format the classic modal used, because the admin panel shows
   * it verbatim.
   */
  'profile/report': {
    /** matchId: set when the report is filed from a match scoreboard. */
    params: { steamId: string; reasons: number[]; rounds: string; explanation: string; matchId?: string };
    result: { message: string };
  };

  /**
   * Moderation. Present only in admin builds -- see OPTIONAL_COMMANDS in
   * contract.ts, which is why a player launcher not answering these is not a
   * stale launcher.
   *
   * Every one of them is re-authorised server-side against the admin_whitelist
   * table and written to the audit log. The permissions below decide which
   * panels the page DRAWS; they are a courtesy to the operator, not a control.
   */
  /**
   * Trade-up contracts (8 Oct 2026). The host runs every contract through
   * the game's own `mint_tradeup`; the launcher previews from the same
   * items_game.txt the host rolls against.
   */
  'tradeup/eligible': { params: { mode: TradeUpMode }; result: TradeUpEligible };
  'tradeup/preview': { params: { itemIds: number[] }; result: TradeUpPreview };
  'tradeup/run': { params: { itemIds: number[] }; result: { item: QuickOpenItem; message: string } };
  /**
   * The auto trade-up: a plan (`dryRun`), a start (answers at once with
   * `started`; `tradeup.progress` / `tradeup.finished` follow), or `status`.
   */
  'tradeup/auto': {
    params: {
      mode?: TradeUpMode;
      rarity?: number;
      statTrak?: 'no' | 'yes' | 'both';
      grouping?: TradeUpGrouping;
      /** Also use equipped skins, premium patterns and good floats (default false). */
      includeKept?: boolean;
      /** "Only items under": an amount in `currency` (the display currency). */
      max?: number;
      currency?: string;
      dryRun?: boolean;
      status?: boolean;
    };
    result: TradeUpAutoResult;
  };
  /**
   * Quick open (5 Oct 2026): opens every container the signed-in player holds,
   * from the launcher, one `mint_unbox` per container. `scope` is 'all'
   * (every case, capsule, souvenir and collection package) or 'cases'
   * (weapon cases only -- the ones that need a key). `dryRun` answers with
   * the plan and opens nothing. Every player, every build (admin only until
   * 10 Oct 2026); refused while the game runs.
   *
   * A real run is STARTED here, not finished here: the answer comes back at
   * once with the plan and `started: true`, the containers are opened on the
   * launcher's own thread (a native call gets 15 s; two hundred cases take
   * minutes), progress arrives on `inventory.quick-open.progress`, and the haul on
   * `inventory.quick-open.finished`. `status: true` reads back whether a run is
   * going and the last finished run's result, for a page opened mid-run.
   */
  'inventory/quick-open': {
    params: { scope?: QuickOpenScope; dryRun?: boolean; status?: boolean; insta?: QuickOpenInstaRules };
    result: QuickOpenResult;
  };
























  // -- 5v5 team mode ------------------------------------------------------
  //
  // Every "team/" command is a pass-through to the host's /v1/team route and
  // carries the host's own JSON back, plus `available`. The host is the ONLY
  // source of the release gate: a launcher never decides from a constant
  // whether team mode exists, it asks team/features and draws nothing when
  // the answer is no. A gated host answers the other commands with a
  // rejection ("Team mode is not available."), never with data.

  /**
   * The gate check. `teamMode` false means draw nothing: not the sidebar rows,
   * not the queue button, not the profile links. The extra fields arrive for
   * admins only.
   */
  'team/features': { params: void; result: TeamFeatures };
  /** The team seasons a player may see, and which one is running. */
  'team/seasons': { params: void; result: TeamSeasonsView };

  /** Everything the Team page needs about the signed-in player. Re-read on team.update. */
  'team/home': { params: void; result: TeamHome };
  /** One team, as the signed-in player sees it (roster, and the buttons the viewer gets). */
  'team/get': { params: { teamId: string }; result: TeamView };
  /** Teams by name/tag substring (blank = the newest hundred). */
  'team/list': { params: { q?: string; includeDisbanded?: boolean }; result: TeamListView };
  /** The team a player is on, for profiles. Blank steamId = the signed-in player. */
  'team/of': { params: { steamId?: string }; result: TeamOfView };
  /** Creates a team; the host charges the fee and seats the owner in one transaction. */
  'team/create': {
    params: { name: string; tag: string };
    result: { team: TeamSummary; balanceCents: number; message: string };
  };
  /** Owner only. Charged and rate-limited by the host. */
  'team/rename': { params: { name?: string; tag?: string }; result: { balanceCents: number; message: string } };
  /** Owner only. `image` is the raw upload, base64 (a data: URL is fine). PNG/JPG; the host decodes it. */
  'team/logo-set': { params: { image: string }; result: { logo256: string; message: string } };
  'team/logo-clear': { params: void; result: { message: string } };
  /** Owner only; `confirm` must be the team's name. */
  'team/disband': { params: { confirm: string }; result: { message: string } };
  'team/transfer': { params: { steamId: string }; result: { message: string } };
  'team/role': { params: { steamId: string; role: 'manager' | 'member' }; result: { message: string } };
  'team/kick': { params: { steamId: string }; result: { message: string } };
  'team/leave': { params: void; result: { cooldownUntil: number; message: string } };
  /** The longest-serving manager takes over an inactive owner's team. */
  'team/claim': { params: void; result: { message: string } };
  'team/request-create': { params: { teamId: string }; result: { requestId: string; message: string } };
  'team/request-cancel': { params: { requestId: string }; result: { message: string } };
  'team/request-resolve': { params: { requestId: string; accept: boolean }; result: { message: string } };
  'team/invite-create': { params: { steamId: string }; result: { inviteId: string; message: string } };
  'team/invite-cancel': { params: { inviteId: string }; result: { message: string } };
  'team/invite-resolve': {
    params: { inviteId: string; accept: boolean };
    result: { teamId?: string; message: string };
  };
  /** The "Looking for a team" tickbox and its note. */
  'team/lft-set': { params: { enabled: boolean; note: string }; result: { enabled: boolean; note: string; message: string } };
  'team/lft-list': { params: void; result: LftListView };
  /** Name search for the invite box; marks who is already on a team. */
  'team/player-search': { params: { q: string }; result: PlayerSearchResult };

  // -- step 3: matches, leaderboard, stats, availability, challenges --------
  /** The team leaderboard for a season (blank = the running one, else the latest). */
  'team/leaderboard': { params: { seasonId?: string }; result: TeamLeaderboard };
  /** Both prize tables, for the Leaderboard's and the Major's Rewards tabs (8 Oct 2026). */
  'team/rewards': { params: void; result: TeamRewards };
  /** The Major (10 Nov 2026): the newest one, or a season's. */
  'team/major-state': { params: { seasonId?: string } | void; result: MajorState };
  /** The captain's ticked hours for the Major (unix seconds; end not included). */
  'team/major-times-set': { params: { ranges: MajorRange[] }; result: { hours: number; message: string } };

  // ---- the auction house (10 Oct 2026) -------------------------------------
  /** The rules, the wallet, the pool. Optional: an older host has no auction route. */
  'auction/features': { params: void; result: AuctionFeatures };
  /** The Weekly Cup (25 Oct 2026): this week's cup as this player sees it. */
  'cup/state': { params: void; result: CupState };
  /** Signs up this player, or (for a party leader) the whole party. */
  'cup/signup': { params: void; result: { message: string } };
  /** Out of the cup (a leader takes the whole party out). Before the teams are made only. */
  'cup/leave': { params: void; result: { message: string } };
  /** Check-in, 17:30 to 17:55 UK time on the day. */
  'cup/checkin': { params: void; result: { message: string } };
  /** The Wednesday 2v2 cup (24 Dec 2026): the same four on the host's /v1/cup2/. */
  'cup2/state': { params: void; result: CupState };
  'cup2/signup': { params: void; result: { message: string } };
  'cup2/leave': { params: void; result: { message: string } };
  'cup2/checkin': { params: void; result: { message: string } };
  /** Honour duels (2 Nov 2026): this player's challenges, duel and record. */
  'duel/state': { params: void; result: DuelState };
  /** Challenges a player. `map` may be "random". */
  'duel/challenge': {
    params: { target: string; map: string; weapon: string; stopSearch?: boolean };
    result: DuelAsk & { duelId?: string };
  };
  'duel/accept': { params: { duelId: string; stopSearch?: boolean }; result: DuelAsk };
  'duel/decline': { params: { duelId: string }; result: Record<string, never> };
  /** Calls a duel off before it has started (either player). */
  'duel/cancel': { params: { duelId: string }; result: Record<string, never> };
  /** Anyone's record and last ten duels, for a profile. */
  'duel/record': { params: { steamId: string }; result: DuelRecord };
  /** Joins this player's duel server (the address comes from the host, never the page). */
  'duel/join': { params: void; result: { message: string } };
  'auction/list': {
    params: { status?: 'open' | 'closed'; q?: string; sort?: 'ending' | 'price' | 'priceDesc' | 'newest' | 'recent'; page?: number; pageSize?: number; rarity?: number; itemType?: number };
    result: AuctionPage;
  };
  'auction/get': { params: { auctionId: string }; result: AuctionDetail };
  'auction/mine': { params: void; result: AuctionMine };
  /**
   * The outbid ids alone (22 Oct 2026), for the sidebar badge every launcher
   * keeps. An older host answers "Unknown auction action."; the badge then
   * reads auction/mine as before.
   */
  'auction/outbid': { params: void; result: { outbidAuctionIds: string[] } };
  /**
   * 6 Dec 2026: the player's rating given back (lost to a player later banned
   * for cheating) or taken back (won in a party with them) this season, from
   * the last 30 days, newest first. `undone` = staff lifted that ban, so the
   * change was reversed. An older host answers with an empty list.
   */
  'rating/notices': { params: void; result: { notices: RatingNotice[] } };
  /**
   * Lists one of the signed-in player's items. `itemId` is the LOCAL id the
   * grid holds (the launcher resolves the host id); `startCents` is US cents
   * (parseMoney); `durationMinutes` one of the host's offered lengths. Refused
   * while the game runs. The item leaves the local inventory on success.
   */
  'auction/create': {
    params: { itemId?: number; dbItemId?: number; startCents: number; durationMinutes: number; buyNowCents?: number };
    result: { available: boolean; auction: Auction; dbItemId: number; message: string; money: MoneyFormat };
  };
  /** Debits the wallet at once; a raise by the current high bidder charges only the difference. */
  'auction/bid': {
    params: { auctionId: string; amountCents: number };
    result: { available: boolean; auction: Auction; walletCents: number; extended: boolean; message: string; money: MoneyFormat };
  };
  /**
   * Buy Now (4 Nov 2026): ends the auction at its Buy Now price and settles
   * it at once. `expectedCents` is the price the player was shown.
   */
  'auction/buynow': {
    params: { auctionId: string; expectedCents: number };
    result: { available: boolean; auction: Auction; walletCents: number; settled: boolean; message: string; money: MoneyFormat };
  };
  /** The bonus bar on the Play page (4 Nov 2026). */
  'bonus/status': { params: void; result: BonusStatus };
  /** The seller withdraws a listing nobody has bid on. */
  'auction/cancel': { params: { auctionId: string }; result: { available: boolean; message: string } };

  // ---- quick sell (10 Oct 2026) -------------------------------------------
  /** Prices a selection of skins for a quick sell. Changes nothing. Ids are host ids, or local ids the launcher resolves. */
  'quicksell/quote': { params: { dbItemIds?: number[]; itemIds?: number[] }; result: QuickSellQuote };
  /**
   * Sells them for wallet money. `expectedCents` is the total the player was
   * shown; the host refuses if the offer has dropped below it. Refused while
   * the game runs. The items leave the local inventory on success.
   */
  'quicksell/sell': {
    params: { dbItemIds?: number[]; itemIds?: number[]; expectedCents: number };
    result: QuickSellResult;
  };
  /** Everything the stats tab draws for one team in one season. */
  'team/stats': { params: { teamId: string; seasonId?: string }; result: TeamStats };
  /** Paginated match history, newest first; seasonId blank = every season. */
  'team/matches': {
    params: { teamId: string; seasonId?: string; page?: number; pageSize?: number };
    result: TeamMatchesPage;
  };
  /** 24 Dec 2026: the new league's matches of a team, each with its points or why it did not count. */
  'team/league-matches': { params: { teamId: string; seasonId?: string }; result: LeagueMatchesPage };
  /** One match in full: result, both teams' standing in that season, every player's line and Elo change. */
  'team/match': { params: { matchId: string }; result: TeamMatchDetail };
  'team/availability-get': { params: { teamId: string }; result: { teamId: string; availability: TeamAvailabilityBlock[] } };
  /** Owner/manager only; blocks are UTC minutes-of-day and get merged per day. */
  'team/availability-set': { params: { blocks: TeamAvailabilityBlock[] }; result: { blocks: number; message: string } };
  /** A direct scored BO1: manager challenges another team; when accepted, both queue as teams and pair at once. */
  'team/challenge-create': { params: { teamId: string }; result: { challengeId: string; message: string } };
  'team/challenge-respond': { params: { challengeId: string; accept: boolean }; result: { message: string } };
  /** 25 Oct 2026: a scored league match with another team at a set date and time (unix seconds). */
  'team/challenge-schedule': {
    params: { teamId: string; scheduledAt: number; note?: string };
    result: { challengeId: string; message: string };
  };
  /** Accept, decline, withdraw, answer with another time (propose + scheduledAt), or call off an agreed one. */
  'team/challenge-schedule-respond': {
    params: { challengeId: string; answer: 'accept' | 'decline' | 'withdraw' | 'propose' | 'call_off'; scheduledAt?: number };
    result: { message: string };
  };
  /** Every agreed league match still to come, soonest first (the Leaderboard page). */
  'team/challenges-upcoming': { params: void; result: { available?: boolean; matches: TeamScheduledMatch[]; now: number } };


  /** Starts a native window move, or maximises on a title-bar double-click. */
  'window/drag': { params: void; result: null };
  /** Starts a native edge or corner resize (the page covers the whole window). */
  'window/resize': { params: { edge: ResizeEdge }; result: null };
  'window/minimize': { params: void; result: null };
  /** Returns the new maximised state. */
  'window/toggle-maximize': { params: void; result: boolean };
  'window/state': { params: void; result: { maximized: boolean } };
  'window/close': { params: void; result: null };
  'window/quit': { params: void; result: null };
}
