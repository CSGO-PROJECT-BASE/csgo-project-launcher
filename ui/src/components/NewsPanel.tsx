import { useEffect, useState } from 'react';

import { Panel } from './Panel';
import { bridge } from '../bridge/bridge';
import { useMatchmaking, useNews, useSeasonRewards } from '../bridge/useBridge';
import type { BridgeStatus, NewsItem } from '../bridge/types';
import { useT } from '../i18n/i18n';
import { busyWindowState, hourLabel, nextReleaseDay, ukDaysUntil } from './comingUp';
import './NewsPanel.css';

/**
 * Community news, in the right rail where the Account card used to be.
 *
 * The Account card was the wrong thing to keep there. It restated the persona,
 * the rank and the credits that the header strip already shows two inches
 * above it, and its one unique control -- the status picker -- is now in the
 * header profile menu beside sign-out, which is where a desktop app keeps
 * both. The rail is prime real estate that was spending itself on a duplicate.
 *
 * News is what belongs there instead: the one thing in the launcher that is
 * genuinely new between sessions, and the only reason a player who is not
 * queueing would look at the rail at all.
 *
 * NO PLACEHOLDER ARTICLES, EVER. When there is no feed the panel says so in
 * the launcher's own voice. A sample headline here would be indistinguishable
 * from real news, and would be screenshotted as real news.
 */

/** Dates, not times. An article published four hours ago is "today's news";
 *  the hour it went up is not something anybody needs from a rail panel. */
function publishedLabel(at: number): string {
  if (at <= 0) return '';
  return new Date(at * 1000).toLocaleDateString(undefined, {
    day: 'numeric',
    month: 'short',
    year: 'numeric',
  });
}

/**
 * Opens the article in the player's own browser.
 *
 * NOT in this WebView. Navigating the launcher's WebView to a web page
 * replaces the launcher with a web page and there is no way back -- the window
 * has no address bar and no back button, because it is not a browser.
 * `game/launch`-style shell-out is what the native side is for.
 */
function openArticle(url: string): void {
  if (!url) return;
  void bridge.invoke('shell/open-external', { url }).catch((error: unknown) => {
    console.warn('[news] could not open article:', error);
  });
}

/**
 * "Coming up": three facts a player who never opens Discord should still see.
 *
 *   * the next monthly update (the first Friday of the month, UK time);
 *   * when the current season ends, from the same table the Rewards tab reads;
 *   * the community's busiest hours, worked out by the host from a week or
 *     more of real figures -- left out until then, never guessed.
 *
 * These are facts the launcher already holds, not articles, so the "no
 * placeholder articles" rule below is untouched.
 */
function ComingUp({ status }: { status: BridgeStatus }) {
  const t = useT();
  const { rewards } = useSeasonRewards(status);
  const { mm } = useMatchmaking(status);
  // Re-drawn once a minute so "starts in" and "today" stay true.
  const [nowMs, setNowMs] = useState(() => Date.now());
  useEffect(() => {
    const timer = window.setInterval(() => setNowMs(Date.now()), 60000);
    return () => window.clearInterval(timer);
  }, []);
  // Fair play: accounts banned recently and in total. Read once per visit;
  // the host only works it out every ten minutes anyway.
  const [fairPlay, setFairPlay] = useState<{ bannedLast30Days: number; bannedTotal: number } | null>(null);
  useEffect(() => {
    if (status !== 'ready') return;
    let cancelled = false;
    bridge
      .invoke('community/fair-play')
      .then((result) => {
        if (!cancelled) setFairPlay(result);
      })
      .catch(() => undefined);
    return () => {
      cancelled = true;
    };
  }, [status]);

  const dayWords = (days: number) =>
    days <= 0 ? t('news.today') : days === 1 ? t('news.tomorrow') : t('news.inDays').replace('{n}', String(days));
  const dateWords = (year: number, month: number, day: number) =>
    new Date(Date.UTC(year, month - 1, day)).toLocaleDateString(undefined, {
      weekday: 'short',
      day: 'numeric',
      month: 'short',
      timeZone: 'UTC',
    });

  const release = nextReleaseDay(nowMs);
  const rows: { label: string; value: string }[] = [
    {
      label: t('news.nextUpdate'),
      value: `${dateWords(release.year, release.month, release.day)} · ${dayWords(release.daysAway)}`,
    },
  ];

  const season = rewards?.season;
  if (season && season.endsAt > 0 && season.endsAt * 1000 > nowMs) {
    const endsMs = season.endsAt * 1000;
    const ends = new Date(endsMs).toLocaleDateString(undefined, {
      weekday: 'short',
      day: 'numeric',
      month: 'short',
      timeZone: 'Europe/London',
    });
    const seasonDays = ukDaysUntil(nowMs, endsMs);
    if (seasonDays === release.daysAway && rows[0]) {
      // Seasons end on release day (both are the first Friday of the month),
      // so one line says both rather than the same date twice.
      rows[0] = {
        label: season.displayName
          ? `${t('news.updateAndSeasonEnd')} (${season.displayName})`
          : t('news.updateAndSeasonEnd'),
        value: rows[0].value,
      };
    } else {
      rows.push({
        label: season.displayName ? `${t('news.seasonEnds')} (${season.displayName})` : t('news.seasonEnds'),
        value: `${ends} · ${dayWords(seasonDays)}`,
      });
    }
  }

  const from = mm?.busyFrom ?? -1;
  const to = mm?.busyTo ?? -1;
  if (from >= 0 && to >= 0) {
    const state = busyWindowState(nowMs, from, to);
    const range = t('news.busyRange').replace('{from}', hourLabel(from)).replace('{to}', hourLabel(to));
    const hours = Math.floor(state.minutesAway / 60);
    const minutes = state.minutesAway % 60;
    const when = state.busyNow
      ? t('news.busyNow')
      : t('news.busyIn').replace(
          '{time}',
          hours > 0
            ? `${hours}${t('time.hoursShort')} ${minutes}${t('time.minutesShort')}`
            : `${minutes}${t('time.minutesShort')}`,
        );
    rows.push({ label: t('news.busiest'), value: `${range} · ${when}` });
  }

  if (fairPlay) {
    rows.push({
      label: t('news.fairPlay'),
      value: t('news.banned')
        .replace('{n}', String(fairPlay.bannedLast30Days))
        .replace('{total}', String(fairPlay.bannedTotal)),
    });
  }

  return (
    <div className="news__coming">
      <p className="overline news__coming-title">{t('news.comingUp')}</p>
      <dl className="news__coming-list">
        {rows.map((row) => (
          <div className="news__coming-row" key={row.label}>
            <dt>{row.label}</dt>
            <dd>{row.value}</dd>
          </div>
        ))}
      </dl>
    </div>
  );
}

// The news card.
export function NewsPanel({ status }: { status: BridgeStatus }) {
  const t = useT();
  const { news } = useNews(status);

  if (status !== 'ready') return null;

  const items: NewsItem[] = news?.items ?? [];

  return (
    <Panel title={t('ply.news.title')} subtitle={t('ply.news.subtitle')}>
      <ComingUp status={status} />
      {/* Articles only when there are some (28 Sep 2026). The "Nothing new"
          line and the feed's reason under it were taken out: Coming up above
          is what this panel is for, and an empty line under it was noise. */}
      {items.length > 0 && (
        <ul className="news">
          {items.map((item, index) => (
            <li className="news__item" key={item.id || `${item.title}:${index}`}>
              <div className="news__head">
                <span className="news__title">{item.title}</span>
                {item.publishedAt > 0 && (
                  <span className="overline news__date">{publishedLabel(item.publishedAt)}</span>
                )}
              </div>
              {item.summary && <p className="news__summary">{item.summary}</p>}
              {/* Only where the article HAS a page. A "read more" that goes
                  nowhere is worse than a summary that simply ends. */}
              {item.url !== '' && (
                <button
                  type="button"
                  className="news__more"
                  onClick={() => openArticle(item.url)}
                >
                  {t('ply.news.readMore')}
                </button>
              )}
            </li>
          ))}
        </ul>
      )}
    </Panel>
  );
}
