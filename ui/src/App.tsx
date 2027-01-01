import { Suspense, useCallback, useEffect, useMemo, useState } from 'react';
// Every stylesheet, first and in its old order -- see styles/allStyles.ts.
import './styles/allStyles';
import { MatchAcceptGate } from './components/MatchAcceptGate';
import { ImportantMessagePopup } from './components/ImportantMessagePopup';
import { IdleNudgeCard } from './components/IdleNudgePopup';
import { GameProblemDialog } from './components/GameProblemDialog';
import { InventoryLimitWarning } from './components/TooManyItemsDialog';
import { DuelDock } from './components/HonourDuels';
import { MatchAnalysis } from './components/MatchDetail';
import { FirstRunGuide } from './components/FirstRunGuide';
import { AfterMatch } from './components/AfterMatch';
import { AppShell } from './components/AppShell';
import { Background } from './components/Background';
import { DiscordGate } from './components/DiscordGate';
import { LegalGate } from './components/LegalGate';
import type { LegalState } from './components/LegalGate';
import { answerStillCounts } from './components/legalChoices';
import { NewsPanel } from './components/NewsPanel';
import { AvatarContext } from './components/Avatar';
import { ErrorBoundary } from './components/ErrorBoundary';
import { NextSteps } from './components/NextSteps';
import { PartyCard } from './components/PartyCard';
import { StaleLauncherBanner } from './components/StaleLauncherBanner';
import { PendingFriendCode } from './components/PendingFriendCode';
import { UpdateGate } from './components/UpdateGate';
import type { PageId } from './components/Sidebar';
// Diagnostics is not fetched on demand: the host window's script shares it,
// so it is already in the start-up file both pages load.
import { Diagnostics } from './pages/Diagnostics';
import { Home } from './pages/Home';
import { Placeholder } from './pages/Placeholder';
import { SignIn } from './pages/SignIn';
import { lazyPage, preloadWhenIdle } from './lazyPage';
import { ProfileNavContext } from './pages/profileNav';
import { TradeNavContext } from './pages/tradeNav';
import { ItemSearchNavContext } from './pages/itemSearchNav';
import { TeamNavContext } from './pages/teamNav';
import { bridge } from './bridge/bridge';
import { pageBootMs } from './pageTiming';
import {
  useAuth, useBridgeStatus, useTeamFeatures,
} from './bridge/useBridge';
import { useAvatars } from './avatars';
import { I18nProvider } from './i18n/i18n';
import type { MessageKey } from './i18n/catalog';
import { RankContext, useRankSource } from './ranks';
import { useNotifications } from './notifications';
import { useDiscord } from './discord';

// Every page except Home (the first screen) is its own script file, fetched
// when first needed -- and, in practice, quietly in the background right
// after the first screen is up (see the preload effect in App), so a click
// still draws the page at once. The first screen no longer waits for the
// script of the shop, the trade centre, the admin pages and the rest.
const PlayerInventory = lazyPage(() => import('./pages/PlayerInventory').then((module) => module.PlayerInventory));
const Friends = lazyPage(() => import('./pages/Friends').then((module) => module.Friends));
const Stats = lazyPage(() => import('./pages/Stats').then((module) => module.Stats));
const Clips = lazyPage(() => import('./pages/Clips').then((module) => module.Clips));
const Demos = lazyPage(() => import('./pages/Demos').then((module) => module.Demos));
const Montage = lazyPage(() => import('./pages/Montage').then((module) => module.Montage));
const Warmup = lazyPage(() => import('./pages/Warmup').then((module) => module.Warmup));
const Socials = lazyPage(() => import('./pages/Socials').then((module) => module.Socials));
const Inventory = lazyPage(() => import('./pages/Inventory').then((module) => module.Inventory));
const Loadout = lazyPage(() => import('./pages/Loadout').then((module) => module.Loadout));
const StickerStudioPage = lazyPage(() =>
  import('./pages/StickerStudioPage').then((module) => module.StickerStudioPage),
);
const Missions = lazyPage(() => import('./pages/Missions').then((module) => module.Missions));
const SeasonPass = lazyPage(() => import('./pages/SeasonPass').then((module) => module.SeasonPass));
const Play = lazyPage(() => import('./pages/Play').then((module) => module.Play));
const Profile = lazyPage(() => import('./pages/Profile').then((module) => module.Profile));
const Settings = lazyPage(() => import('./pages/Settings').then((module) => module.Settings));
const Shop = lazyPage(() => import('./pages/Shop').then((module) => module.Shop));
const Trades = lazyPage(() => import('./pages/Trades').then((module) => module.Trades));
const Team = lazyPage(() => import('./pages/Team').then((module) => module.Team));
const Players = lazyPage(() => import('./pages/Players').then((module) => module.Players));
const Leaderboard = lazyPage(() => import('./pages/Leaderboard').then((module) => module.Leaderboard));
const Major = lazyPage(() => import('./pages/Major').then((module) => module.Major));
const Auctions = lazyPage(() => import('./pages/Auctions').then((module) => module.Auctions));
const SkinDatabase = lazyPage(() => import('./pages/SkinDatabase').then((module) => module.SkinDatabase));

/**
 * The order pages are fetched in the background: where players go most, and
 * Play first, because a match found from any page leads there.
 */
const PLAYER_PAGES = [
  // The analysis under a scoreboard is second: the after-match screen can
  // open on any page and shows it.
  Play, MatchAnalysis, Inventory, Loadout, StickerStudioPage, Friends, Stats, Shop, Profile, Missions, SeasonPass, Trades,
  Settings, PlayerInventory, Team, Players, Leaderboard, Major,
] as const;

// Catalog keys, not words: the header strip is translated where it is drawn
// (Header.tsx), inside the language provider.
const PAGE_TITLES: Record<PageId, { section: MessageKey; leaf?: MessageKey }> = {
  home: { section: 'nav.section.home' },
  // No leaf: the page has four tabs (Lobby, Map veto, Rankings, Rewards) and
  // the header said LOBBY on all of them (8 Oct 2026).
  play: { section: 'nav.section.play' },
  // 29 Nov 2026: warm-up routines sit under PLAY in the sidebar.
  warmup: { section: 'nav.section.play', leaf: 'nav.warmup' },
  friends: { section: 'nav.section.social', leaf: 'nav.friends' },
  stats: { section: 'nav.section.stats' },
  // Clips and Demos sit under MISC in the sidebar (10 Nov 2026).
  clips: { section: 'nav.section.misc', leaf: 'nav.clips' },
  demos: { section: 'nav.section.misc', leaf: 'nav.demos' },
  montage: { section: 'nav.section.misc', leaf: 'nav.montage' },
  socials: { section: 'nav.section.misc', leaf: 'nav.socials' },
  // Inventory, Shop and Trades sit under SKINS in the sidebar (8 Oct 2026).
  trades: { section: 'nav.section.skins', leaf: 'nav.trades' },
  auctions: { section: 'nav.section.skins', leaf: 'nav.auctions' },
  'skin-database': { section: 'nav.section.skins', leaf: 'nav.skinDatabase' },
  inventory: { section: 'nav.section.skins', leaf: 'nav.inventory' },
  loadout: { section: 'nav.section.skins', leaf: 'nav.loadout' },
  studio: { section: 'nav.section.skins', leaf: 'studio.open' },
  missions: { section: 'nav.section.missions' },
  pass: { section: 'nav.section.missions', leaf: 'nav.pass' },
  profile: { section: 'nav.section.profile' },
  'player-inventory': { section: 'nav.section.profile', leaf: 'nav.inventory' },
  settings: { section: 'nav.section.settings' },
  shop: { section: 'nav.section.skins', leaf: 'nav.shop' },
  // The 5v5 team mode. Reachable only while the host's gate check says yes;
  // see useTeamFeatures below.
  team: { section: 'nav.section.team' },
  players: { section: 'nav.section.team', leaf: 'nav.players' },
  leaderboard: { section: 'nav.section.team', leaf: 'nav.leaderboard' },
  major: { section: 'nav.section.team', leaf: 'nav.major' },
  diagnostics: { section: 'nav.section.diagnostics' },
};

export function App() {
  const [page, setPage] = useState<PageId>('home');
  const status = useBridgeStatus();
  /**
   * Whether the update check has passed.
   *
   * Starts false and only ever becomes true, so the gate cannot be re-entered
   * once cleared -- a manifest check that flapped would otherwise throw a
   * signed-in player back to a loading screen.
   *
   * The gate is enforced by RETURNING it instead of the sign-in screen, not by
   * drawing it on top: an overlay is a thing somebody finds a way past, and
   * not rendering the screen is not. See UpdateGate.tsx.
   */
  const [updatePassed, setUpdatePassed] = useState(false);
  const passUpdate = useCallback(() => setUpdatePassed(true), []);
  // The 5v5 team mode's release gate, as the HOST answers it for this
  // account. Read at shell level because the sidebar group and three pages
  // hang off it. A page navigated to while the answer is "no" (a stale
  // click, a flipped key) falls through to the placeholder below rather
  // than rendering a team page the sidebar no longer offers.
  const { teamMode } = useTeamFeatures(status);
  const { auth, error: authError, refresh: refreshAuth } = useAuth(status);
  // One avatar cache for the whole app -- see AvatarContext.
  const avatarSource = useAvatars();
  // ...and one rank cache, for the same reason and with the same shape. Both
  // are per-app rather than per-list because the same player appears in the
  // party rail, the friends list and a trade at the same time.
  const rankSource = useRankSource();
  // Notifications are shell state for the same reason the party card is: the
  // unread count and the three source reads must survive navigation. Created
  // here, above the page switch, and handed to the header. See
  // notifications.ts.
  const notifications = useNotifications(status, teamMode);
  // Read at shell level so the forced-link gate below and the Settings panel
  // are looking at the same answer rather than asking twice.
  const { discord, refresh: refreshDiscord } = useDiscord(status, { retryUntilKnown: true });

  // THE MOMENT AFTER SIGN-IN. The launcher used to open straight into the
  // shell and only then find out the account had no Discord link, so a player
  // saw the Play screen for a moment before the forced link replaced it. Now,
  // right after sign-in (or on opening an already signed-in launcher), a short
  // "Checking your Discord link" screen shows until the launcher has asked
  // about THIS account. It never waits more than 8 seconds: if the bot is slow
  // or down the player is let in, and the retry in useDiscord shows the gate
  // as soon as the bot answers "not linked".
  const signedIn = status === 'ready' && auth?.signedIn === true;
  const [discordWaitOver, setDiscordWaitOver] = useState(false);
  useEffect(() => {
    setDiscordWaitOver(false);
    if (!signedIn) return;
    let live = true;
    const finish = () => {
      if (live) setDiscordWaitOver(true);
    };
    void refreshDiscord().then(finish);
    const timer = window.setTimeout(finish, 8000);
    return () => {
      live = false;
      window.clearTimeout(timer);
    };
  }, [signedIn, refreshDiscord]);
  const checkingDiscord =
    signedIn && !discordWaitOver && (discord === null || !discord.known);
  // 22 Dec 2026: accepting the terms (LegalGate.tsx), asked right after
  // sign-in, before anything else opens, so never in a match or a queue. A
  // host that cannot answer lets the player carry on (asked again next start);
  // at most 8 seconds are waited for it, like the Discord check.
  const [legal, setLegal] = useState<LegalState | null>(null);
  const [legalAsked, setLegalAsked] = useState(false);
  useEffect(() => {
    setLegal(null);
    setLegalAsked(false);
    if (!signedIn) return;
    let live = true;
    // Review round 2 (23 Dec 2026): once the player has been let in, a late
    // answer is ignored until the next start, so the screen can never cover a
    // queue, a lobby or the Accept button.
    let letIn = false;
    const finish = () => {
      letIn = true;
      if (live) setLegalAsked(true);
    };
    bridge
      .invoke('auth/legal-state')
      .then((answer) => {
        if (live && answerStillCounts(letIn)) setLegal(answer);
      })
      .catch(() => undefined)
      .finally(finish);
    const timer = window.setTimeout(finish, 8000);
    return () => {
      live = false;
      window.clearTimeout(timer);
    };
  }, [signedIn]);
  const checkingLegal = signedIn && !legalAsked;
  const legalNeeded = signedIn && legal !== null && legal.needed;

  // 22 Dec 2026: verified on our website instead of Discord (blocked in
  // Russia). The host says so (discord.optional); they see "Link Discord
  // later if you can" once, and after that are never stopped for it.
  const laterKey = `cs.discordLater.${auth?.steamId ?? ''}`;
  const [discordLater, setDiscordLater] = useState(false);
  useEffect(() => {
    try {
      setDiscordLater(window.localStorage.getItem(laterKey) === '1');
    } catch {
      setDiscordLater(false);
    }
  }, [laterKey]);
  const chooseDiscordLater = useCallback(() => {
    try {
      window.localStorage.setItem(laterKey, '1');
    } catch {
      // Not kept: they see the card again next start, which is harmless.
    }
    setDiscordLater(true);
  }, [laterKey]);
  // Once they chose "Carry on without Discord" (only ever offered when the
  // host said so), it holds even if a later answer from the host fails.
  const discordSkipped = discordLater;

  // The charms on the player's guns (6 Dec 2026), read once after signing in
  // and again whenever the inventory changes, so the game is handed them
  // (inventory.txt) even on a PC where the sticker studio was never opened.
  useEffect(() => {
    if (!signedIn) return;
    const read = () => {
      void bridge.invoke('inventory/charms').catch(() => undefined);
    };
    read();
    return bridge.on('inventory.changed', read);
  }, [signedIn]);

  // Once the launcher proper is on screen, fetch the other pages' scripts in
  // the background, one at a time and only while the window is idle. The
  // admin pages are fetched only for someone who can open them.
  const shellShown = signedIn && !checkingDiscord;
  useEffect(() => {
    if (!shellShown) return;
    return preloadWhenIdle(PLAYER_PAGES);
  }, [shellShown]);

  const signOut = useCallback(() => {
    void bridge.invoke('auth/sign-out').catch((error: unknown) => {
      console.warn('[auth] sign-out failed:', error);
    });
  }, []);

  // Tell the launcher the UI is subscribed, which releases any events it held
  // while the page was loading.
  //
  // This effect runs AFTER the whole tree has mounted, so every useEffect
  // subscription below it is already registered -- which is the entire point.
  // Doing it any earlier would reintroduce the race it exists to close.
  useEffect(() => {
    if (status !== 'ready') return;
    void bridge
      .invoke('ui/ready', { bootMs: pageBootMs, renderMs: Math.round(performance.now()) })
      .catch((error: unknown) => {
      console.warn('[bridge] ui/ready failed:', error);
    });
  }, [status]);

  const screen: string =
    status !== 'ready' || auth === null
      ? 'loading'
      : !auth.signedIn
        ? updatePassed ? 'sign-in' : 'update-check'
        : checkingDiscord || checkingLegal
          ? 'discord-check'
          : legalNeeded
          ? 'accept-terms'
          : discord !== null && discord.known && !discord.linked && !discordSkipped
            ? 'discord-link'
            : page;
  useEffect(() => {
    if (status !== 'ready') return;
    // Optional on older launchers, and never worth a message to the player.
    void bridge.invoke('stats/screen', { screen }).catch(() => undefined);
  }, [status, screen]);

  /**
   * Which team the Team page shows: '' is the signed-in player's own team
   * (the sidebar row), anything else is a team opened from a profile, the
   * directory or -- later -- the leaderboard and the bracket. Shell state
   * for the same reason profileSteamId is.
   */
  const [viewTeamId, setViewTeamId] = useState('');
  const teamNav = useMemo(
    () => ({
      openTeam: (teamId: string) => {
        setViewTeamId(teamId);
        setPage('team');
      },
    }),
    [],
  );

  // Client-side navigation only: the WebView2 instance stays alive and no
  // assets, scripts or styles are re-fetched when the page changes.
  //
  // The sidebar's Team row always means YOUR team: a plain navigation there
  // clears whichever other team a profile link had opened.
  const navigate = useCallback((next: PageId) => {
    if (next === 'team') setViewTeamId('');
    setPage(next);
  }, []);

  // Whose profile the Profile page is showing. Empty means the signed-in
  // player, which is what profile/view takes as "me" -- so opening your own
  // profile from the account card and clicking a stranger's name are the same
  // navigation with a different argument, rather than two code paths.
  //
  // There is no Profile entry in the sidebar, for the reason the classic
  // client has none either: a profile is somewhere you arrive from a name.
  const [profileSteamId, setProfileSteamId] = useState('');
  const [profileHint, setProfileHint] = useState('');
  const profileNav = useMemo(
    () => ({
      openProfile: (steamId: string, persona?: string) => {
        setProfileSteamId(steamId);
        setProfileHint(persona ?? '');
        setPage('profile');
      },
      // M39: same subject state as the profile; a different page over it.
      openPlayerInventory: (steamId: string, persona?: string) => {
        setProfileSteamId(steamId);
        setProfileHint(persona ?? '');
        setPage('player-inventory');
      },
    }),
    [],
  );

  /**
   * The offer the Trades page should scroll to, if the player arrived by
   * pressing View on a trade notification.
   *
   * Shell state for the same reason profileSteamId is: the destination page is
   * mounted by the switch below, so the argument for it cannot live inside it.
   * Cleared on any navigation AWAY from Trades, so coming back to the page
   * later by clicking the sidebar shows a plain list rather than re-marking an
   * offer somebody dealt with ten minutes ago.
   */
  const [focusTradeId, setFocusTradeId] = useState<string | undefined>(undefined);
  const tradeNav = useMemo(
    () => ({
      openTrade: (tradeId?: string) => {
        setFocusTradeId(tradeId);
        setPage('trades');
      },
    }),
    [],
  );
  useEffect(() => {
    if (page !== 'trades') setFocusTradeId(undefined);
  }, [page]);

  // The skin the auction house or the inventory opens already searching for
  // (19 Dec 2026). Shell state, and cleared on the way out, as above.
  const [itemSearch, setItemSearch] = useState<{ page: PageId; name: string } | null>(null);
  const itemSearchNav = useMemo(() => {
    const open = (to: PageId) => (name: string) => {
      setItemSearch({ page: to, name });
      setPage(to);
    };
    return { findInAuctions: open('auctions'), findInInventory: open('inventory') };
  }, []);
  useEffect(() => {
    setItemSearch((before) => (before && before.page !== page ? null : before));
  }, [page]);

  const title = PAGE_TITLES[page];
  // The header names whose profile is open. profileHint is only what the click
  // knew; the page itself shows the launcher's answer once it has one.
  // The header names whose profile is open (your own when the id is empty).
  const profileLeaf = page === 'profile' || page === 'player-inventory'
    ? { name: profileSteamId === '' ? null : profileHint || profileSteamId, inventory: page === 'player-inventory' }
    : undefined;

  // The party belongs to the shell, not to a page: it is state you want in view
  // while looking at your friends list or your inventory, not only while
  // looking at Play -- which is where the classic client keeps it too.
  //
  // It is deliberately mounted once, here, rather than per page. Unmounting it
  // on navigation would drop the roster and re-fetch it every time you moved,
  // and a party you are in is not something that should flicker.
  // The rail: party, news, next steps.
  //
  // The Account card used to sit between the first two. It is gone, not moved:
  // everything on it was either a second copy of the header strip (persona,
  // rank, credits) or is now in the header profile menu (the status picker,
  // sign-out), and the friend-request count it carried is the notification
  // badge. See NewsPanel.tsx for what took the space and why.
  //
  // Each rail card has its own quiet error boundary: a card that fails to draw
  // disappears for a few seconds and tries again, instead of taking the whole
  // launcher window down with it.
  const rail = (
    <>
      {/* The "come and play" card (18 Nov 2026): a card at the top of the
          side column, never over the page. See IdleNudgePopup.tsx. */}
      {auth?.signedIn === true && (
        <ErrorBoundary kind="quiet" name="come and play card">
          <IdleNudgeCard status={status} placement="rail" onJoined={() => navigate('play')} />
        </ErrorBoundary>
      )}
      <ErrorBoundary kind="quiet" name="party card">
        <PartyCard status={status} />
      </ErrorBoundary>
      <ErrorBoundary kind="quiet" name="news panel">
        <NewsPanel status={status} />
      </ErrorBoundary>
      <ErrorBoundary kind="quiet" name="next steps">
        <NextSteps status={status} />
      </ErrorBoundary>
    </>
  );

  const body = useMemo(() => {
    if (page === 'diagnostics') return <Diagnostics status={status} />;
    if (page === 'home') return <Home status={status} onNavigate={navigate} />;
    if (page === 'missions') return <Missions status={status} />;
    if (page === 'pass') return <SeasonPass status={status} />;
    if (page === 'friends') return <Friends status={status} />;
    if (page === 'stats') return <Stats status={status} />;
    if (page === 'clips') return <Clips status={status} onNavigate={navigate} />;
    if (page === 'demos') return <Demos status={status} onNavigate={navigate} />;
    if (page === 'montage') return <Montage status={status} />;
    if (page === 'warmup') return <Warmup status={status} />;
    if (page === 'socials') return <Socials status={status} />;
    if (page === 'trades') return <Trades status={status} focusTradeId={focusTradeId} />;
    if (page === 'auctions') return <Auctions status={status} initialSearch={itemSearch?.name} />;
    if (page === 'skin-database') return <SkinDatabase status={status} />;
    if (page === 'play') return <Play status={status} onNavigate={navigate} />;
    // Quick open is on the Inventory page for every player (10 Oct 2026).
    if (page === 'inventory') return <Inventory status={status} onNavigate={navigate} initialSearch={itemSearch?.name} />;
    if (page === 'loadout') return <Loadout status={status} />;
    if (page === 'studio') return <StickerStudioPage status={status} onNavigate={navigate} />;
    // Team mode: gated on the host's answer, never on a constant. When the
    // gate shuts under an open page the page goes with it.
    if (page === 'team') {
      return teamMode
        ? <Team key={viewTeamId} status={status} teamId={viewTeamId} />
        : <Placeholder title="nav.section.team" status={status} />;
    }
    if (page === 'players') return teamMode ? <Players status={status} /> : <Placeholder title="nav.section.team" status={status} />;
    if (page === 'leaderboard') return teamMode ? <Leaderboard status={status} /> : <Placeholder title="nav.section.team" status={status} />;
    if (page === 'major') return teamMode ? <Major status={status} onNavigate={navigate} /> : <Placeholder title="nav.section.team" status={status} />;
    // Reachable only when the sidebar offered it, which it does only for an
    // admin build with a whitelisted account -- but the page re-asks the
    // launcher for its permissions rather than trusting the navigation.
    if (page === 'settings') return <Settings status={status} />;
    if (page === 'shop') return <Shop status={status} />;
    // Keyed on the subject so switching players remounts rather than showing
    // one player's panels under another player's name for a beat.
    if (page === 'profile') {
      return <Profile key={profileSteamId} status={status} steamId={profileSteamId} onNavigate={navigate} />;
    }
    if (page === 'player-inventory') {
      return (
        <PlayerInventory
          key={profileSteamId}
          status={status}
          steamId={profileSteamId}
          persona={profileHint}
        />
      );
    }
    return <Placeholder title={title.section} status={status} />;
  }, [page, status, title.section, navigate, profileSteamId, profileHint, focusTradeId, itemSearch, teamMode, viewTeamId]);

  // The sign-in screen takes the whole window, with no shell around it -- the
  // classic client does the same, because there is nothing to navigate to yet
  // and a sidebar full of pages that would all say "not signed in" is worse
  // than no sidebar.
  //
  // `auth === null` is still loading, not signed out. Flashing a sign-in
  // screen at somebody who is already signed in, for the one frame before the
  // first read lands, is how a working launcher looks broken.
  //
  // <Background /> is rendered ABOVE this branch, in both arms, and is the
  // same element in each: React reconciles it as position 0 of the same
  // fragment, so crossing from sign-in into the shell does not unmount it. It
  // is created once and animates for the life of the WebView -- which is the
  // point of it living here rather than inside AppShell. See Background.tsx.
  //
  // The update gate comes BEFORE all of it. A launcher whose files do not
  // match the release speaks a different bridge contract, and every failure
  // that produces looks like a server fault to the player -- so nothing else
  // on this screen is reachable until the check passes. It is skipped only for
  // a session that is already signed in, because a player mid-session should
  // not be ejected by a check that could have run at startup.
  // Before the launcher has said whether anyone is signed in -- one read of
  // its own memory, a few milliseconds -- only the backdrop is drawn.
  //
  // The whole launcher used to be drawn here instead, for that moment, and
  // then taken down again for the "Checking your Discord link" screen (or the
  // sign-in screen), and then drawn a second time. Every start flashed the
  // launcher, and every card in it asked the launcher for its data twice --
  // about twenty reads thrown away, most of them network trips, queued in
  // front of the ones the player was waiting for. If the sign-in read fails,
  // this does not wait for it: the launcher is drawn as before.
  if (status === 'ready' && auth === null && authError === null) {
    return (
      <I18nProvider status={status}>
        <Background />
      </I18nProvider>
    );
  }

  if (!updatePassed && status === 'ready' && auth !== null && !auth.signedIn) {
    return (
      <I18nProvider status={status}>
        <Background />
        <UpdateGate status={status} onPass={passUpdate} />
      </I18nProvider>
    );
  }

  if (status === 'ready' && auth !== null && !auth.signedIn) {
    return (
      <I18nProvider status={status}>
        <Background />
        <SignIn auth={auth} onSignedIn={refreshAuth} />
      </I18nProvider>
    );
  }

  // Signed in with Steam, but this account has no Discord link on file.
  //
  // Blocks ONLY on a positive "not linked" from the backend. `known: false`
  // (no community configured, no Steam id yet) and a failed read both fall
  // through: locking every player out of an otherwise-offline-capable launcher
  // because the backend is down turns a degraded service into a total one. See
  // DiscordGate.tsx.
  if (legalNeeded && legal !== null) {
    return (
      <I18nProvider status={status}>
        <Background />
        <LegalGate state={legal} onDone={() => setLegal({ ...legal, needed: false })} />
      </I18nProvider>
    );
  }

  if (checkingDiscord || checkingLegal) {
    return (
      <I18nProvider status={status}>
        <Background />
        <DiscordGate status={status} onSignOut={signOut} checking />
      </I18nProvider>
    );
  }

  if (signedIn && discord !== null && discord.known && !discord.linked && !discordSkipped) {
    return (
      <I18nProvider status={status}>
        <Background />
        <DiscordGate
          status={status}
          onSignOut={signOut}
          {...(discord.optional ? { onLater: chooseDiscordLater } : {})}
        />
      </I18nProvider>
    );
  }

  // The language provider wraps everything, in every arm of the branch above
  // as well as this one -- a gate that cannot be read in the player's language
  // is a gate that cannot be read.
  return (
    <I18nProvider status={status}>
    <Background />
    <AvatarContext.Provider value={avatarSource}>
    <RankContext.Provider value={rankSource}>
    <ProfileNavContext.Provider value={profileNav}>
    <TradeNavContext.Provider value={tradeNav}>
    <ItemSearchNavContext.Provider value={itemSearchNav}>
    <TeamNavContext.Provider value={teamNav}>
      <AppShell
        page={page}
        section={title.section}
        leaf={title.leaf}
        profileLeaf={profileLeaf}
        status={status}
        onNavigate={navigate}
        onLogout={auth?.signedIn ? signOut : undefined}
        notifications={notifications}
        rail={rail}
        pageKey={`${page}:${profileSteamId}:${viewTeamId}`}
        teamMode={teamMode}
      >
        <ErrorBoundary kind="quiet" name="stale launcher banner">
          <StaleLauncherBanner status={status} />
        </ErrorBoundary>
        {/* 22 Dec 2026: on the admin list, not signed in through Steam yet. */}
        {/* The same card as a slim strip above the page, only when the window
            is too narrow for the side column (see IdleNudgePopup.css). */}
        {auth?.signedIn === true && (
          <ErrorBoundary kind="quiet" name="come and play strip">
            <IdleNudgeCard status={status} placement="strip" onJoined={() => navigate('play')} />
          </ErrorBoundary>
        )}
        {/* A friend's code typed at sign up, saved once the account exists. */}
        {auth?.signedIn === true && (
          <ErrorBoundary kind="quiet" name="pending friend code">
            <PendingFriendCode status={status} />
          </ErrorBoundary>
        )}
        {/* A page that fails to draw shows a short message with Try again,
            and the sidebar, header and rail stay usable. Cleared by moving
            to another page. */}
        <ErrorBoundary kind="page" name={`page ${page}`} resetKey={`${page}:${profileSteamId}:${viewTeamId}`}>
          {/* Shows nothing for the few milliseconds a page's script takes to
              arrive the very first time; see lazyPage.ts. */}
          <Suspense fallback={null}>{body}</Suspense>
        </ErrorBoundary>
      </AppShell>
      {/* Outside the shell, above everything, and mounted on every page.
          A queue started twenty minutes ago finds the player wherever they
          happen to be, and a prompt with a twenty-second fuse that only
          appears on the Play tab is a prompt that gets missed. MatchAcceptGate
          reads the ready-check snapshot itself and renders nothing at all
          unless the launcher says a ready check is up. */}
      <ErrorBoundary kind="quiet" name="match accept prompt">
        <MatchAcceptGate status={status} />
      </ErrorBoundary>
      {/* 27 Dec 2026: important staff messages, never over a match or a game. */}
      <ErrorBoundary kind="quiet" name="important message">
        <ImportantMessagePopup status={status} />
      </ErrorBoundary>
      {/* 22 Dec 2026: a crash and its ticket, damaged game files, a game
          already open. Over every page, whichever one the player is on. */}
      <ErrorBoundary kind="quiet" name="game problem window">
        <GameProblemDialog status={status} />
      </ErrorBoundary>
      {/* Honour duels (2 Nov 2026): a challenge for you, the duel you are
          in and how it ended, in the corner of every page. */}
      {auth?.signedIn === true && (
        <ErrorBoundary kind="quiet" name="honour duels">
          <DuelDock status={status} />
        </ErrorBoundary>
      )}
      {/* The after-match screen: result, rating, drops and Play again, once
          per match, wherever the player is. Renders nothing until a new
          scored match appears in their history. */}
      {auth?.signedIn === true && (
        <ErrorBoundary kind="quiet" name="after match screen">
          <AfterMatch status={status} onNavigate={navigate} />
        </ErrorBoundary>
      )}
      {/* The inventory limit (6 Dec 2026): over 10,000 items, the player is
          told once after signing in, with a one-click quick sell down to the
          limit. Play, buying and receiving items stay blocked until then. */}
      {auth?.signedIn === true && (
        <ErrorBoundary kind="quiet" name="inventory limit warning">
          <InventoryLimitWarning status={status} onInventory={() => navigate('inventory')} />
        </ErrorBoundary>
      )}
      {/* A brand new player's four-screen welcome. Renders nothing for
          anyone who has played a match or already closed it. */}
      {auth?.signedIn === true && (
        <ErrorBoundary kind="quiet" name="first run guide">
          <FirstRunGuide status={status} onNavigate={navigate} />
        </ErrorBoundary>
      )}
    </TeamNavContext.Provider>
    </ItemSearchNavContext.Provider>
    </TradeNavContext.Provider>
    </ProfileNavContext.Provider>
    </RankContext.Provider>
    </AvatarContext.Provider>
    </I18nProvider>
  );
}
