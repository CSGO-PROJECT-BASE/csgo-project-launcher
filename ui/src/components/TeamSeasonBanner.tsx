// The team season line.

import { useTeamSeasons } from '../bridge/useBridge';
import type { BridgeStatus, TeamSeason } from '../bridge/types';
import { useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import './TeamSeasonBanner.css';

interface TeamSeasonBannerProps {
  status: BridgeStatus;
}

function formatLocal(seconds: number): string {
  return new Date(seconds * 1000).toLocaleString(undefined, {
    weekday: 'short',
    day: 'numeric',
    month: 'short',
    hour: '2-digit',
    minute: '2-digit',
  });
}

/**
 * "82 days", "3 hours", "under an hour". Always read after "in" ("expires
 * in ..."), so the translations are written to follow that word.
 */
export function formatRemaining(seconds: number, t: (key: MessageKey) => string): string {
  if (seconds <= 0) return t('tm.remain.now');
  const days = Math.floor(seconds / 86400);
  if (days >= 2) return t('tm.remain.days').replace('{n}', String(days));
  const hours = Math.floor(seconds / 3600);
  if (hours === 1) return t('tm.remain.hours.one');
  if (hours > 1) return t('tm.remain.hours.other').replace('{n}', String(hours));
  return t('tm.remain.underHour');
}

export function seasonLine(season: TeamSeason | null, now: number, t: (key: MessageKey) => string): string {
  if (!season) return t('tm.banner.none');
  return t('tm.banner.line')
    .replace('{season}', season.name)
    .replace('{date}', formatLocal(season.endsAt))
    .replace('{remaining}', formatRemaining(season.endsAt - now, t));
}

/**
 * "1 January", in UTC like the season itself, so it is the same day for
 * everyone and the same as in the host's own sentence on the Play page.
 */
function formatStartDay(seconds: number): string {
  return new Date(seconds * 1000).toLocaleDateString(undefined, { day: 'numeric', month: 'long', timeZone: 'UTC' });
}

/**
 * One line at the top of every team page: which team season is running and
 * when it ends, in the viewer's local time. Shared so the Team, Major and
 * leaderboard pages agree about the calendar.
 */
export function TeamSeasonBanner({ status }: TeamSeasonBannerProps) {
  const t = useT();
  const { seasons } = useTeamSeasons(status);
  if (!seasons) return null;
  const now = Math.floor(Date.now() / 1000);
  const newLeague = seasons.newLeague;
  // 24 Dec 2026: a season that has ended while its last league matches are counted.
  const counting = seasons.seasons.find((season) => season.status === 'finished' && season.counting === true);
  return (
    <p className="team-season-banner">
      <span className="overline team-season-banner__label">{t('tm.banner.label')}</span>
      <span className="team-season-banner__text">{seasonLine(seasons.current, now, t)}</span>
      {counting && (
        <span className="team-season-banner__text">{t('lg.counting').replace('{season}', counting.name)}</span>
      )}
      {newLeague && now < newLeague.startsAt && (
        <span className="team-season-banner__text">
          {t('tm.banner.newLeague').replace('{date}', formatStartDay(newLeague.startsAt))}
        </span>
      )}
    </p>
  );
}
