import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import type { CSSProperties } from 'react';

import { Button } from './Button';
import { FIRST_MATCHES, FirstMatchesCard, PLAY_AGAIN_KEY } from './FirstMatches';
import { hasRounds } from '../firstMatchLines';
import { MatchDetail } from './MatchDetail';
import { ResultRow } from './ResultRow';
import { CountUp } from './CountUp';
import { RankProgressBar } from './RankProgressBar';
import { placementProgress, rankMove, rankProgress, type ModeProgress } from '../rankProgress';
import { bridge } from '../bridge/bridge';
import { useBridgeEvent, useMatchmaking, useParty } from '../bridge/useBridge';
import { useItemImages } from '../pages/inventoryImages';
import { mapImageUrl, mapThumbnailUrl } from '../assets';
import type { BridgeStatus, EloProfile, MatchDrop, RecentMatch } from '../bridge/types';
import type { PageId } from './Sidebar';
import { useT } from '../i18n/i18n';
import { bestGrade, dropSound, playGameSound } from '../gameSounds';
import { tierClass } from '../rankTier';
import './AfterMatch.css';

/**
 * The after-match screen (28 Sep 2026).
 *
 * A match used to end with nothing: the game kicked the player after thirty
 * seconds and the launcher looked exactly as it had before. This shows, once
 * per match, the result, the score, the player's own figures, what the
 * match did to their rating, the items that dropped to them, and any mission
 * rewards waiting -- with Play again one press away.
 *
 * HOW IT KNOWS A MATCH ENDED. By the newest row of the player's own match
 * history, not by the matchmaking phase. The phase says a lobby closed; only
 * a scored row says there is a result to show, and a row is also what is still
 * there if the launcher was closed when the match ended. The id of the last
 * row this screen has seen is kept on this PC, so each match is shown once.
 *
 *  - The first time this ever runs, the newest row is remembered and NOT
 *    shown: a player updating the launcher should not be greeted by a match
 *    from last week.
 *  - A row older than LATEST_SHOWN_SECONDS is never shown either, so signing
 *    in on a friend's PC does not bring up a match from the morning.
 *
 * WHEN IT READS. Once when the launcher is ready (a match that ended while it
 * was closed), and then only after this player's own live lobby closes: from
 * that moment the history is re-read, past the launcher's short cache, every
 * few seconds until a row scored after the lobby went live appears or
 * WAIT_FOR_RESULT_SECONDS pass. It deliberately does NOT follow mm.changed,
 * which fires every time anybody comes online or starts searching; this
 * screen is on every page of every launcher, and following that event made
 * every launcher ask the Elo host for its history on every such change.
 *
 * When a new result is found it also tells the rest of the page
 * (MATCH_RESULT_EVENT), so the Home page can refresh its figures once, then,
 * instead of on every matchmaking change.
 *
 * DROPS arrive from the game server as the match ends, often after the result
 * is scored. They are asked for when the screen opens and again every few
 * seconds for DROPS_WATCH_SECONDS, and whenever the inventory changes.
 */

const STORAGE_KEY = 'cs.afterMatch.lastSeen';
/** Sent on window when a new scored match appears; the Home page listens. */
export const MATCH_RESULT_EVENT = 'cs:match-result';
const LATEST_SHOWN_SECONDS = 3 * 60 * 60;
const WAIT_FOR_RESULT_SECONDS = 150;
const RESULT_POLL_MS = 5000;
const DROPS_WATCH_SECONDS = 90;
const DROPS_POLL_MS = 7000;
/** Drops granted within this long of the PREVIOUS match ending belong to it. */
const PREVIOUS_MATCH_DROP_GRACE_SECONDS = 180;
/** How long before the result is written a drop can still belong to this match. */
const DROPS_BEFORE_RESULT_SECONDS = 900;

interface Seen {
  matchId: string;
  at: number;
}

function readSeen(): Seen | null {
  try {
    const raw = window.localStorage.getItem(STORAGE_KEY);
    if (!raw) return null;
    const parsed = JSON.parse(raw) as Partial<Seen>;
    return typeof parsed.matchId === 'string' && typeof parsed.at === 'number'
      ? { matchId: parsed.matchId, at: parsed.at }
      : null;
  } catch {
    return null;
  }
}

function writeSeen(seen: Seen): void {
  try {
    window.localStorage.setItem(STORAGE_KEY, JSON.stringify(seen));
  } catch {
    // Storage refused: the only cost is that this match may be shown again
    // after a restart.
  }
}

function ratio(top: number, bottom: number, digits: number): string {
  if (bottom <= 0) return top > 0 ? top.toFixed(digits) : '—';
  return (top / bottom).toFixed(digits);
}

/**
 * The rank name the host's ladder gives a rating, or null without a ladder.
 * Used for the rank a player has just left, in the rank up animation (25 Dec
 * 2026: it used to come from a list kept here, against the rule that rank
 * names only ever come from the host).
 */
function ladderTier(rating: number, ladder: unknown): string | null {
  return rankProgress(rating, ladder)?.tier ?? null;
}

/** The bits that fly out when the old rank pops (18 Nov 2026). */
const POP_SHARDS = Array.from({ length: 12 }, (_, index) => index);

/*
 * Placements done (15 Nov 2026): the first after-match card that shows a
 * rating, after cards that only said "Placement match x of 10", gets the
 * reveal. What the last card saw is kept per mode on this PC; the answer is
 * worked out once per match and remembered, so a re-render never shows it
 * twice or writes twice.
 */
const revealSeen = new Map<string, boolean>();

function placementsJustDone(matchId: string, mode: string, visibleNow: boolean | null): boolean {
  if (visibleNow === null) return false;
  const cached = revealSeen.get(matchId);
  if (cached !== undefined) return cached;
  const key = `cs.rating-seen.${mode}`;
  let before: string | null = null;
  try {
    before = window.localStorage.getItem(key);
    window.localStorage.setItem(key, visibleNow ? 'shown' : 'hidden');
  } catch {
    // Storage unavailable: no reveal, nothing else changes.
  }
  const done = before === 'hidden' && visibleNow;
  revealSeen.set(matchId, done);
  return done;
}

export function AfterMatch({
  status,
  onNavigate,
}: {
  status: BridgeStatus;
  onNavigate: (page: PageId) => void;
}) {
  const t = useT();
  const { mm } = useMatchmaking(status);
  const clockOffset = mm?.clockOffset ?? 0;

  // The history as this screen last read it. Null until the first read.
  const [rows, setRows] = useState<RecentMatch[] | null>(null);
  // Every scored map ever (all seasons, all modes), read with the rows: the
  // screen after the first 5 matches (22 Dec 2026). Null when not known.
  const totalRef = useRef<number | null>(null);
  // Today's full screen, opened from the first-matches card.
  const [fullView, setFullView] = useState(false);
  const { party } = useParty(status);
  const partyMember = party?.inParty === true && party.isLeader !== true;

  const [shown, setShown] = useState<{ match: RecentMatch; previous: RecentMatch | null; total: number | null } | null>(
    null,
  );
  const [elo, setElo] = useState<EloProfile | null>(null);
  const [ready, setReady] = useState<string | null>(null);
  const [drops, setDrops] = useState<MatchDrop[] | null>(null);
  const [dropsFailed, setDropsFailed] = useState(false);
  const [dropsWatching, setDropsWatching] = useState(false);
  const [scoreboard, setScoreboard] = useState(false);

  // --- the one read at start-up ---------------------------------------------
  useEffect(() => {
    if (status !== 'ready') return;
    let cancelled = false;
    bridge
      .invoke('matches/recent')
      .then((result) => {
        if (!cancelled && result.signedIn) {
          totalRef.current = typeof result.stats?.matches === 'number' ? result.stats.matches : null;
          setRows(result.matches);
        }
      })
      .catch(() => {
        // Nothing to show; the next lobby close reads again.
      });
    return () => {
      cancelled = true;
    };
  }, [status]);

  // --- deciding whether there is a new match to show ------------------------
  useEffect(() => {
    if (!rows) return;
    const newest = rows[0];
    const seen = readSeen();
    if (seen === null) {
      // First run on this PC: remember, do not show. See the file comment.
      // An empty history is remembered too, as "nothing yet", so a brand
      // new player's very first match IS shown when it arrives.
      writeSeen(newest ? { matchId: newest.matchId, at: newest.timestamp } : { matchId: '', at: 0 });
      return;
    }
    if (!newest || newest.matchId === seen.matchId || newest.timestamp <= seen.at) return;
    writeSeen({ matchId: newest.matchId, at: newest.timestamp });
    // A new result, whether or not it is recent enough to show: the Home page
    // re-reads its figures once.
    window.dispatchEvent(new Event(MATCH_RESULT_EVENT));
    const hostNow = Date.now() / 1000 + clockOffset;
    if (hostNow - newest.timestamp > LATEST_SHOWN_SECONDS) return;
    setShown({ match: newest, previous: rows[1] ?? null, total: totalRef.current });
    setFullView(false);
    setScoreboard(false);
    setDrops(null);
    setDropsFailed(false);
    setElo(null);
    setReady(null);
  }, [rows, clockOffset]);

  // --- asking again after this player's lobby closes -----------------------
  const lobbyLive = mm?.lobbyLive === true;
  const liveSince = useRef(0);
  const [wait, setWait] = useState<{ until: number; since: number } | null>(null);
  useEffect(() => {
    if (mm === null) return;
    const hostNow = Math.floor(Date.now() / 1000 + (mm.clockOffset ?? 0));
    if (lobbyLive && liveSince.current === 0) {
      liveSince.current = hostNow;
    } else if (!lobbyLive && liveSince.current !== 0) {
      // A lobby that fell over before it was played (a failed veto, a server
      // that never came up) is never scored, so there is nothing to wait for.
      if (mm.lobbyEndedOk !== false) {
        setWait({ until: Date.now() + WAIT_FOR_RESULT_SECONDS * 1000, since: liveSince.current });
      }
      liveSince.current = 0;
    }
  }, [lobbyLive, mm]);

  useEffect(() => {
    if (wait === null || status !== 'ready') return;
    let cancelled = false;
    let timer = 0;
    const stop = () => {
      window.clearInterval(timer);
      setWait(null);
    };
    const read = () => {
      if (Date.now() > wait.until) {
        stop();
        return;
      }
      bridge
        .invoke('matches/recent', { fresh: true })
        .then((result) => {
          if (cancelled) return;
          totalRef.current = typeof result.stats?.matches === 'number' ? result.stats.matches : null;
          setRows(result.matches);
          // Done once a row scored after the lobby went live is there. The
          // lobby's own start is on the host's clock, like the row's time.
          if ((result.matches[0]?.timestamp ?? 0) >= wait.since) stop();
        })
        .catch(() => {
          // The next tick tries again; a failed read is not a result.
        });
    };
    read();
    timer = window.setInterval(read, RESULT_POLL_MS);
    return () => {
      cancelled = true;
      window.clearInterval(timer);
    };
  }, [wait, status]);

  // --- what the screen shows beside the result --------------------------------
  const match = shown?.match ?? null;
  const previous = shown?.previous ?? null;

  useEffect(() => {
    if (!match || status !== 'ready') return;
    let cancelled = false;
    bridge
      .invoke('elo/profile')
      .then((profile) => {
        if (!cancelled) setElo(profile);
      })
      .catch(() => {});
    bridge
      .invoke('missions/list')
      .then((board) => {
        if (!cancelled) setReady((board.readyCents ?? 0) > 0 && board.ready ? board.ready : null);
      })
      .catch(() => {});
    return () => {
      cancelled = true;
    };
  }, [match, status]);

  const dropsSince = useMemo(() => {
    if (!match) return 0;
    let since = match.timestamp - DROPS_BEFORE_RESULT_SECONDS;
    if (previous) since = Math.max(since, previous.timestamp + PREVIOUS_MATCH_DROP_GRACE_SECONDS);
    return since;
  }, [match, previous]);

  // The match the drops on screen belong to. A slow answer about an earlier
  // match must not land on a later one.
  const dropsFor = useRef(0);
  dropsFor.current = dropsSince;

  const { images, request } = useItemImages();
  useEffect(() => {
    const keys = (drops ?? []).map((drop) => drop.artKey).filter((key) => key !== '');
    if (keys.length > 0) request(keys);
  }, [drops, request]);

  // The drop sound, in the grade of the best item, once per new drop -- not
  // on every re-read of the same list.
  const dropsHeard = useRef({ match: 0, count: 0 });
  useEffect(() => {
    if (!drops || drops.length === 0) return;
    const heard = dropsHeard.current;
    if (heard.match === dropsSince && heard.count >= drops.length) return;
    const fresh = heard.match === dropsSince ? drops.slice(heard.count) : drops;
    dropsHeard.current = { match: dropsSince, count: drops.length };
    const grade = bestGrade(fresh.map((drop) => drop.rarity));
    if (grade) playGameSound(dropSound(grade));
  }, [drops, dropsSince]);

  const readDrops = useCallback(() => {
    if (dropsSince <= 0) return;
    const asked = dropsSince;
    bridge
      .invoke('matches/my-drops', { since: asked })
      .then((result) => {
        if (dropsFor.current !== asked) return;
        setDrops(result.drops);
        setDropsFailed(false);
      })
      .catch(() => {
        if (dropsFor.current === asked) setDropsFailed(true);
      });
  }, [dropsSince]);

  useEffect(() => {
    if (!match || status !== 'ready') return;
    readDrops();
    setDropsWatching(true);
    const started = Date.now();
    const timer = window.setInterval(() => {
      if (Date.now() - started > DROPS_WATCH_SECONDS * 1000) {
        window.clearInterval(timer);
        setDropsWatching(false);
        return;
      }
      readDrops();
    }, DROPS_POLL_MS);
    return () => {
      window.clearInterval(timer);
      setDropsWatching(false);
    };
  }, [match, status, readDrops]);

  useBridgeEvent(
    'inventory.changed',
    useCallback(() => {
      if (match) readDrops();
    }, [match, readDrops]),
  );

  const close = useCallback(() => setShown(null), []);

  useEffect(() => {
    if (!match) return;
    const onKey = (event: KeyboardEvent) => {
      if (event.key === 'Escape') close();
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, [match, close]);

  if (!match) return null;

  // The screen after a new player's first 5 matches ever. League and Cup
  // maps, and a count that could not be read, keep today's screen.
  const firstNumber = shown?.total ?? null;
  if (
    !fullView &&
    firstNumber !== null &&
    firstNumber >= 1 &&
    firstNumber <= FIRST_MATCHES &&
    // A match given up before any round finished has nothing true to praise.
    hasRounds(match) &&
    match.mode !== 'league' &&
    match.mode !== 'cup'
  ) {
    return (
      <FirstMatchesCard
        match={match}
        n={firstNumber}
        drops={drops}
        dropsWaiting={dropsWatching}
        partyMember={partyMember}
        onPlayAgain={() => {
          // The Play page runs its own Find Match with every check it has,
          // and shows the reason there if the search is refused.
          try {
            window.sessionStorage.setItem(
              PLAY_AGAIN_KEY,
              JSON.stringify({ mode: match.mode === 'wingman' ? 'wingman' : 'competitive', at: Date.now() }),
            );
          } catch {
            // No storage: the Play page opens, and Find Match is one press.
          }
          close();
          onNavigate('play');
        }}
        onBackToParty={() => {
          close();
          onNavigate('play');
        }}
        onFriend={() => {
          close();
          onNavigate('friends');
        }}
        onFullView={() => setFullView(true)}
        onClose={close}
      />
    );
  }

  // --- the result -------------------------------------------------------------
  const won = match.roundsWon > match.roundsLost;
  const lost = match.roundsWon < match.roundsLost;
  const outcome = won ? 'win' : lost ? 'loss' : 'draw';
  const rounds = match.roundsWon + match.roundsLost;
  const wingman = match.mode === 'wingman';
  // A League map (29 Sep 2026): nobody's rating moves, the result
  // only counts for the team's league points.
  const league = match.mode === 'league';
  // A Weekly Cup map (25 Oct 2026): no rating either.
  const cupMap = match.mode === 'cup';

  // The rating block: the change and where it leaves the player, or, during
  // placements, how far through them they are. Tier NAMES come only from the
  // host (elo.rankTier); this only counts points to the next 200 boundary.
  const modeElo = wingman ? elo?.wingman : elo;
  // The next rank bar (23 Dec 2026): from the launcher's ladder, through the
  // same function as Home and Play. Null until elo/profile answers.
  const ladder = elo?.ladder;
  // The rating line of the match.
  const rating = (() => {
    if (league) {
      return { kind: 'league' as const, text: t('am.leagueRating') };
    }
    if (cupMap) {
      return { kind: 'league' as const, text: t('am.cupRating') };
    }
    if (match.eloDelta === null || match.eloAfter === null) {
      const played = modeElo?.placementsPlayed ?? null;
      const required = modeElo?.placementsRequired ?? null;
      const placement = placementProgress(played, required);
      return {
        kind: 'placement' as const,
        text:
          played !== null && required !== null && required > 0
            ? t('am.placement').replace('{x}', String(Math.min(played, required))).replace('{y}', String(required))
            : t('am.placementPlain'),
        bar: placement === null ? null : ({ kind: 'placement', placement } as ModeProgress),
      };
    }
    const after = match.eloAfter;
    const before = after - match.eloDelta;
    // The rank's NAME only when the profile already includes this match: it
    // can be read from a short cache filled a moment before the match was
    // scored, and then it would name the rank the player just left.
    const tierNow = modeElo && modeElo.skillRating === after ? (modeElo.rankTier ?? null) : null;
    // The bar says the points to the next rank. Its rank name is checked
    // against the host's when the profile already includes this match.
    const progress = rankProgress(after, ladder, elo?.winAtLeast, tierNow);
    const bar: ModeProgress | null = progress === null ? null : { kind: 'rated', rating: after, progress };
    // Without the host's ladder there is no telling: no rank up or down line,
    // and the rating change still shows.
    const moved = rankMove(before, after, ladder) ?? 'same';
    let move: string | null = null;
    if (moved === 'up') {
      move = tierNow ? t('am.rankUp').replace('{rank}', tierNow) : t('am.rankUpPlain');
    } else if (moved === 'down') {
      move = tierNow ? t('am.rankDown').replace('{rank}', tierNow) : t('am.rankDownPlain');
    }
    return { kind: 'rated' as const, delta: match.eloDelta, after, before, move, moved, bar };
  })();

  // The reveal (15 Nov 2026): placements just finished, or a rank up. The
  // rating counts up, the rank name pops in and light turns behind it.
  const placementsDone =
    !league &&
    !cupMap &&
    placementsJustDone(
      String(match.matchId),
      wingman ? 'wingman' : '5v5',
      elo === null ? null : modeElo?.ratingVisible === true && typeof modeElo.skillRating === 'number',
    );
  const rankedUp = rating.kind === 'rated' && rating.moved === 'up';
  // `from` is only set for a rank up: the rank just left, which swells up and
  // pops before the new one drops in (18 Nov 2026). The new rank is the
  // host's when it has answered, and worked out from the rating until then.
  const reveal: { kicker: string; value: number; rank: string | null; from: string | null } | null =
    placementsDone && typeof modeElo?.skillRating === 'number'
      ? { kicker: t('am.placementsDone'), value: modeElo.skillRating, rank: modeElo.rankTier ?? null, from: null }
      : rankedUp && rating.kind === 'rated'
        ? {
            kicker: t('am.rankUpPlain'),
            value: rating.after,
            rank:
              (modeElo && modeElo.skillRating === rating.after ? (modeElo.rankTier ?? null) : null) ??
              ladderTier(rating.after, ladder),
            from: ladderTier(rating.after - rating.delta, ladder),
          }
        : null;

  const figures: { label: string; value: string }[] = [
    { label: t('am.kills'), value: String(match.kills) },
    { label: t('am.deaths'), value: String(match.deaths) },
    { label: 'K/D', value: ratio(match.kills, match.deaths, 2) },
    { label: 'ADR', value: rounds > 0 ? String(Math.round(match.damage / rounds)) : '—' },
    {
      label: t('am.hs'),
      value: match.kills > 0 ? `${Math.round((match.headshots * 100) / match.kills)}%` : '—',
    },
  ];

  return (
    <div className="dialog-overlay dialog-overlay--top" role="dialog" aria-modal="true" aria-labelledby="aftermatch-title">
      <div className={`dialog aftermatch--${outcome}${scoreboard ? ' aftermatch--wide' : ''}`}>
        <div
          className="aftermatch__banner"
          style={
            match.art
              ? { backgroundImage: `url("${mapThumbnailUrl(match.art) || mapImageUrl(match.art)}")` }
              : undefined
          }
        >
          <div className="aftermatch__banner-shade" />
          <div className="aftermatch__banner-text">
            <p className="overline aftermatch__eyebrow">
              {t('am.eyebrow')} · {match.mapLabel} · {league ? t('am.mode.league') : wingman ? t('am.mode.wingman') : t('am.mode.competitive')}
            </p>
            <h2 id="aftermatch-title" className="aftermatch__result">
              {outcome === 'win' ? t('am.win') : outcome === 'loss' ? t('am.loss') : t('am.draw')}
            </h2>
            <p className="aftermatch__score">
              <span className="aftermatch__score-us">{match.roundsWon}</span>
              <span className="aftermatch__score-sep">:</span>
              <span className="aftermatch__score-them">{match.roundsLost}</span>
            </p>
          </div>
        </div>

        <div className="aftermatch__body">
          {match.disconnected && <p className="aftermatch__note">{t('am.left')}</p>}

          <dl className="aftermatch__figures">
            {figures.map((figure) => (
              <div key={figure.label} className="aftermatch__figure">
                <dd className="aftermatch__figure-value">{figure.value}</dd>
                <dt className="overline aftermatch__figure-label">{figure.label}</dt>
              </div>
            ))}
          </dl>

          <section className="aftermatch__rating">
            <p className="overline aftermatch__section-title">
              {wingman ? t('am.ratingWingman') : t('am.rating')}
            </p>
            {reveal && (
              <div className={`aftermatch__reveal${reveal.from && reveal.rank ? ' aftermatch__reveal--rankup' : ''}`}>
                <span className="overline aftermatch__reveal-kicker">{reveal.kicker}</span>
                {reveal.from && reveal.rank ? (
                  /* Rank up: the old rank swells like a balloon and pops, then
                     the new one drops in, squashes as it lands and bounces to
                     rest. The match id is the key so each card plays it once. */
                  <span className="aftermatch__rankstage" key={match.matchId}>
                    <span className={`aftermatch__rank-old rank-tier--${tierClass(reveal.from)}`} aria-hidden="true">
                      {reveal.from}
                    </span>
                    <span className={`aftermatch__pop rank-tier--${tierClass(reveal.from)}`} aria-hidden="true">
                      {POP_SHARDS.map((shard) => (
                        <i key={shard} style={{ '--shard': shard } as CSSProperties} />
                      ))}
                    </span>
                    <span className={`aftermatch__rank-new rank-tier--${tierClass(reveal.rank)}`}>{reveal.rank}</span>
                  </span>
                ) : null}
                <span className="aftermatch__reveal-number">
                  <CountUp text={reveal.value.toLocaleString()} duration={1600} />
                </span>
                {reveal.rank && !reveal.from && <span className="aftermatch__reveal-rank">{reveal.rank}</span>}
              </div>
            )}
            {reveal && rating.kind !== 'rated' ? null : rating.kind === 'rated' ? (
              <div className="aftermatch__rating-row">
                <span
                  className={`aftermatch__delta${
                    rating.delta > 0 ? ' aftermatch__delta--up' : rating.delta < 0 ? ' aftermatch__delta--down' : ''
                  }`}
                >
                  {rating.delta > 0 ? `+${rating.delta}` : String(rating.delta)}
                </span>
                <span className="aftermatch__rating-now">{rating.after.toLocaleString()}</span>
                {rating.move ? (
                  <span className="aftermatch__rating-note">
                    <strong>{rating.move}</strong>
                  </span>
                ) : null}
              </div>
            ) : rating.kind === 'placement' && rating.bar !== null ? null : (
              <p className="aftermatch__rating-note">{rating.text}</p>
            )}
            {/* The next rank bar (23 Dec 2026): moves from the rating before
                this match to the one after it. Not for League or Cup maps. */}
            {rating.kind === 'rated' ? (
              <div className="aftermatch__next">
                <RankProgressBar progress={rating.bar} before={placementsDone ? null : rating.before} ladder={ladder} />
              </div>
            ) : rating.kind === 'placement' && rating.bar !== null ? (
              <div className="aftermatch__next">
                <RankProgressBar progress={rating.bar} />
              </div>
            ) : null}
          </section>

          <section className="aftermatch__drops">
            <p className="overline aftermatch__section-title">{t('am.drops')}</p>
            {drops && drops.length > 0 ? (
              <ul className="aftermatch__drop-list">
                {drops.map((drop) => (
                  <ResultRow key={drop.id} item={drop} art={drop.artKey ? images.get(drop.artKey) : undefined} />
                ))}
              </ul>
            ) : (
              <p className="aftermatch__rating-note">
                {dropsFailed && drops === null
                  ? t('am.dropsUnavailable')
                  : dropsWatching
                    ? t('am.dropsWaiting')
                    : t('am.dropsNone')}
              </p>
            )}
          </section>

          {ready && (
            <section className="aftermatch__missions">
              <p className="aftermatch__rating-note">{t('am.missions').replace('{amount}', ready)}</p>
              <Button
                onClick={() => {
                  close();
                  onNavigate('missions');
                }}
              >
                {t('am.missionsGo')}
              </Button>
            </section>
          )}

          {scoreboard && (
            <div className="aftermatch__scoreboard">
              <MatchDetail matchId={match.matchId} />
            </div>
          )}
        </div>

        <div className="aftermatch__actions">
          <Button onClick={() => setScoreboard((open) => !open)}>
            {scoreboard ? t('am.hideScoreboard') : t('am.scoreboard')}
          </Button>
          <Button onClick={close}>{t('am.close')}</Button>
          <Button
            variant="primary"
            onClick={() => {
              close();
              onNavigate('play');
            }}
          >
            {t('am.playAgain')}
          </Button>
        </div>
      </div>
    </div>
  );
}
