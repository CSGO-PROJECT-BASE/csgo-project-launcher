import type { CommandName, HostInfo } from './types';

/**
 * Every command this interface expects EVERY launcher build to answer.
 *
 * Derived from the BridgeCommands map by listing it once here, because a type
 * is erased at runtime and this check has to happen at runtime. Adding a
 * command means adding it in three places -- the C++ table, BridgeCommands, and
 * here (or in OPTIONAL_COMMANDS below) -- and the third is what makes a
 * launcher that is missing it SAY so.
 *
 * `contract.assert.ts` proves the two lists together stay exhaustive: a
 * command added to BridgeCommands and forgotten in both is a compile error.
 */
export const EXPECTED_COMMANDS = [
  'ui/ready',
  'host/status',
  'client/status',
  'player/summary',
  'presence/set',
  'elo/profile',
  'elo/leaderboard',
  'elo/season-stats',
  'elo/ratings',
  'missions/list',
  'missions/claim',
  'shop/catalog',
  'shop/purchase',
  'shop/name-change',
  'season-rewards/table',
  'friends/list',
  'friends/search',
  'friends/add',
  'friends/accept',
  'friends/remove',
  'mm/state',
  'mm/search',
  'mm/cancel',
  'mm/confirm',
  'mm/accept',
  'mm/decline',
  'mm/ban',
  'mm/chat',
  'mm/connect',
  'party/state',
  'party/create',
  'party/leave',
  'party/invite',
  'party/kick',
  'party/accept',
  'party/decline',
  'matches/recent',
  'matches/detail',
  'matches/share-link',
  'news/list',
  'inventory/list',
  'inventory/game-limit',
  'inventory/limit-quote',
  'inventory/limit-sell',
  'inventory/currencies',
  'inventory/lock',
  'inventory/equip',
  'inventory/reconnect',
  'inventory/delete',
  'inventory/clear',
  'inventory/clear-under',
  'inventory/stored',
  'inventory/float-ranks',
  'items/images',
  'items/preview',
  'items/preview-loadout',
  'items/history',
  'trade/list',
  'trade/partner',
  'trade/mine',
  'trade/create',
  'trade/accept',
  'trade/decline',
  'trade/block',
  'trade/unblock',
  'trade/blocks',
  'trade/settings',
  'trade/settings-set',
  'trade/definition-search',
  'trade/wants',
  'trade/want-add',
  'trade/want-remove',
  'trade/want-matches',
  'trade/no-offers',
  'trade/no-offers-set',
  'game/launch',
  'game/state',
  'window/drag',
  'window/resize',
  'window/minimize',
  'window/toggle-maximize',
  'window/state',
  'profile/view',
  'profile/bio-set',
  'profile/coach-role-set',
  'profile/coach',
  'profile/coaching',
  'profile/year-card',
  'profile/year-card-save',
  'profile/name-set',
  'profile/showcase-set',
  'profile/report',
  'players/avatars',
  'diag/startup',
  'diag/bridge-metrics',
  'auth/state',
  'auth/sign-in',
  'auth/sign-out',
  'auth/identity-ticket',
  // 22 Dec 2026: Sign in through Steam on the lock screen.
  'auth/steam-proof',
  // 22 Dec 2026: getting an invitation code on the sign-up screen.
  'auth/invite-state',
  'auth/clipboard-code',
  'auth/signup-step',
  // 27 Dec 2026: join in the launcher, no code.
  'auth/join-state',
  'auth/join-apply',
  'auth/join-answer',
  // 27 Dec 2026: important staff messages pop-up.
  'messages/important',
  'auth/pending-invite',
  // 22 Dec 2026: accepting the terms.
  'auth/legal-state',
  'auth/legal-accept',
  'auth/fps-set',
  'messages/unread',
  'settings/get',
  'settings/preview-args',
  'settings/save-path',
  'settings/browse-path',
  'settings/save-args',
  'settings/locale',
  'settings/sound',
  'settings/sound-test',
  'settings/steam-bridge',
  'settings/item-floats',
  'settings/buy-grid',
  'settings/lock-cursor',
  'settings/watermark',
  'settings/watermark-always',
  'settings/record-matches',
  'settings/smooth-players',
  'settings/close-to-tray',
  'settings/fast-join',
  'settings/idle-nudge',
  'sound/play',
  'sound/stop',
  'sound/play-game',
  'window/close',
  'window/quit',
  'shell/open-external',
  'update/check',
  'update/run',
  'discord/status',
  'discord/connect',
  'discord/unlink',
  // The 5v5 team mode. Expected in every build: the gate is decided by the
  // HOST's answer to team/features, not by whether the command exists.
  'mm/search-team',
  'mm/search-wingman',
  'mm/fill-alert',
  'mm/idle-nudge',
  'mm/search-nudge',
  'mm/search-wingman-nudge',
  'mm/ping',
  'community/fair-play',
  'referral/view',
  'referral/set',
  'lfg/list',
  'lfg/post',
  'lfg/remove',
  'player/commend',
  'team/features',
  'team/seasons',
  'team/home',
  'team/get',
  'team/list',
  'team/of',
  'team/create',
  'team/rename',
  'team/logo-set',
  'team/logo-clear',
  'team/disband',
  'team/transfer',
  'team/role',
  'team/kick',
  'team/leave',
  'team/claim',
  'team/request-create',
  'team/request-cancel',
  'team/request-resolve',
  'team/invite-create',
  'team/invite-cancel',
  'team/invite-resolve',
  'team/lft-set',
  'team/lft-list',
  'team/player-search',
  'team/leaderboard',
  'team/stats',
  'team/matches',
  'team/league-matches',
  'team/match',
  'team/availability-get',
  'team/availability-set',
  'team/challenge-create',
  'team/challenge-respond',
  'team/challenge-schedule',
  'team/challenge-schedule-respond',
  'team/challenges-upcoming',
  'team/rewards',
  'team/major-state',
  'team/major-times-set',
] as const satisfies readonly CommandName[];

/**
 * Commands only SOME builds answer, and whose absence therefore proves
 * nothing about the launcher's age.
 *
 * The admin panel is compiled out of player builds entirely (CS_ADMIN_BUILD),
 * so a player launcher answers none of these -- and reporting that as "your
 * launcher is out of date" would be a lie shown to every player. They are
 * listed rather than merely omitted so the exhaustiveness check below still
 * accounts for every command in the map: a new one is a compile error unless
 * somebody decides, explicitly, which of the two lists it belongs in.
 *
 * The Admin page does not consult this list. It asks admin/permissions, and a
 * player build simply has no Admin section in its sidebar.
 */
export const OPTIONAL_COMMANDS = [
  // 22 Dec 2026: the game problem window (crash file, crash ticket, damaged
  // files, a game already open). An older launcher never shows it.
  'game/problem',
  'game/problem-dismiss',
  'game/front',
  'game/close',
  'game/check-files',
  'game/installer-repair',
  'crash/show-file',
  'crash/ticket',
  'crash/ticket-state',
  // 19 Dec 2026: the Skin Database page. Without them the page says the list
  // could not be reached.
  'skindb/list',
  'skindb/choices',
  // 6 Dec 2026: charms and sticker slabs on guns. An older launcher has no
  // charms; the studio hides its charm panel.
  'inventory/charms',
  'inventory/charm',
  // 8 Dec 2026: a CS2 charm's price in a pattern. An older launcher has none;
  // the studio then sells no CS2 charm (the host would ignore the pattern).
  'inventory/charm-price',
  // 11 Dec 2026: the charm mark on item cards. An older launcher has none;
  // cards then simply wear no mark.
  'inventory/charm-marks',
  // 6 Dec 2026: rating changes from cheater bans, for the bell. An older
  // launcher simply shows none.
  'rating/notices',
  // 22 Oct 2026: the outbid badge's own read. An older launcher has only
  // auction/mine, which the badge falls back to.
  'auction/outbid',
  // 22 Oct 2026: the server list on the Play page. An older launcher
  // shows no Servers tab.
  'servers/list',
  'servers/join',
  // 22 Oct 2026: what a case can drop, on hover in the shop. Without it the
  // shop simply shows no hover card.
  'shop/contents',
  // 28 Sep 2026: the after-match screen's drops and the Home page's big
  // drops feed. A launcher built before them simply shows neither.
  'matches/my-drops',
  'home/big-drops',
  'maps/pool',
  // 4 Oct 2026: match analysis. Optional so an interface served to an older
  // launcher simply shows no analysis instead of refusing to start.
  'matches/analysis',
  'profile/analysis',
  'matches/replay',
  'profile/perks',
  // 30 Nov 2026: three loadouts to switch between. Without them the Loadout
  // page shows the one loadout as before.
  'loadout/sets',
  'loadout/switch',
  'loadout/rename',
  // 19 Nov 2026: the Misc, Socials page and the profile's linked accounts.
  'socials/get',
  'socials/set',
  // 19 Nov 2026: uploading clips to YouTube and TikTok.
  'uploads/accounts',
  'uploads/connect',
  'uploads/disconnect',
  'uploads/start',
  'uploads/status',
  // 2 Nov 2026: level, XP and Prestige, and Case Watch history, on the profile.
  'profile/progress',
  'profile/watch',
  // 5 Oct 2026: name colours for members and staff. Without it names stay plain.
  'players/flair',
  'clips/find',
  'clips/make',
  'clips/status',
  'clips/existing',
  'clips/open',
  // 7 Oct 2026: the Clips page, and Donator perks in the admin launcher.
  'clips/list',
  'clips/player',
  'clips/open-file',
  'clips/delete',
  // 10 Nov 2026: the Demos page in the Misc menu.
  'demos/list',
  'demos/watch',
  'demos/show',
  'demos/delete',
  // 28 Nov 2026: the Montage page in the Misc menu.
  'montage/access',
  'montage/read',
  'montage/film',
  'montage/film-list',
  'montage/previews',
  'montage/watch-preview',
  'montage/camera-start',
  'montage/camera-status',
  'montage/status',
  'montage/list',
  'montage/show',
  'montage/delete',
  'montage/open-with',
  'montage/movie-again',
  'montage/movie-clear',
  'montage/pick-music',
  'montage/server-recordings',
  'montage/get-recording',
  'montage/get-recording-status',
  // 29 Nov 2026: the Warm-up page in the Play menu.
  'warmup/read',
  'warmup/save',
  'warmup/moves',
  'warmup/move_delete',
  'warmup/move_refused_clear',
  'warmup/move_rename',
  'warmup/move_import',
  'warmup/status',
  'warmup/start',
  'stats/screen',
  // 5 Oct 2026: the "open every case" button (every player since 10 Oct 2026).
  'inventory/quick-open',
  // 8 Oct 2026: trade-up contracts from the launcher.
  'tradeup/eligible',
  'tradeup/preview',
  'tradeup/run',
  'tradeup/auto',
  // 10 Oct 2026: the auction house.
  'auction/features',
  'cup/state',
  'cup/signup',
  'cup/leave',
  'cup/checkin',
  // 24 Dec 2026: the Wednesday 2v2 cup.
  'cup2/state',
  'cup2/signup',
  'cup2/leave',
  'cup2/checkin',
  // 2 Nov 2026: honour duels.
  'duel/state',
  'duel/challenge',
  'duel/accept',
  'duel/decline',
  'duel/cancel',
  'duel/record',
  'duel/join',
  'auction/list',
  'auction/get',
  'auction/mine',
  'auction/create',
  'auction/bid',
  'auction/buynow',
  // 4 Nov 2026: the Play page's bonus bar.
  'bonus/status',
  'auction/cancel',
  // 10 Oct 2026: quick sell.
  'quicksell/quote',
  'quicksell/sell',
  // 9 Oct 2026: storage units from the launcher.
  'inventory/store',
  'inventory/retrieve',
  'inventory/clear-by',
  'inventory/lock-many',
  // 21 Oct 2026: the sticker studio's Make craft.
  'inventory/craft',
  // 6 Nov 2026: the sticker studio's shop.
  'studio/sticker-search',
  // 6 Nov 2026: the Season Pass page.
  'pass/state',
  'pass/claim',
  // 22 Oct 2026: the sticker studio's exact sticker models. An older
  // launcher has none: the studio shows its own projection, as before.
  'items/sticker-model',
] as const satisfies readonly CommandName[];

/**
 * Commands this interface needs that the running launcher does not have.
 *
 * Empty is the normal answer. Anything else means the launcher was not rebuilt
 * after the interface was, and the pages that use those commands will fail one
 * click at a time until it is.
 */
export function missingCommands(info: HostInfo | null): string[] {
  // An older launcher does not send the list at all, which is itself the
  // answer -- but there is nothing to name, so it reports as unknown rather
  // than as "every command is missing".
  if (!info || !Array.isArray(info.commands) || info.commands.length === 0) {
    return [];
  }
  const available = new Set(info.commands);
  return EXPECTED_COMMANDS.filter((command) => !available.has(command));
}

/**
 * The launcher's release version, or null if this build does not report one.
 *
 * A launcher older than the field simply omits it, which TypeScript cannot see
 * -- `info.version` is typed `string` and is `undefined` at runtime. Every read
 * goes through here so that one runtime hole is patched in one place, and so
 * callers get an explicit null to render rather than the string "undefined".
 */
export function launcherVersion(info: HostInfo | null): string | null {
  const raw: unknown = info?.version;
  if (typeof raw !== 'string') return null;
  const trimmed = raw.trim();
  return trimmed === '' ? null : trimmed;
}

/** True when the launcher is too old to even report its command set. */
export function contractUnknown(info: HostInfo | null): boolean {
  return info !== null && (!Array.isArray(info.commands) || info.commands.length === 0);
}
