// The Stats page. Its body is also used on profiles.

import { useCallback, useEffect, useMemo, useRef, useState } from 'react';

import { Avatar } from '../components/Avatar';
import { Button } from '../components/Button';
import { MetricRows } from '../components/MatchAnalysis';
import { MATCH_RESULT_EVENT } from '../components/AfterMatch';
import { MatchRow } from '../components/MatchRow';
import { Panel } from '../components/Panel';
import { ProfileStatsSection } from '../components/ProfileStats';
import { ALL_SEASONS, SeasonSelect } from '../components/SeasonSelect';
import { FormPanel, GainsPanel, GradeKey, PlaystylePanel, SidesPanel, TimingsPanel } from '../components/StatsCharts';
import {
  BuyRoundsPanel,
  HabitsPanel,
  PeoplePanels,
  RecordsPanel,
  SpotsPanel,
  TurnPanel,
  WeaponsPanel,
  WhenPanel,
} from '../components/StatsMore';
import { SkillCard, SkillRadarPanel } from '../components/SkillRatings';
import { EntriesTradesCareer } from '../components/EntriesTrades';
import { bridge } from '../bridge/bridge';
import { useProfile } from '../bridge/useBridge';
import type { BridgeStatus, PlayerMatch, SeasonStats, StatsMode } from '../bridge/types';
import { StatsModeSwitch } from '../components/StatsModeSwitch';
import { MembersLock } from '../components/MembersLock';
import { MyRoleBox } from '../components/MyRolePanel';
import { COACHING_SEEN_EVENT, SundayCoaching } from '../components/SundayCoaching';
import { inStatsMode, rememberStatsMode, storedStatsMode } from '../statsMode';
import {
  AIM_METRICS,
  ALL_METRICS,
  DUEL_METRICS,
  OVERALL_METRICS,
  PLAIN_FIGURES,
  UTILITY_METRICS,
  beats,
  communityAverages,
  formatMetric,
  grade,
  gradeClass,
  rankLetter,
  skillRatings,
  standing,
  trend,
} from '../analysis';
import type { Grade, Perks, SkillId } from '../analysis';
import type { MetricDef, PlayerAnalysisResult } from '../analysis';
import type { MessageKey } from '../i18n/catalog';
import { useT } from '../i18n/i18n';
import { mapTitle } from '../radar';
import { tierClass } from '../rankTier';
import {
  YEAR_2026,
  YEAR_2026_FROM,
  YEAR_2026_TO,
  seasonNameT,
  seasonNumberForTimestamp,
  seasonStatsScope,
  seasonWindowForNumber,
} from '../season';
import '../components/MatchAnalysis.css';
import '../components/PlayAnalysis.css';
import '../components/StatsMore.css';
// The rank chip and the "show all" row are styled with the profile page.
import './Profile.css';
import './Stats.css';

/**
 * The Stats page (4 Oct 2026): everything the launcher knows about how the
 * signed-in player plays, in one place, under Friends in the menu.
 *
 * NINE TABS ACROSS THE TOP (5 Oct 2026). The page used to be one long scroll
 * of everything; each tab now holds one subject, so nobody has to dig:
 *
 *   Overview            the headline figures, the skill ratings graph (aim,
 *                       utility, positioning, trading, opening duels and
 *                       clutches, each out of 100 where 100 is pro level),
 *                       what to work on and what they already do well;
 *   Aim                 the aim rating in full, every aim figure, weapons;
 *   Utility             the utility rating in full, every grenade figure;
 *   Duels and trading   trading, opening duels and clutches;
 *   Positioning         the positioning rating, best and worst spots;
 *   Playstyle           AWPer, entry, lurker, anchor or support; when in the
 *                       round they fight; T side against CT side;
 *   Rounds and maps     rounds by what the team bought, and map by map;
 *   Progress            form, skill rating over time, gains, records;
 *   Matches             the match history (pressing a match opens it), and
 *                       teammates and rivals.
 *
 * MY STATS / SEARCH at the very top: SEARCH finds another player by their
 * username and shows this same page for them.
 *
 * RANK OR EVERYONE: every figure is measured either against the players of
 * the same rank letter (A, B, C, D or E) or against the whole community. The
 * rank is the default, because an A rank player measured against everybody
 * is mostly being measured against D rank players and learns nothing from
 * it. The host sends both sets of averages; the switch only picks one.
 *
 * 5V5 OR WINGMAN (14 Nov 2026). The two are never added together on this
 * page. 5v5 is competitive, the League and the cups; Wingman is
 * Wingman only. The switch picks the maps, the totals, the match list, the
 * skill rating shown (Wingman has its own) and who the figures are measured
 * against (Wingman players, by their Wingman rank). Remembered between visits.
 *
 * ONE SEASON PICKER drives the whole page. "All seasons" shows the last 20
 * analysed maps and the lifetime totals; a season shows that season's maps
 * only. The skill rating is never shown while the player is in placements:
 * the host withholds it and this page only prints what the host sent.
 */

/** Matches shown before the list is unfolded. */
const RECENT_MATCHES = 10;
/** How many of the community's analysed maps there must be before advice is given. */
const COMMUNITY_MAPS_FOR_ADVICE = 10;

type Section =
  | 'overview'
  | 'aim'
  | 'utility'
  | 'duels'
  | 'position'
  | 'style'
  | 'rounds'
  | 'progress'
  | 'matches'
  | 'coaching';
const SECTIONS: Array<{ id: Section; label: MessageKey }> = [
  { id: 'overview', label: 'an.tab.overview' },
  { id: 'aim', label: 'an.tab.aim' },
  { id: 'utility', label: 'an.tab.utility' },
  { id: 'duels', label: 'st.sec.duels' },
  { id: 'position', label: 'st.sec.position' },
  { id: 'style', label: 'st.sec.style' },
  { id: 'rounds', label: 'st.sec.rounds' },
  { id: 'progress', label: 'st.sec.progress' },
  { id: 'matches', label: 'st.sec.matches' },
  // 22 Dec 2026: the Sunday coaching session, on the player's own page only,
  // and only when the host has it switched on. The host decides who gets it.
  { id: 'coaching', label: 'st.sec.coaching' },
];
/**
 * 19 Nov 2026, free and paid limits: the tabs every player gets. The rest
 * come with a membership when the owners have the Stats page locked.
 */
const FREE_SECTIONS: ReadonlySet<Section> = new Set(['overview', 'matches', 'coaching']);
/** The tabs that work without any analysed match (they read the scored matches). */
const NO_ANALYSIS_NEEDED: ReadonlySet<Section> = new Set(['overview', 'progress', 'matches', 'coaching']);
/** Which tab explains each skill rating. */
const SKILL_SECTION: Record<SkillId, Section> = {
  aim: 'aim',
  utility: 'utility',
  position: 'position',
  trading: 'duels',
  opening: 'duels',
  clutch: 'duels',
};
/** The headshot share sits with the aim figures. */
const AIM_ROWS: MetricDef[] = [...OVERALL_METRICS.filter((metric) => metric.key === 'headshotPct'), ...AIM_METRICS];

/** What the figures are measured against. Remembered between visits. */
type Compare = 'rank' | 'community';
const COMPARE_KEY = 'cs.stats.compare';
function storedCompare(): Compare {
  try {
    return window.localStorage.getItem(COMPARE_KEY) === 'community' ? 'community' : 'rank';
  } catch {
    return 'rank';
  }
}

/** The figures that have a pointer written for them (st.tip.<key>). */
const TIP_KEYS = new Set([
  'adr', 'headshotPct', 'survivedPct', 'accuracy', 'spottedAccuracy', 'headAccuracy', 'sprayAccuracy',
  'counterStrafe', 'reactionMs', 'crosshairDegrees', 'enemiesPerFlash', 'teamPerFlash', 'damagePerHe',
  'utilityAdr', 'unusedUtility', 'openingWinPct', 'tradeKillPct', 'tradedDeathPct', 'clutchWinPct',
]);

/** The four headline figures taken from the analysis. */
const HEADLINE: MetricDef[] = OVERALL_METRICS.filter((metric) =>
  ['rating', 'adr', 'kast', 'headshotPct'].includes(metric.key),
);

function Tile({
  label,
  hint,
  value,
  note,
  share,
  tone,
  moved,
}: {
  label: string;
  /** The label in full words, on hover, when the label is short ("K/D"). */
  hint?: string;
  value: string;
  note?: string;
  /** 0 to 100: the share of players this figure beats, when known. */
  share?: number | null;
  /** Green for good, blue for alright, red for poor. */
  tone?: Grade | null;
  /** How the figure has moved over the newest maps: the text, and which way. */
  moved?: { text: string; way: 'up' | 'down' | 'level' } | null;
}) {
  return (
    <div className={`statspage__tile${tone ? ` statspage__tile--${tone}` : ''}`}>
      <p className="overline statspage__tile-label" title={hint}>
        {label}
      </p>
      <p className={`statspage__tile-value${gradeClass(tone ?? null)}`}>{value}</p>
      {typeof share === 'number' && (
        <span className="statspage__meter" aria-hidden="true">
          <span className="statspage__meter-fill" style={{ width: `${Math.max(2, Math.min(share, 100))}%` }} />
        </span>
      )}
      {note && <p className="statspage__tile-note">{note}</p>}
      {moved && (
        <p
          className={`statspage__tile-moved ${
            moved.way === 'up' ? 'grade--good' : moved.way === 'down' ? 'grade--bad' : 'grade--ok'
          }`}
        >
          {moved.way === 'up' ? '▲ ' : moved.way === 'down' ? '▼ ' : ''}
          {moved.text}
        </p>
      )}
    </div>
  );
}

/**
 * The page: MY STATS or SEARCH at the top, then the stats of whoever that
 * leaves on screen.
 */
export function Stats({ status }: { status: BridgeStatus }) {
  const t = useT();
  const [view, setView] = useState<'mine' | 'search'>('mine');
  const [query, setQuery] = useState('');
  const [results, setResults] = useState<PlayerMatch[] | null>(null);
  const [searching, setSearching] = useState(false);
  const [notice, setNotice] = useState<string | null>(null);
  const [target, setTarget] = useState<PlayerMatch | null>(null);
  const tRef = useRef(t);
  tRef.current = t;
  // A slower earlier search must not overwrite a newer one's results.
  const latestQuery = useRef(query);
  latestQuery.current = query;

  // Finds players.
  const runSearch = useCallback((text: string) => {
    const trimmed = text.trim();
    if (!trimmed) {
      setResults(null);
      return;
    }
    setSearching(true);
    setNotice(null);
    bridge
      .invoke('friends/search', { query: trimmed })
      .then((result) => {
        if (latestQuery.current.trim() !== trimmed) return;
        setResults(result.players);
        setNotice(result.players.length === 0 ? tRef.current('soc.friends.noMatch') : null);
      })
      .catch((reason: unknown) => {
        if (latestQuery.current.trim() !== trimmed) return;
        setResults(null);
        setNotice(reason instanceof Error ? reason.message : String(reason));
      })
      .finally(() => {
        if (latestQuery.current.trim() === trimmed) setSearching(false);
      });
  }, []);

  // Suggestions as the name is typed, a moment after the last key.
  useEffect(() => {
    const trimmed = query.trim();
    if (view !== 'search' || status !== 'ready' || trimmed.length < 2) {
      if (trimmed.length < 2) {
        setResults(null);
        // 7 Oct 2026: a search still on its way when the box was emptied is
        // ignored when it answers, so nothing ever switched "Searching..."
        // back off and the button stayed stuck on it.
        setSearching(false);
      }
      return;
    }
    const timer = window.setTimeout(() => runSearch(trimmed), 350);
    return () => window.clearTimeout(timer);
  }, [query, view, status, runSearch]);

  return (
    <div className="statspage">
      <div className="tabs statspage__views" role="tablist">
        {(['mine', 'search'] as const).map((id) => (
          <button
            key={id}
            type="button"
            role="tab"
            aria-selected={view === id}
            className={`tab${view === id ? ' tab--current' : ''}`}
            onClick={() => setView(id)}
          >
            {t(id === 'mine' ? 'st.tab.mine' : 'st.tab.search')}
          </button>
        ))}
      </div>

      {view === 'search' && (
        <Panel title={t('st.search.title')} subtitle={t('st.search.subtitle')}>
          <form
            className="statspage__search"
            onSubmit={(event) => {
              event.preventDefault();
              runSearch(query);
            }}
          >
            <input
              className="field"
              type="text"
              value={query}
              placeholder={t('soc.friends.usernamePlaceholder')}
              spellCheck={false}
              autoComplete="off"
              autoFocus
              onChange={(event) => setQuery(event.target.value)}
            />
            <Button type="submit" variant="primary" disabled={status !== 'ready' || searching || !query.trim()}>
              {searching ? t('soc.friends.searching') : t('soc.friends.search')}
            </Button>
          </form>
          {notice && <p className="notice">{notice}</p>}
          {results !== null && results.length > 0 && (
            <ul className="rows statspage__results">
              {results.map((player) => (
                <li className="row" key={player.steamId}>
                  <Avatar steamId={player.steamId} persona={player.persona} tone="secondary" />
                  <div className="row__text">
                    <span className="row__name">{player.persona}</span>
                  </div>
                  <div className="row__actions">
                    <Button
                      variant={target?.steamId === player.steamId ? 'primary' : 'secondary'}
                      onClick={() => {
                        setTarget(player);
                        setResults(null);
                        setNotice(null);
                      }}
                    >
                      {t('st.search.view')}
                    </Button>
                  </div>
                </li>
              ))}
            </ul>
          )}
        </Panel>
      )}

      {view === 'mine' && <StatsBody key="mine" status={status} steamId="" name="" />}
      {view === 'search' && target && (
        <StatsBody key={target.steamId} status={status} steamId={target.steamId} name={target.persona} />
      )}
    </div>
  );
}

/**
 * One player's stats. `steamId` '' is the signed-in player.
 *
 */
export function StatsBody({ status, steamId, name }: { status: BridgeStatus; steamId: string; name: string }) {
  const t = useT();
  // '' is the signed-in player, as on their own profile.
  // 7 Oct 2026: this page shows nothing from the backpack, so it no longer
  // re-reads the whole profile (the launcher's heaviest read) on every unbox
  // and drop. It reads again when a match result arrives instead, which is
  // when these figures actually move.
  const { profile, loading, error, refresh } = useProfile(status, steamId, false);
  useEffect(() => {
    window.addEventListener(MATCH_RESULT_EVENT, refresh);
    return () => window.removeEventListener(MATCH_RESULT_EVENT, refresh);
  }, [refresh]);
  const [compare, setCompare] = useState<Compare>(storedCompare);
  const pickCompare = (next: Compare) => {
    setCompare(next);
    try {
      window.localStorage.setItem(COMPARE_KEY, next);
    } catch {
      /* Not remembered this time; the switch still works. */
    }
  };
  const [mode, setMode] = useState<StatsMode>(storedStatsMode);
  const pickMode = (next: StatsMode) => {
    setMode(next);
    setAllMatches(false);
    rememberStatsMode(next);
  };
  const [season, setSeason] = useState<number>(ALL_SEASONS);
  const [section, setSection] = useState<Section>('overview');
  // The Sunday session (22 Dec 2026): is it switched on, and is one unread?
  // Own page only; never on a phone whose host has no coach route.
  const [coaching, setCoaching] = useState<{ enabled: boolean; unread: boolean }>({ enabled: false, unread: false });
  useEffect(() => {
    if (steamId || (typeof document !== 'undefined' && document.documentElement.dataset.coach === 'no')) return undefined;
    let cancelled = false;
    bridge
      .invoke('profile/coaching', { peek: true })
      .then((answer) => {
        if (!cancelled) setCoaching({ enabled: answer.enabled === true, unread: answer.unread === true });
      })
      .catch(() => undefined);
    const seen = () => setCoaching((now) => ({ ...now, unread: false }));
    window.addEventListener(COACHING_SEEN_EVENT, seen);
    return () => {
      cancelled = true;
      window.removeEventListener(COACHING_SEEN_EVENT, seen);
    };
  }, [steamId]);
  const sections = SECTIONS.filter((entry) => entry.id !== 'coaching' || (!steamId && coaching.enabled));
  // 19 Nov 2026: whether the deeper tabs are locked for the viewer.
  const [perks, setPerks] = useState<Perks | null>(null);
  useEffect(() => {
    let cancelled = false;
    bridge
      .invoke('profile/perks')
      .then((answer) => {
        if (!cancelled) setPerks(answer);
      })
      .catch(() => undefined);
    return () => {
      cancelled = true;
    };
  }, [status]);
  const statsLocked = perks?.limits?.stats === true;
  const sectionLocked = (id: Section) => statsLocked && !FREE_SECTIONS.has(id);
  // What is drawn under the tabs: the section, or the members card.
  const view: Section | 'locked' = sectionLocked(section) ? 'locked' : section;
  const [allMatches, setAllMatches] = useState(false);
  const [analysis, setAnalysis] = useState<PlayerAnalysisResult | null>(null);
  const [analysisLoading, setAnalysisLoading] = useState(false);
  // The chosen mode's totals and newest maps, for the chosen season (or all
  // of them). Read again when a match result arrives, like the profile.
  const [modeHistory, setModeHistory] = useState<SeasonStats | null>(null);
  const [historyLoading, setHistoryLoading] = useState(false);
  const [resultsSeen, setResultsSeen] = useState(0);
  useEffect(() => {
    const bump = () => setResultsSeen((count) => count + 1);
    window.addEventListener(MATCH_RESULT_EVENT, bump);
    return () => window.removeEventListener(MATCH_RESULT_EVENT, bump);
  }, []);

  useEffect(() => {
    if (status !== 'ready') return;
    let cancelled = false;
    setAnalysisLoading(true);
    setAnalysis(null);
    const window =
      season === YEAR_2026
        ? { startsAt: YEAR_2026_FROM, endsAt: YEAR_2026_TO }
        : season > 0
          ? seasonWindowForNumber(season)
          : null;
    bridge
      .invoke('profile/analysis', {
        ...(steamId ? { steamId } : {}),
        ...(window ? { from: window.startsAt, to: window.endsAt } : {}),
        mode,
      })
      .then((answer) => {
        // A host older than the switch sends every map together; showing
        // that under one mode's name would be wrong, so it is treated as
        // nothing analysed yet.
        if (!cancelled) setAnalysis(answer.mode === mode ? answer : null);
      })
      .catch(() => {
        if (!cancelled) setAnalysis(null);
      })
      .finally(() => {
        if (!cancelled) setAnalysisLoading(false);
      });
    return () => {
      cancelled = true;
    };
  }, [status, season, steamId, mode, resultsSeen]);

  useEffect(() => {
    if (status !== 'ready') return;
    let cancelled = false;
    setHistoryLoading(true);
    setModeHistory(null);
    bridge
      .invoke('elo/season-stats', { steamId, ...seasonStatsScope(season), mode })
      .then((answer) => {
        if (!cancelled) setModeHistory(answer);
      })
      .catch(() => {
        if (!cancelled) setModeHistory(null);
      })
      .finally(() => {
        if (!cancelled) setHistoryLoading(false);
      });
    return () => {
      cancelled = true;
    };
  }, [status, season, steamId, mode, resultsSeen]);

  // The chosen mode's maps: the mode's own list when it has arrived, the
  // profile's newest maps of that mode until then. Filtered by mode either
  // way, so a mixed list can never show under one mode's name.
  const rows = useMemo(
    () => (modeHistory?.rows ?? profile?.matches.rows ?? []).filter((row) => inStatsMode(row, mode)),
    [modeHistory, profile, mode],
  );
  const seasonRows = useMemo(
    () =>
      season === ALL_SEASONS
        ? rows
        : season === YEAR_2026
          ? rows.filter((row) => row.timestamp >= YEAR_2026_FROM && row.timestamp < YEAR_2026_TO)
          : rows.filter((row) => seasonNumberForTimestamp(row.timestamp) === season),
    [rows, season],
  );

  if (status !== 'ready') {
    return (
      <Panel title={t('st.title')}>
        <div className="empty-state">
          <p className="overline empty-state__title">{t('prf.notConnected')}</p>
          <p className="empty-state__detail">{t('prf.notConnectedDetail')}</p>
        </div>
      </Panel>
    );
  }
  if (profile === null) {
    return (
      <Panel title={t('st.title')}>
        <p className="empty-state__detail">{error ?? t('common.loading')}</p>
      </Panel>
    );
  }

  const elo = profile.elo;
  const wingmanMode = mode === 'wingman';
  // Only the chosen mode's totals: never every map added together.
  const totals = modeHistory?.stats;
  const currentSeason = seasonNumberForTimestamp(Math.floor(Date.now() / 1000));
  const modeName = t(wingmanMode ? 'st.mode.wingman' : 'st.mode.5v5');
  const scope = `${modeName} · ${season === ALL_SEASONS ? t('prf.stats.allSeasons') : seasonNameT(season, t)}`;

  /* --- The skill rating ----------------------------------------------------
   * Now, or how a past season finished. Never during placements: the host
   * sends no rating then, and a past season that was only placement matches
   * has no rated rows to read one from. */
  //
  // 14 Nov 2026: the rating of the chosen mode. Wingman has its own rating
  // and its own placements; the 5v5 rating is the competitive one (league
  // and cup maps move no rating).
  const showingNow = season === ALL_SEASONS || season === YEAR_2026 || season === currentSeason;
  const ratedRows = seasonRows.filter(
    (row) =>
      (wingmanMode ? row.mode === 'wingman' : row.mode !== 'wingman' && row.mode !== 'league' && row.mode !== 'cup') &&
      !row.placement &&
      typeof row.eloAfter === 'number',
  );
  const ladder = wingmanMode
    ? elo.known && elo.wingman
      ? {
          visible: elo.wingman.ratingVisible === true && typeof elo.wingman.skillRating === 'number',
          rating: elo.wingman.skillRating,
          tier: elo.wingman.rankTier,
          played: elo.wingman.placementsPlayed,
          required: elo.wingman.placementsRequired,
        }
      : null
    : elo.known
      ? {
          visible: elo.ratingVisible === true && typeof elo.skillRating === 'number',
          rating: elo.skillRating,
          tier: elo.rankTier,
          played: elo.placementsPlayed,
          required: elo.placementsRequired,
        }
      : null;
  const nowVisible = ladder !== null && ladder.visible;
  const finish = ratedRows.length > 0 ? (ratedRows[0]!.eloAfter as number) : null;
  const best = ratedRows.length > 0 ? Math.max(...ratedRows.map((row) => row.eloAfter as number)) : null;
  const rating = showingNow ? (nowVisible ? (ladder!.rating as number) : null) : finish;
  const tier = showingNow && nowVisible ? (ladder!.tier ?? '') : '';
  const inPlacements = showingNow && ladder !== null && !nowVisible;

  /* --- The analysis ------------------------------------------------------- */
  const hasAnalysis = analysis?.ok === true && (analysis.maps ?? 0) > 0 && analysis.you !== undefined;
  const you = analysis?.you ?? {};
  // Who the figures are measured against: the player's own rank letter when
  // asked for and when enough of that rank's maps have been analysed,
  // otherwise everybody. Everything below reads `community` and `deciles`,
  // so the whole page follows the one switch.
  const rankTier = rankLetter(analysis?.rank);
  const rankMaps = communityAverages(analysis?.rank).maps ?? 0;
  const rankReady = rankTier !== '' && rankMaps >= COMMUNITY_MAPS_FOR_ADVICE;
  const againstRank = compare === 'rank' && rankReady;
  const pool = againstRank ? analysis?.rank : analysis?.community;
  const community = communityAverages(pool);
  const deciles = pool?.deciles;
  const poolStyle = againstRank ? analysis?.rankStyle : analysis?.communityStyle;
  const poolLabel = againstRank ? t('st.cmp.rankAvg').replace('{tier}', rankTier) : t('an.community');
  const whoLabel = steamId ? name : t('st.you');
  const byMap = analysis?.byMap ?? [];
  const enoughCommunity = (community.maps ?? 0) >= COMMUNITY_MAPS_FOR_ADVICE;

  // Furthest behind the community first. Rating, round swing and KAST are the
  // sum of everything else, so they are never advice.
  const ranked = ALL_METRICS.filter(
    (metric) => metric.key !== 'rating' && metric.key !== 'swing' && metric.key !== 'kast' && !PLAIN_FIGURES.has(metric.key),
  )
    .map((metric) => ({ metric, lead: standing(metric, you[metric.key], community[metric.key]) }))
    .filter((entry): entry is { metric: MetricDef; lead: number } => entry.lead !== null)
    .sort((a, b) => a.lead - b.lead);
  const pointers = ranked.filter((entry) => entry.lead < -0.05 && TIP_KEYS.has(entry.metric.key)).slice(0, 3);
  const strengths = ranked
    .filter((entry) => entry.lead > 0.05)
    .slice(-3)
    .reverse();
  const share = (lead: number) => `${Math.round(Math.min(Math.abs(lead), 9.99) * 100)}%`;

  const games = totals ? totals.wins + totals.losses : 0;
  const winRate = totals && games > 0 ? `${Math.round((totals.wins * 100) / games)}%` : '—';
  const kd = totals && (totals.deaths ?? 0) > 0 ? ((totals.kills ?? 0) / (totals.deaths ?? 1)).toFixed(2) : '—';
  const shownRows = allMatches ? seasonRows : seasonRows.slice(0, RECENT_MATCHES);

  // The skill ratings out of 100: the player's, and the same six for whoever
  // they are measured against (only once that group has enough maps).
  const ratings = skillRatings(you, analysis?.style);
  const poolCounts = (poolStyle?.maps ?? 0) >= COMMUNITY_MAPS_FOR_ADVICE ? poolStyle : undefined;
  const poolRatings = poolCounts ? skillRatings(community, poolCounts) : undefined;
  const ratingOf = (id: SkillId) => ratings.find((rating) => rating.id === id);
  const poolRatingOf = (id: SkillId) => poolRatings?.find((rating) => rating.id === id);
  const card = (id: SkillId) => <SkillCard rating={ratingOf(id)} other={poolRatingOf(id)} othersLabel={poolLabel} />;
  const figures = (metrics: MetricDef[]) => (
    <Panel title={t('st.fig.title')} subtitle={poolLabel}>
      <MetricRows metrics={metrics} values={you} compare={community} compareLabel={poolLabel} deciles={deciles} />
    </Panel>
  );
  const pooled = { style: analysis?.style, pool: poolCounts, poolLabel };
  const show = hasAnalysis || NO_ANALYSIS_NEEDED.has(section);

  const nothingYet = (
    <div className="empty-state statspage__empty">
      <p className="overline empty-state__title">
        {analysisLoading ? t('common.loading') : season === ALL_SEASONS ? t('st.none.title') : t('st.none.season')}
      </p>
      {!analysisLoading && <p className="empty-state__detail">{t('st.none.detail')}</p>}
    </div>
  );

  return (
    <>
      <Panel
        title={steamId ? t('st.titleOf').replace('{name}', name) : t('st.title')}
        subtitle={
          hasAnalysis
            ? t('st.subtitle').replace('{scope}', scope).replace('{n}', String(analysis?.maps ?? 0))
            : scope
        }
        actions={
          <div className="statspage__scope">
            <StatsModeSwitch value={mode} onChange={pickMode} />
            <SeasonSelect
              label={t('prf.season')}
              seasons={profile.matches.seasons ?? []}
              value={season}
              onChange={(next) => {
                setSeason(next);
                setAllMatches(false);
              }}
              allLabel={t('prf.stats.allSeasons')}
              withYear
            />
          </div>
        }
      >
        <div className="tabs statspage__sections" role="tablist">
          {sections.map((entry) => (
            <button
              key={entry.id}
              type="button"
              role="tab"
              aria-selected={section === entry.id}
              className={`tab${section === entry.id ? ' tab--current' : ''}${sectionLocked(entry.id) ? ' tab--locked' : ''}`}
              onClick={() => setSection(entry.id)}
            >
              {t(entry.label)}
              {entry.id === 'coaching' && coaching.unread && (
                <span className="statspage__dot" aria-label={t('sun.new')} />
              )}
              {sectionLocked(entry.id) && (
                <svg className="statspage__lock" viewBox="0 0 24 24" width="10" height="10" fill="none" stroke="currentColor" strokeWidth="2.4" strokeLinecap="round" strokeLinejoin="round" aria-label={t('lock.members')}>
                  <rect x="5" y="11" width="14" height="10" rx="2" />
                  <path d="M8 11V8a4 4 0 0 1 8 0v3" />
                </svg>
              )}
            </button>
          ))}
        </div>

        {hasAnalysis && (
          <div className="statspage__compare">
            <span className="overline">{t('st.cmp.label')}</span>
            <div className="tabs statspage__compare-tabs" role="tablist" aria-label={t('st.cmp.label')}>
              <button
                type="button"
                role="tab"
                aria-selected={againstRank}
                disabled={!rankReady}
                className={`tab${againstRank ? ' tab--current' : ''}`}
                onClick={() => pickCompare('rank')}
              >
                {rankTier !== '' ? t('st.cmp.rank').replace('{tier}', rankTier) : t('st.cmp.rankNone')}
              </button>
              <button
                type="button"
                role="tab"
                aria-selected={!againstRank}
                className={`tab${!againstRank ? ' tab--current' : ''}`}
                onClick={() => pickCompare('community')}
              >
                {t('st.cmp.community')}
              </button>
            </div>
            {!rankReady && (
              <span className="statspage__compare-note">
                {rankTier === '' ? t('st.cmp.placing') : t('st.cmp.few').replace('{tier}', rankTier)}
              </span>
            )}
            <span className="statspage__compare-key">
              <GradeKey />
            </span>
          </div>
        )}
      </Panel>

      {!show && <Panel>{nothingYet}</Panel>}

      {/* 19 Nov 2026: a locked tab shows what it holds and the Shop button. */}
      {view === 'locked' && (
        <MembersLock title={t('lock.stats.title')} text={t('lock.stats.text')} />
      )}

      {/* --- Overview: the headline, the skill ratings, what to work on. --- */}
      {view === 'overview' && (
        <>
          <Panel>
            {/* The skill rating as a strip across the top, the six figures in
                rows of three under it (8 Oct 2026). Beside the figures, the
                rating box stood mostly empty while the figures' notes wrapped
                over three lines each. */}
            <div className="statspage__top">
              <div className="statspage__rating">
                <div className="statspage__rating-main">
                  <p className="overline">{showingNow ? t('prf.stats.skillRating') : t('st.rating.finish')}</p>
                  {rating !== null ? (
                    <p className="statspage__rating-value">
                      {rating.toLocaleString()}
                      <span className="overline statspage__rating-unit">SR</span>
                    </p>
                  ) : (
                    <p className="statspage__rating-none">
                      {inPlacements
                        ? t('prf.placements')
                            .replace('{played}', String(ladder?.played ?? 0))
                            .replace('{required}', String(ladder?.required ?? 10))
                        : !showingNow && seasonRows.length > 0
                          ? t('match.placement')
                          : '—'}
                    </p>
                  )}
                </div>
                {tier !== '' && <span className={`identity__rank ${tierClass(tier)}`}>{tier}</span>}
                <div className="statspage__rating-notes">
                  {inPlacements && <p className="statspage__tile-note">{t('st.rating.hidden')}</p>}
                  {!showingNow && best !== null && (
                    <p className="statspage__tile-note">{t('st.rating.best').replace('{n}', best.toLocaleString())}</p>
                  )}
                </div>
              </div>

              <div className="statspage__tiles">
                {HEADLINE.map((metric) => {
                  const beaten = beats(metric, you[metric.key], deciles);
                  // The newest maps against the ones before them.
                  const change = hasAnalysis ? trend(analysis?.recent, metric.key) : null;
                  const still = change !== null && Math.abs(change.change) < 0.5 * 10 ** -metric.digits;
                  return (
                    <Tile
                      key={metric.key}
                      label={t(metric.label)}
                      value={hasAnalysis ? formatMetric(metric, you[metric.key]) : '—'}
                      share={hasAnalysis ? beaten : null}
                      tone={hasAnalysis ? grade(metric, you[metric.key], deciles, community[metric.key]) : null}
                      moved={
                        change === null
                          ? null
                          : {
                              way: still ? 'level' : change.change > 0 ? 'up' : 'down',
                              text: t('st.form.tile')
                                .replace(
                                  '{change}',
                                  `${change.change >= 0 ? '+' : '−'}${Math.abs(change.change).toFixed(metric.digits)}${metric.unit === '%' ? '%' : ''}`,
                                )
                                .replace('{n}', String(change.n)),
                            }
                      }
                      note={
                        !hasAnalysis
                          ? undefined
                          : beaten !== null
                            ? againstRank
                              ? t('st.cmp.beatsRank').replace('{n}', String(beaten)).replace('{tier}', rankTier)
                              : t('an.beats').replace('{n}', String(beaten))
                            : community[metric.key] !== undefined
                              ? `${poolLabel} ${formatMetric(metric, community[metric.key])}`
                              : undefined
                      }
                    />
                  );
                })}
                <Tile
                  label="K/D"
                  hint={t('st.kd.title')}
                  value={kd}
                  tone={kd === '—' ? null : Number(kd) >= 1.15 ? 'good' : Number(kd) < 0.85 ? 'bad' : 'ok'}
                  note={
                    totals
                      ? t('st.kd.note').replace('{k}', String(totals.kills ?? 0)).replace('{d}', String(totals.deaths ?? 0))
                      : undefined
                  }
                />
                <Tile
                  label={t('prf.stats.winRate')}
                  value={winRate}
                  tone={
                    !totals || games === 0
                      ? null
                      : totals.wins * 100 >= games * 55
                        ? 'good'
                        : totals.wins * 100 <= games * 45
                          ? 'bad'
                          : 'ok'
                  }
                  note={totals ? t('st.record').replace('{w}', String(totals.wins)).replace('{l}', String(totals.losses)) : undefined}
                />
              </div>
            </div>
            {!hasAnalysis && nothingYet}
          </Panel>

          {hasAnalysis && (
            <SkillRadarPanel
              ratings={ratings}
              others={poolRatings}
              whoLabel={whoLabel}
              othersLabel={poolLabel}
              onOpen={(id) => setSection(SKILL_SECTION[id])}
            />
          )}

          {hasAnalysis && (
            <div className="statspage__advice">
              <Panel title={t('st.tips.title')} subtitle={t(steamId ? 'st.tips.subtitleOf' : 'st.tips.subtitle')}>
                {!enoughCommunity ? (
                  <p className="empty-state__detail">{t('st.tips.needMore')}</p>
                ) : pointers.length === 0 ? (
                  <p className="empty-state__detail">{t('st.tips.none')}</p>
                ) : (
                  <ol className="statspage__tips">
                    {pointers.map(({ metric, lead }, index) => (
                      <li key={metric.key} className="statspage__tip">
                        <span className="statspage__tip-number" aria-hidden="true">{index + 1}</span>
                        <div>
                          <p className="statspage__tip-head">
                            <span>{t(metric.label)}</span>
                            <span className="grade--bad">{t('an.play.worse').replace('{n}', share(lead))}</span>
                          </p>
                          <p className="statspage__tip-figures">
                            {whoLabel} {formatMetric(metric, you[metric.key])} · {poolLabel}{' '}
                            {formatMetric(metric, community[metric.key])}
                          </p>
                          <p className="statspage__tip-text">{t(`st.tip.${metric.key}` as MessageKey)}</p>
                        </div>
                      </li>
                    ))}
                  </ol>
                )}
              </Panel>

              <Panel title={t('an.play.strengths')} subtitle={t(steamId ? 'st.strengths.subtitleOf' : 'st.strengths.subtitle')}>
                {!enoughCommunity ? (
                  <p className="empty-state__detail">{t('st.tips.needMore')}</p>
                ) : strengths.length === 0 ? (
                  <p className="empty-state__detail">{t('st.strengths.none')}</p>
                ) : (
                  <div className="statspage__strengths">
                    {strengths.map(({ metric, lead }) => (
                      <div key={metric.key} className="statspage__strength">
                        <p className="statspage__tip-head">
                          <span>{t(metric.label)}</span>
                          <span className="grade--good">{t('an.play.better').replace('{n}', share(lead))}</span>
                        </p>
                        <p className="statspage__tip-figures">
                          {whoLabel} {formatMetric(metric, you[metric.key])} · {poolLabel}{' '}
                          {formatMetric(metric, community[metric.key])}
                        </p>
                      </div>
                    ))}
                  </div>
                )}
              </Panel>
            </div>
          )}
        </>
      )}

      {/* --- Aim ----------------------------------------------------------- */}
      {view === 'aim' && hasAnalysis && (
        <div className="smore">
          {card('aim')}
          {figures(AIM_ROWS)}
          {/* One above the other, each the full width (8 Oct 2026): side by
              side, the weapons table had no room left for the weapon names. */}
          <HabitsPanel {...pooled} only={['firstBullet', 'ttk']} />
          <WeaponsPanel style={analysis?.style} />
        </div>
      )}

      {/* --- Utility ------------------------------------------------------- */}
      {view === 'utility' && hasAnalysis && (
        <div className="smore">
          {card('utility')}
          {figures(UTILITY_METRICS)}
          <HabitsPanel {...pooled} only={['flashHit', 'flashKill']} />
        </div>
      )}

      {/* --- Duels and trading --------------------------------------------- */}
      {view === 'duels' && hasAnalysis && (
        <div className="smore">
          <div className="skillcards">
            {card('trading')}
            {card('opening')}
            {card('clutch')}
          </div>
          {/* 2 Nov 2026: entries and trades for each side, the Leetify way. */}
          <EntriesTradesCareer {...pooled} />
          {figures(DUEL_METRICS)}
          <TurnPanel {...pooled} />
          <div className="smore__grid">
          </div>
        </div>
      )}

      {/* --- Positioning --------------------------------------------------- */}
      {view === 'position' && hasAnalysis && (
        <div className="smore">
          {card('position')}
          <div className="smore__grid">
            <SpotsPanel style={analysis?.style} />
            <HabitsPanel {...pooled} only={['distT', 'distCT']} />
          </div>
        </div>
      )}

      {/* --- Playstyle: what kind of player, and when in the round they fight. */}
      {view === 'style' && hasAnalysis && (
        <div className="smore">
          <div className="statspage__advice">
            {!steamId && <MyRoleBox mode={mode} />}
            <PlaystylePanel style={analysis?.style} community={poolStyle} />
            <TimingsPanel style={analysis?.style} community={poolStyle} />
          </div>
          <SidesPanel you={you} style={analysis?.style} />
        </div>
      )}

      {/* --- Rounds and maps ----------------------------------------------- */}
      {view === 'rounds' && hasAnalysis && (
        <div className="smore">
          <BuyRoundsPanel {...pooled} />
          <Panel title={season === ALL_SEASONS ? t('an.play.maps') : `${t('an.play.map')} · ${scope}`} className="smore__wide">
            {byMap.length === 0 ? (
              <p className="empty-state__detail">{t('st.spots.none')}</p>
            ) : (
              <div className="mdetail__scroll">
                <table className="stat-table smore__table">
                  <thead>
                    <tr>
                      <th className="overline">{t('an.play.map')}</th>
                      <th className="overline stat-table__num">{t('an.play.played')}</th>
                      <th className="overline stat-table__num">{t('an.play.won')}</th>
                      <th className="overline stat-table__num">{t('an.m.rating')}</th>
                      <th className="overline stat-table__num">ADR</th>
                      <th className="overline stat-table__num">{t('st.map.tRating')}</th>
                      <th className="overline stat-table__num">{t('st.map.ctRating')}</th>
                    </tr>
                  </thead>
                  <tbody>
                    {byMap.map((line) => (
                      <tr key={line.map}>
                        <td className="panalysis__map">{mapTitle(line.map)}</td>
                        <td className="stat-table__num">{line.played}</td>
                        <td
                          className={`stat-table__num${
                            line.played === 0
                              ? ''
                              : line.won * 100 >= line.played * 55
                                ? ' grade--good'
                                : line.won * 100 <= line.played * 45
                                  ? ' grade--bad'
                                  : ' grade--ok'
                          }`}
                        >
                          {line.played > 0 ? `${Math.round((line.won * 100) / line.played)}%` : '—'}
                        </td>
                        <td className={`stat-table__num${gradeClass(grade(HEADLINE[0]!, line.rating))}`}>
                          {line.rating !== undefined ? line.rating.toFixed(2) : '—'}
                        </td>
                        <td className={`stat-table__num${gradeClass(grade(HEADLINE[1]!, line.adr))}`}>
                          {line.adr !== undefined ? Math.round(line.adr) : '—'}
                        </td>
                        <td className={`stat-table__num${gradeClass(grade(HEADLINE[0]!, line.tRating))}`}>
                          {line.tRating !== undefined ? line.tRating.toFixed(2) : '—'}
                        </td>
                        <td className={`stat-table__num${gradeClass(grade(HEADLINE[0]!, line.ctRating))}`}>
                          {line.ctRating !== undefined ? line.ctRating.toFixed(2) : '—'}
                        </td>
                      </tr>
                    ))}
                  </tbody>
                </table>
              </div>
            )}
          </Panel>
          <HabitsPanel {...pooled} only={['unspent', 'ecoBroken']} />
        </div>
      )}

      {/* --- Progress: form, the skill rating over time, gains, records. --- */}
      {view === 'progress' && (
        <div className="smore">
          {hasAnalysis && <FormPanel recent={analysis?.recent ?? []} deciles={deciles} community={community} />}
          <div className="smore__grid">
            <ProfileStatsSection
              status={status}
              steamId={steamId}
              stats={totals}
              seasons={profile.matches.seasons ?? []}
              rows={rows}
              elo={profile.elo}
              loading={loading || historyLoading}
              season={season}
              ratingOnly
              mode={mode}
            />
            <GainsPanel rows={seasonRows} />
          </div>
          <div className="smore__grid">
            <RecordsPanel rows={seasonRows} recent={analysis?.recent ?? []} best={modeHistory?.best} />
            {hasAnalysis && <WhenPanel recent={analysis?.recent ?? []} />}
          </div>
        </div>
      )}

      {/* --- Coaching: the Sunday session (22 Dec 2026). ------------------- */}
      {view === 'coaching' && !steamId && coaching.enabled && <SundayCoaching />}

      {/* --- Matches: the history, then teammates and rivals. -------------- */}
      {view === 'matches' && (
        <div className="smore">
          <Panel
            title={t('st.matches.title')}
            subtitle={seasonRows.length > 0 ? t('st.matches.subtitle') : undefined}
          >
            {!profile.matches.known ? (
              <p className="empty-state__detail">
                {profile.matches.error ?? (loading ? t('prf.matches.loading') : t('prf.matches.unavailable'))}
              </p>
            ) : seasonRows.length === 0 && historyLoading ? (
              <p className="empty-state__detail">{t('prf.matches.loading')}</p>
            ) : seasonRows.length === 0 ? (
              <p className="empty-state__detail">{season === ALL_SEASONS ? t('prf.matches.none') : t('st.matches.noneSeason')}</p>
            ) : (
              <>
                <ul className="matches">
                  {shownRows.map((match) => (
                    <MatchRow key={match.matchId} match={match} />
                  ))}
                </ul>
                {seasonRows.length > RECENT_MATCHES && (
                  <div className="matches__more">
                    <Button onClick={() => setAllMatches((open) => !open)}>
                      {allMatches
                        ? t('prf.matches.showLast').replace('{n}', String(RECENT_MATCHES))
                        : t('prf.matches.showAll').replace('{n}', String(seasonRows.length))}
                    </Button>
                  </div>
                )}
              </>
            )}
          </Panel>
          {hasAnalysis && <PeoplePanels style={analysis?.style} people={analysis?.people} />}
        </div>
      )}
    </>
  );
}
