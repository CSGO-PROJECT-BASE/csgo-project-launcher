// The frame of the launcher: menu, page and side column.

import { useCallback, useEffect, useRef, useState } from 'react';
import type { ReactNode } from 'react';
import { useCountUpWithin } from './CountUp';
import { useAwayFlag, useTabGlide } from './PageMotion';
import type { MessageKey } from '../i18n/catalog';
import { useT } from '../i18n/i18n';
import { Header } from './Header';
import { Sidebar } from './Sidebar';
import type { PageId } from './Sidebar';
import type { NotificationsState } from '../notifications';
import type { BridgeStatus } from '../bridge/types';
import './AppShell.css';

interface AppShellProps {
  page: PageId;
  section: MessageKey;
  leaf?: MessageKey;
  /** On a profile: whose it is (null = yours), and whether it is their inventory. */
  profileLeaf?: { name: string | null; inventory: boolean };
  status: BridgeStatus;
  /** Which ADMIN rows the sidebar may offer. Null while unanswered. */
  onNavigate: (page: PageId) => void;
  onLogout?: (() => void) | undefined;
  /** Created once in App.tsx; the header's bell renders it. */
  notifications: NotificationsState;
  rail?: ReactNode;
  children: ReactNode;
  /**
   * Identifies WHICH page is showing, finer than `page` where one page shows
   * different subjects (a profile, a player's inventory). When it changes the
   * content column is remounted, which replays its entrance animation and
   * starts the new page scrolled to the top -- see AppShell.css.
   */
  pageKey?: string;
  /** The host's team-mode gate answer for this account; the sidebar's TEAM group follows it. */
  teamMode?: boolean;
}

/**
 * Three-column shell: navigation, content, information rail — the same
 * information architecture as the native client, expressed as CSS grid so it
 * reflows rather than being recomputed by hand every frame.
 *
 * The rail is optional: pages that own their full width (the map veto, for
 * instance) simply omit it and the grid collapses that track.
 */
export function AppShell({
  page, section, leaf, profileLeaf, status, onNavigate, onLogout,
  notifications, rail, children, pageKey, teamMode,
}: AppShellProps) {
  // Headline figures on every page count up when they first appear.
  const content = useRef<HTMLElement | null>(null);
  // Admin is a work screen: nothing on it moves (15 Nov 2026).
  const still = false;
  useCountUpWithin(content, pageKey ?? page, !still);
  useTabGlide(content, pageKey ?? page, !still);
  useAwayFlag();
  const t = useT();
  // The side column can be folded away (29 Nov 2026), so players who don't run
  // the launcher full screen get its width back. Remembered on this PC. On a
  // window too narrow for the column it opens over the page from the tab on
  // the right instead, so the Party card is never out of reach.
  const [folded, setFolded] = useState(readRailFolded);
  const [drawer, setDrawer] = useState(false);
  const fold = useCallback((value: boolean) => {
    setFolded(value);
    saveRailFolded(value);
  }, []);
  const narrow = () => window.matchMedia(NARROW_QUERY).matches;
  const showRail = () => (narrow() ? setDrawer(true) : fold(false));
  const hideRail = () => (narrow() ? setDrawer(false) : fold(true));
  // A new page closes the drawer, and so does Escape.
  useEffect(() => setDrawer(false), [pageKey, page]);
  useEffect(() => {
    if (!drawer) return;
    const onKey = (event: KeyboardEvent) => {
      if (event.key === 'Escape') setDrawer(false);
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, [drawer]);
  const shellClass = `shell${rail ? '' : ' shell--no-rail'}${rail && folded ? ' shell--rail-folded' : ''}${
    rail && drawer ? ' shell--rail-drawer' : ''
  }`;
  return (
    <div className={shellClass}>
      <Header
        section={section}
        leaf={leaf}
        profileLeaf={profileLeaf}
        status={status}
        notifications={notifications}
        onLogout={onLogout}
      />
      {/* The same notifications object the header's bell renders. The sidebar
          takes only its counts: a row badge is a count of work waiting on a
          destination, and reading it off the panel's own list is what keeps
          the badge and the panel from ever disagreeing. */}
      <Sidebar
        page={page}
        onNavigate={onNavigate}
        onLogout={onLogout}
        status={status}
        counts={notifications.counts}
        teamMode={teamMode}
      />
      <main key={pageKey ?? page} ref={content} className={`shell__content${still ? ' shell__content--still' : ''}`}>{children}</main>
      {rail && drawer && <div className="shell__rail-backdrop" aria-hidden="true" onClick={() => setDrawer(false)} />}
      {rail && (
        <aside className="shell__rail" id="shell-rail">
          <button type="button" className="shell__rail-hide" onClick={hideRail}>
            <span className="shell__rail-hide--wide">{t('shell.rail.hide')}</span>
            <span className="shell__rail-hide--narrow">{t('shell.rail.close')}</span>
            <span aria-hidden="true"> ›</span>
          </button>
          {rail}
        </aside>
      )}
      {rail && (
        <button
          type="button"
          className="shell__rail-tab"
          aria-controls="shell-rail"
          aria-expanded={false}
          onClick={showRail}
        >
          <span className="shell__rail-tab-text">
            <span aria-hidden="true">‹ </span>
            {t('shell.rail.show')}
          </span>
        </button>
      )}
    </div>
  );
}

/* The side column's fold, remembered on this PC (29 Nov 2026). */
const NARROW_QUERY = '(max-width: 1180px)';
const RAIL_KEY = 'cs.rail.folded';

function readRailFolded(): boolean {
  try {
    return window.localStorage.getItem(RAIL_KEY) === '1';
  } catch {
    return false;
  }
}

function saveRailFolded(value: boolean): void {
  try {
    window.localStorage.setItem(RAIL_KEY, value ? '1' : '0');
  } catch {
    // Storage refused: the fold still works until the launcher closes.
  }
}
