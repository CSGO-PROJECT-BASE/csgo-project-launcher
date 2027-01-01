// The menu on the left.

import { useState } from 'react';
import { assetUrl } from '../assets';
import { useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import { launcherVersion } from '../bridge/contract';
import { useHostInfo } from '../bridge/useBridge';
import { bridge } from '../bridge/bridge';
import type { BridgeStatus } from '../bridge/types';
import type { NavCounts } from '../notifications';
import './Sidebar.css';

export type PageId =
  | 'home' | 'play' | 'warmup' | 'friends' | 'stats' | 'clips' | 'demos' | 'montage' | 'socials' | 'trades' | 'auctions' | 'inventory' | 'loadout' | 'missions' | 'shop'
  // The Season Pass (6 Nov 2026): the reward track Stars from missions climb.
  | 'pass'
  // The sticker studio as a page of its own (21 Oct 2026), under SKINS.
  | 'studio'
  // Every skin on the server (19 Dec 2026), under SKINS.
  | 'skin-database'
  // The TEAM group (5v5 team mode). Present only when the host's gate check
  // says yes for this account -- see TEAM_ITEMS below.
  | 'team' | 'players' | 'leaderboard' | 'major'
  | 'profile' | 'player-inventory' | 'settings' | 'diagnostics'

// NOTE: 'profile' is a destination, not a nav entry. The classic client has no
// Profile row in its sidebar either -- your own profile opens from the account
// chip (draw_profile_chip -> "profile-self"), and everybody else's opens from
// wherever their name appears. A nav row would also need an icon the launcher
// does not ship.

interface NavItem {
  id: PageId;
  /**
   * The catalog key, not the word.
   *
   * Nav labels are the most-read text in the launcher and the first thing a
   * player who does not read English hits, so they were the first strings
   * moved onto keys. The keys are the ones the classic client already uses
   * (`nav.home`, `nav.play`, ...) -- see tools/i18n_catalog.json, which
   * generates both clients' catalogs.
   */
  label: MessageKey;
  icon: string; // filename in the launcher's assets/ folder
}

/** PLAY group: player destinations. */
const PLAY_ITEMS: NavItem[] = [
  { id: 'home', label: 'nav.home', icon: 'icon_nav_home.png' },
  { id: 'play', label: 'nav.play', icon: 'icon_nav_play.png' },
  // 29 Nov 2026: build a warm-up routine and play it on a local game (pages/Warmup.tsx).
  { id: 'warmup', label: 'nav.warmup', icon: 'icon_nav_warmup.png' },
  { id: 'friends', label: 'nav.friends', icon: 'icon_nav_friends.png' },
  // Your own figures from the analysed recordings, your rating by season and
  // your match history (4 Oct 2026). See pages/Stats.tsx.
  { id: 'stats', label: 'nav.stats', icon: 'icon_nav_stats.png' },
  // Clips moved to the MISC group on 10 Nov 2026 (see MISC_ITEMS).
  { id: 'missions', label: 'nav.missions', icon: 'icon_nav_missions.png' },
  // The Season Pass (6 Nov 2026): right under Missions, because the Stars
  // missions pay are what move it. See pages/SeasonPass.tsx.
  { id: 'pass', label: 'nav.pass', icon: 'icon_nav_pass.png' },
];

/**
 * SKINS group (8 Oct 2026): everything to do with items, in one place --
 * what you own, where you buy, and where you swap with other players.
 *
 * These three used to sit in the PLAY group between Friends and Missions.
 * Trades keeps its count badge here.
 *
 * Trades uses icon_share, not icon_cart: the cart is a shopping glyph and it
 * would sit right under the actual Shop. The share mark is two nodes and a
 * line between them, which is what a trade is.
 */
const SKINS_ITEMS: NavItem[] = [
  { id: 'inventory', label: 'nav.inventory', icon: 'icon_nav_inventory.png' },
  // What each side carries (20 Oct 2026); equipping moved here from the
  // inventory's selection bar.
  { id: 'loadout', label: 'nav.loadout', icon: 'icon_nav_loadout.png' },
  // The sticker studio (21 Oct 2026): pick a gun, put stickers on it. Also
  // reached from the inventory's inspect, as before.
  { id: 'studio', label: 'studio.open', icon: 'icon_nav_studio.png' },
  { id: 'shop', label: 'nav.shop', icon: 'icon_nav_shop.png' },
  { id: 'trades', label: 'nav.trades', icon: 'icon_share.png' },
  // The auction house (10 Oct 2026): skins for wallet money, highest bid wins.
  { id: 'auctions', label: 'nav.auctions', icon: 'icon_nav_auctions.png' },
  { id: 'skin-database', label: 'nav.skinDatabase', icon: 'icon_nav_skin_database.png' },
];

/**
 * The 5v5 team mode's rows. NOT in PLAY_ITEMS: they are rendered only when
 * the host's gate check (team/features) says yes for this account, and are
 * absent from the DOM otherwise -- never disabled, never greyed. The gate
 * comes from the host, never from a constant here.
 */
const TEAM_ITEMS: NavItem[] = [
  { id: 'team', label: 'nav.team', icon: 'icon_nav_team.png' },
  { id: 'players', label: 'nav.players', icon: 'icon_avatar.png' },
  { id: 'leaderboard', label: 'nav.leaderboard', icon: 'icon_nav_leaderboard.png' },
  { id: 'major', label: 'nav.major', icon: 'icon_nav_major.png' },
];

/**
 * MISC group (10 Nov 2026): the odds and ends that do not belong to playing,
 * skins or the team -- below TEAM and above the operator groups.
 *
 * Clips moved here from PLAY (it sat under Stats). Demos is new: every match
 * recording on this PC, opened straight into the game, and made into a clip.
 * See pages/Clips.tsx and pages/Demos.tsx.
 */
const MISC_ITEMS: NavItem[] = [
  { id: 'clips', label: 'nav.clips', icon: 'icon_nav_clips.png' },
  { id: 'demos', label: 'nav.demos', icon: 'icon_nav_demos.png' },
  // 28 Nov 2026: raw footage for frag movies (pages/Montage.tsx).
  { id: 'montage', label: 'nav.montage', icon: 'icon_nav_montage.png' },
  // 19 Nov 2026: link your social media, Discord and Patreon (pages/Socials.tsx).
  { id: 'socials', label: 'nav.socials', icon: 'icon_nav_socials.png' },
];

/** SYSTEM group: operator tools, set one step quieter throughout. */
const SYSTEM_ITEMS: NavItem[] = [
  // The classic shell reaches Settings from a gear button in its header strip.
  // It is a nav row here because the web shell's header is the window title
  // bar, and burying the only way to tell the launcher where the game is
  // behind an unlabelled icon is how a fresh install gets stuck.
  { id: 'settings', label: 'nav.settings', icon: 'icon_settings.png' },
  { id: 'diagnostics', label: 'nav.diagnostics', icon: 'icon_nav_diagnostics.png' },
];

/**
 * The Help row (31 Oct 2026): known problems and their fixes, the chat
 * commands, the install steps and a start-up guide, all on one page of the
 * website. It opens in the player's own browser rather than inside the
 * launcher, so a player whose launcher is half broken can still read it,
 * and it can be updated without shipping a new launcher.
 */
const HELP_URL = 'https://example.com/help.html';

function openHelp(): void {
  void bridge.invoke('shell/open-external', { url: HELP_URL }).catch((error: unknown) => {
    console.warn('[help] could not open the help page:', error);
  });
}

interface SidebarProps {
  page: PageId;
  onNavigate: (page: PageId) => void;
  /**
   * Absent while nobody is signed in, which in practice means only while the
   * first auth read is in flight -- a signed-out client shows the sign-in
   * screen instead of this shell. Rendered disabled rather than hidden, so the
   * shell's proportions do not shift as it resolves.
   */
  onLogout?: (() => void) | undefined;
  /** Only so the footer can name the launcher's version. */
  status: BridgeStatus;
  /**
   * How many incoming items each badge-carrying row is sitting on.
   *
   * Optional so the shell can render before the first notification read
   * lands -- an absent count is no badge, never a zero badge.
   */
  counts?: NavCounts;
  /** The host said team mode is on for this account (useTeamFeatures). */
  teamMode?: boolean;
}

export function Sidebar({
  page, onNavigate, onLogout, status, counts, teamMode = false,
}: SidebarProps) {
  const t = useT();
  /**
   * Which rows carry a count, and where that count comes from.
   *
   * A map rather than a field on NavItem, because the counts arrive from the
   * shell and NavItem is a static table. Rows not named here get no badge --
   * and that is most of them, on purpose: a sidebar where every row can light
   * up is a sidebar where none of them mean anything.
   */
  const badges: Partial<Record<PageId, number>> = {
    trades: counts?.trades ?? 0,
    auctions: counts?.auctions ?? 0,
    friends: counts?.friends ?? 0,
    team: counts?.team ?? 0,
  };
  // The version belongs somewhere a player can find it without opening
  // Diagnostics -- "which version are you on" is the first question in every
  // support thread. The sidebar floor is where a desktop app puts it.
  const { info } = useHostInfo(status);
  const version = launcherVersion(info);
  // Folding a group shut (29 Nov 2026): the menu needed scrolling even full
  // screen. Each group's fold is remembered on this PC. A group holding the
  // page you are on always shows, so the highlighted row is never hidden.
  const [folded, setFolded] = useState<ReadonlySet<string>>(readFoldedGroups);
  const toggle = (id: string) => {
    setFolded((before) => {
      const next = new Set(before);
      if (next.has(id)) next.delete(id);
      else next.add(id);
      saveFoldedGroups(next);
      return next;
    });
  };
  const isFolded = (id: string, items: { id: PageId }[]) =>
    folded.has(id) && !items.some((item) => item.id === page);

  return (
    <nav className="sidebar" aria-label={t('nav.aria.main')}>
      <div className="sidebar__group">
        <p className="overline sidebar__group-label">{t('nav.group.play')}</p>
        {PLAY_ITEMS.map((item) => (
          <NavRow
            key={item.id}
            id={item.id}
            icon={item.icon}
            label={t(item.label)}
            active={page === item.id}
            onNavigate={onNavigate}
            badge={badges[item.id] ?? 0}
          />
        ))}
      </div>

      {/* SKINS: Inventory, Shop and Trades. See SKINS_ITEMS. */}
      <hr className="sidebar__rule" />
      <div className="sidebar__group">
        <GroupLabel id="skins" label={t('nav.group.skins')} folded={isFolded('skins', SKINS_ITEMS)} onToggle={toggle} />
        {!isFolded('skins', SKINS_ITEMS) && SKINS_ITEMS.map((item) => (
          <NavRow
            key={item.id}
            id={item.id}
            icon={item.icon}
            label={t(item.label)}
            active={page === item.id}
            onNavigate={onNavigate}
            badge={badges[item.id] ?? 0}
          />
        ))}
      </div>

      {/* TEAM: only when the host's gate says so for this account. See
          TEAM_ITEMS. The whole group, label included, is absent otherwise. */}
      {teamMode && (
        <>
          <hr className="sidebar__rule" />
          <div className="sidebar__group">
            <GroupLabel id="team" label={t('nav.group.team')} folded={isFolded('team', TEAM_ITEMS)} onToggle={toggle} />
            {!isFolded('team', TEAM_ITEMS) && TEAM_ITEMS.map((item) => (
              <NavRow
                key={item.id}
                id={item.id}
                icon={item.icon}
                label={t(item.label)}
                active={page === item.id}
                onNavigate={onNavigate}
                badge={badges[item.id] ?? 0}
              />
            ))}
          </div>
        </>
      )}

      {/* MISC: Clips and Demos (10 Nov 2026). Below TEAM, above ADMIN and
          SYSTEM. Every player sees it. See MISC_ITEMS. */}
      <hr className="sidebar__rule" />
      <div className="sidebar__group">
        <GroupLabel id="misc" label={t('nav.group.misc')} folded={isFolded('misc', MISC_ITEMS)} onToggle={toggle} />
        {!isFolded('misc', MISC_ITEMS) && MISC_ITEMS.map((item) => (
          <NavRow
            key={item.id}
            id={item.id}
            icon={item.icon}
            label={t(item.label)}
            active={page === item.id}
            onNavigate={onNavigate}
            badge={badges[item.id] ?? 0}
          />
        ))}
      </div>

      <hr className="sidebar__rule" />

      <div className="sidebar__group">
        <p className="overline sidebar__group-label sidebar__group-label--quiet">
          {t('nav.group.system')}
        </p>
        {SYSTEM_ITEMS.map((item) => (
          <NavRow
            key={item.id}
            id={item.id}
            icon={item.icon}
            label={t(item.label)}
            active={page === item.id}
            onNavigate={onNavigate}
            subordinate
          />
        ))}
        {/* Not a NavRow: it is not a page in the launcher, it opens the
            website. Same look as the rows above it. */}
        <button
          type="button"
          className="nav-row nav-row--subordinate"
          onClick={openHelp}
          title={t('nav.help.hint')}
        >
          <span className="nav-row__icon-slot">
            <img className="nav-row__icon" src={assetUrl('icon_nav_help.png')} alt="" aria-hidden="true" />
          </span>
          <span className="nav-row__label">{t('nav.help')}</span>
        </button>
      </div>

      <button
        type="button"
        className="sidebar__logout"
        onClick={onLogout}
        disabled={!onLogout}
        title={onLogout ? undefined : t('nav.notSignedIn')}
      >
        {t('nav.logout')}
      </button>

      {/* Rendered only once the launcher has answered. A row that says
          "Version —" while host/status is in flight is worse than no row: it
          is the same flicker the auth screen exists to avoid. */}
      {version !== null && (
        <p className="sidebar__version" title={t('nav.launcherVersion')}>
          v{version}
        </p>
      )}
    </nav>
  );
}

interface NavRowProps {
  id: PageId;
  icon: string;
  /**
   * The word, already resolved.
   *
   * The row used to take a catalog KEY and call `t()` itself, which is why it
   * is a string now: the ADMIN rows carry literals (see AdminNavItem) and a
   * row that can only render translated text could not draw them. Translation
   * moved one level up, to the caller that knows which kind of label it has.
   */
  label: string;
  active: boolean;
  subordinate?: boolean;
  onNavigate: (page: PageId) => void;
  /** Incoming items waiting on this destination. 0 means no badge. */
  badge?: number;
}

/**
 * Active state is a faint accent wash, a card shadow, and a 3px indicator rail
 * on BOTH edges — still not a filled blue rectangle. The pair closes the row
 * off at both ends so it reads as one contained object inside a narrow panel,
 * rather than as a wash running off the right side of the sidebar. See
 * .nav-row--active in Sidebar.css.
 */
function NavRow({ id, icon, label, active, subordinate, onNavigate, badge = 0 }: NavRowProps) {
  const t = useT();
  // Not while you are standing on the page. The badge exists to send you
  // somewhere; on the page it points at, the offers are right there in front
  // of you and a pulsing pill beside the row you are already on is nagging.
  // The count itself is untouched -- leave the page with offers still open and
  // the badge is back, because the work still is.
  const marked = badge > 0 && !active;
  const classes = ['nav-row'];
  if (active) classes.push('nav-row--active');
  if (subordinate) classes.push('nav-row--subordinate');
  if (marked) classes.push('nav-row--marked');
  return (
    <button
      type="button"
      className={classes.join(' ')}
      aria-current={active ? 'page' : undefined}
      // The row's name is what it shows (R2): an aria-label that said more
      // than the visible text failed WCAG 2.5.3 on every page. "2 waiting"
      // is still read, as the row's description.
      aria-describedby={marked ? `nav-waiting-${id}` : undefined}
      onClick={() => onNavigate(id)}
    >
      <span className="nav-row__icon-slot">
        <img className="nav-row__icon" src={assetUrl(icon)} alt="" aria-hidden="true" />
        {/* The pulse rides the ICON, not the row.
            
            A ring that breathes around a 20px glyph is a thing you catch in
            peripheral vision; the same animation applied to the full-width row
            is a slab of the sidebar throbbing, which is a banner ad. It is one
            element behind the icon rather than a box-shadow on the row so the
            active row's own shadow and rails stay untouched. */}
        {marked && <span className="nav-row__pulse" aria-hidden="true" />}
      </span>
      <span className="nav-row__label">{label}</span>
      {/* Capped at 9+, like the bell's: past a handful the exact number stops
          being information and the pill starts changing the row's geometry. */}
      {marked && (
        <span className="nav-row__badge" aria-hidden="true">
          {badge > 9 ? '9+' : badge}
        </span>
      )}
      {marked && (
        <span id={`nav-waiting-${id}`} className="sr-only">
          {t('nav.waiting').replace('{label}', label).replace('{n}', String(badge))}
        </span>
      )}
    </button>
  );
}

/* --- Folding a menu group (29 Nov 2026) ----------------------------------- */

function GroupLabel({
  id, label, folded, onToggle,
}: {
  id: string;
  label: string;
  folded: boolean;
  onToggle: (id: string) => void;
}) {
  return (
    <button
      type="button"
      className="overline sidebar__group-label sidebar__group-fold"
      aria-expanded={!folded}
      onClick={() => onToggle(id)}
    >
      <span>{label}</span>
      <span className={`sidebar__fold-mark${folded ? ' sidebar__fold-mark--shut' : ''}`} aria-hidden="true">▾</span>
    </button>
  );
}

const FOLD_KEY = 'cs.nav.folded';

function readFoldedGroups(): ReadonlySet<string> {
  try {
    const raw = window.localStorage.getItem(FOLD_KEY);
    return new Set(raw ? raw.split(',').filter(Boolean) : []);
  } catch {
    return new Set();
  }
}

function saveFoldedGroups(groups: ReadonlySet<string>): void {
  try {
    window.localStorage.setItem(FOLD_KEY, [...groups].join(','));
  } catch {
    // Storage refused: the fold still works until the launcher closes.
  }
}
