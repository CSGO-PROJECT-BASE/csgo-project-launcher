import { Suspense, useEffect, useMemo, useRef, useState } from 'react';
import type { RefObject } from 'react';

import { PlayerLink } from './PlayerLink';
import { bridge } from '../bridge/bridge';
import type { MatchDetail as MatchDetailView, MatchDetailPlayer, MatchDetailSide } from '../bridge/types';
import { Button } from './Button';
import { ReportPanel } from './ReportPanel';
import { CopyButton } from './CopyButton';
import { MatchClipBar } from './MatchClipBar';
import { useT } from '../i18n/i18n';
import { lazyPage } from '../lazyPage';
import './TeamStatsTab.css';
import './MatchDetail.css';
import { teamMatchTag } from '../teamMatchTag';

/**
 * One scored map in full, opened from a row of the match history: the
 * scoreline and both fives' lines -- K, D, K/D, HS%, ADR and what the map
 * did to each player's rating. Your own side is first and your row is
 * marked. The host splits the sides from the stored rounds, which a tied
 * map cannot do; then it is one table with a note.
 *
 * In a narrow window (the launcher not maximised) the Add friend / Invite /
 * Commend / Report buttons no longer fit beside the numbers, so each row gets
 * one small button that opens them on a line of their own under that player.
 */

/**
 * The analysis under the scoreboard is its own script file, fetched the first
 * time a match is opened (and quietly in the background after start-up, see
 * App.tsx). It is the heat map, the 2D replay and seven more views -- none of
 * which the first screen needs.
 */
export const MatchAnalysis = lazyPage(() => import('./MatchAnalysis').then((module) => module.MatchAnalysis));

/** Below this width the per-player buttons fold into a menu button. */
const COMPACT_BELOW_PX = 1080;
/** Below this width the HS% column is left out so the names keep their room. */
const TINY_BELOW_PX = 640;

/** True while the element is narrower than `below` pixels. */
function useNarrow(ref: RefObject<HTMLElement>, below: number): boolean {
  const [narrow, setNarrow] = useState(false);
  // 7 Oct 2026: the watcher is kept for as long as the element is the same
  // one. This runs after every draw on purpose (the element only exists once
  // the scoreboard has loaded), but it used to take the watcher down, build a
  // new one and measure the width again on every single draw.
  const watching = useRef<{ node: HTMLElement; observer: ResizeObserver } | null>(null);
  useEffect(() => {
    const node = ref.current;
    if (watching.current?.node === node) return;
    watching.current?.observer.disconnect();
    watching.current = null;
    if (!node || typeof ResizeObserver === 'undefined') return;
    const check = () => setNarrow(node.clientWidth < below);
    check();
    const observer = new ResizeObserver(check);
    observer.observe(node);
    watching.current = { node, observer };
  });
  useEffect(
    () => () => {
      watching.current?.observer.disconnect();
      watching.current = null;
    },
    [],
  );
  return narrow;
}

/**
 * startAt (22 Dec 2026): the Sunday coaching session's Watch, which opens the
 * analysis with the replay at a moment of a round.
 */
export function MatchDetail({ matchId, startAt }: { matchId: string; startAt?: { round: number; seconds: number } }) {
  const t = useT();
  const [view, setView] = useState<MatchDetailView | null>(null);
  const [error, setError] = useState<string | null>(null);
  // Who is being reported from this scoreboard, if anyone, and the result.
  const [reporting, setReporting] = useState<{ steamId: string; name: string } | null>(null);
  const [reported, setReported] = useState<string | null>(null);
  const rootRef = useRef<HTMLDivElement | null>(null);
  const compact = useNarrow(rootRef, COMPACT_BELOW_PX);
  const tiny = useNarrow(rootRef, TINY_BELOW_PX);
  // The report form opens at the top of this scoreboard and is scrolled to.
  // It used to open under the Share row, below the fold of a long list, so
  // pressing Report looked like it did nothing.
  const reportRef = useRef<HTMLDivElement | null>(null);
  const onReport = (line: MatchDetailPlayer) => {
    setReported(null);
    setReporting({ steamId: line.steamId, name: line.name });
  };
  useEffect(() => {
    if (reporting) {
      reportRef.current?.scrollIntoView({ behavior: 'smooth', block: 'center' });
    }
  }, [reporting]);

  // The public page for this map, for the Share row. Asked once per match.
  const [shareUrl, setShareUrl] = useState<string | null>(null);
  useEffect(() => {
    let cancelled = false;
    bridge
      .invoke('matches/share-link', { matchId })
      .then((result) => {
        if (!cancelled) setShareUrl(result.url);
      })
      .catch(() => {
        if (!cancelled) setShareUrl(null);
      });
    return () => {
      cancelled = true;
    };
  }, [matchId]);

  useEffect(() => {
    let cancelled = false;
    // 7 Oct 2026: a scoreboard asked to show a different match starts empty,
    // so the previous match's players are never shown under the new one.
    setView(null);
    setError(null);
    bridge
      .invoke('matches/detail', { matchId })
      .then((result) => {
        if (!cancelled) setView(result);
      })
      .catch((reason: unknown) => {
        if (!cancelled) setError(reason instanceof Error ? reason.message : String(reason));
      });
    return () => {
      cancelled = true;
    };
  }, [matchId]);

  // For the analysis under the boards: launcher names by Steam id, and which
  // of them is the viewer. Built once per answer, so the analysis is not
  // handed a "new" list of names every time this scoreboard is drawn.
  const { names, yourId } = useMemo(() => {
    const byId: Record<string, string> = {};
    let you: string | null = null;
    for (const side of view?.sides ?? []) {
      for (const player of side.players) {
        byId[player.steamId] = player.name;
        if (player.you) you = player.steamId;
      }
    }
    return { names: byId, yourId: you };
  }, [view]);

  if (!view) {
    return (
      <div className="mdetail" ref={rootRef}>
        <p className="row__meta">{error ?? t('match.loading')}</p>
      </div>
    );
  }

  const [one, two] = view.sides;
  // A plugin that does not report headshots stores 0 for everyone; a whole
  // map of 0% would read as "nobody hit a head", so the column goes blank
  // unless at least one row carries the figure.
  const hsKnown = view.sides.some((side) => side.players.some((player) => player.headshots > 0));
  // Commends are for the last 7 days, the same rule the host applies.
  const recent = Date.now() / 1000 - view.timestamp < 7 * 24 * 3600;
  const when = new Date(view.timestamp * 1000).toLocaleString(undefined, {
    weekday: 'short', day: 'numeric', month: 'short', year: 'numeric', hour: '2-digit', minute: '2-digit',
  });
  const sideTitle = (side: MatchDetailSide, other: 'losers' | 'opponents') =>
    side.players.some((p) => p.you)
      ? t('match.side.yours')
      : side.won
        ? t('match.side.winners')
        : other === 'losers'
          ? t('match.side.losers')
          : t('match.side.opponents');

  return (
    <div className={`mdetail${compact ? ' mdetail--compact' : ''}${tiny ? ' mdetail--tiny' : ''}`} ref={rootRef}>
      <div className="mdetail__head">
        <span className="mdetail__score">
          <span className={one?.won ? 'mdetail__score--win' : ''}>{one?.roundsWon ?? 0}</span>
          <span className="mdetail__score-sep">:</span>
          <span className={two?.won ? 'mdetail__score--win' : ''}>{view.sidesKnown ? two?.roundsWon ?? 0 : one?.roundsLost ?? 0}</span>
        </span>
        <span className="row__meta">
          {view.mapLabel || view.map || t('match.unknownMap')} · {when}
          {view.mode === 'wingman' && <span className="match__mode">{t('match.wingmanTag')}</span>}
          {view.mode === 'league' && <span className="match__mode">{t(teamMatchTag(view.timestamp))}</span>}
          {view.mode === 'cup' && <span className="match__mode">{t('match.cupTag')}</span>}
        </span>
      </div>

      {/* Make a video clip, above the scoreboard (7 Oct 2026): for the
          viewer, on a match they played. It was in the Review tab at the
          bottom of the page, where it went unseen. */}
      {yourId && view.map && (
        <MatchClipBar matchId={matchId} map={view.map} endedAt={view.timestamp} you={yourId} name={names[yourId] ?? ''} />
      )}

      {reported && <p className="notice notice--positive">{reported}</p>}
      {reporting && (
        <div ref={reportRef}>
          <ReportPanel
            key={reporting.steamId}
            name={reporting.name}
            steamId={reporting.steamId}
            matchId={matchId}
            onClose={() => setReporting(null)}
            onDone={(message) => {
              setReporting(null);
              setReported(message);
            }}
          />
        </div>
      )}

      {view.sidesKnown ? (
        <>
          {one && <Board side={one} hsKnown={hsKnown} matchId={matchId} recent={recent} compact={compact} tiny={tiny} onReport={onReport} title={sideTitle(one, 'losers')} />}
          {two && <Board side={two} hsKnown={hsKnown} matchId={matchId} recent={recent} compact={compact} tiny={tiny} onReport={onReport} title={sideTitle(two, 'opponents')} />}
        </>
      ) : (
        <>
          <p className="row__meta">{t('match.tiedNote')}</p>
          {one && <Board side={one} hsKnown={hsKnown} matchId={matchId} recent={recent} compact={compact} tiny={tiny} onReport={onReport} title={t('match.side.everyone')} />}
        </>
      )}
      {/* Shows nothing for the moment the script takes to arrive the first time. */}
      <Suspense fallback={null}>
        <MatchAnalysis matchId={matchId} names={names} you={yourId} endedAt={view.timestamp} startAt={startAt} />
      </Suspense>
      {shareUrl && (
        <div className="mdetail__share">
          <span className="row__meta">
            {t('match.share')} · {t('match.shareNote')}
          </span>
          <CopyButton value={shareUrl} />
          <Button
            onClick={() =>
              void bridge.invoke('shell/open-external', { url: shareUrl }).catch(() => undefined)
            }
          >
            {t('match.openPage')}
          </Button>
        </div>
      )}
    </div>
  );
}

function Board({
  side,
  title,
  hsKnown,
  matchId,
  recent,
  compact,
  tiny,
  onReport,
}: {
  side: MatchDetailSide;
  title: string;
  hsKnown: boolean;
  matchId: string;
  recent: boolean;
  compact: boolean;
  tiny: boolean;
  onReport: (line: MatchDetailPlayer) => void;
}) {
  const t = useT();
  // Your own side: teammates can be commended.
  const mine = side.players.some((p) => p.you);
  const rows = [...side.players].sort((a, b) => b.kills - a.kills || a.deaths - b.deaths);
  const totals = rows.reduce(
    (sum, p) => ({ kills: sum.kills + p.kills, deaths: sum.deaths + p.deaths, damage: sum.damage + p.damage }),
    { kills: 0, deaths: 0, damage: 0 },
  );
  return (
    <div className="mdetail__board">
      <p className="overline mdetail__board-title">
        {title}
        {/* In words (8 Oct 2026): "98 K · 82 D" did not say what it counted. */}
        <span className="mdetail__board-totals">
          {t('match.boardTotals')
            .replace('{k}', String(totals.kills))
            .replace('{d}', String(totals.deaths))
            .replace('{dmg}', totals.damage.toLocaleString())}
        </span>
      </p>
      <div className="mdetail__scroll">
      <table className="stat-table">
        <thead>
          <tr>
            <th className="overline">{t('match.col.player')}</th>
            {/* The short headings keep their full words on hover. The rating
                column said "Elo", a word the rest of the launcher never uses:
                it is the skill rating change, "SR" as everywhere else
                (8 Oct 2026). */}
            <th className="overline stat-table__num" title={t('an.col.kills')}>K</th>
            <th className="overline stat-table__num" title={t('an.heat.deaths')}>D</th>
            <th className="overline stat-table__num" title={t('st.kd.title')}>K/D</th>
            <th className="overline stat-table__num mdetail__hs" title={t('prf.stats.headshots')}>HS%</th>
            <th className="overline stat-table__num">ADR</th>
            <th className="overline stat-table__num stat-table__num--wide" title={t('match.col.srChange')}>
              {t('match.col.sr')}
            </th>
            <th className="overline mdetail__actions-col" aria-label={t('match.col.actions')} />
          </tr>
        </thead>
        <tbody>
          {rows.map((line) => (
            <Line
              key={line.steamId}
              line={line}
              hsKnown={hsKnown}
              matchId={matchId}
              canCommend={mine && recent && !line.you}
              compact={compact}
              columns={tiny ? 7 : 8}
              onReport={onReport}
            />
          ))}
        </tbody>
      </table>
      </div>
    </div>
  );
}

/**
 * The people you just played with: add them as a friend (or accept their
 * request), invite them to your party, commend a teammate, report. Each
 * button says so once it worked, or shows the host's reason when it did not.
 */
function PlayerActions({
  line,
  matchId,
  canCommend,
  onReport,
  onCommended,
}: {
  line: MatchDetailPlayer;
  matchId: string;
  canCommend: boolean;
  onReport: (line: MatchDetailPlayer) => void;
  onCommended: () => void;
}) {
  const t = useT();
  // A commend given on an earlier visit comes back from the host, so the
  // button keeps saying so rather than offering it again. The friendship
  // does the same: a friend is never offered "Add friend".
  const [done, setDone] = useState<Record<string, boolean>>(() => ({ commend: line.commendedByYou === true }));
  const [friendState, setFriendState] = useState(line.friendState ?? 'none');
  const [busy, setBusy] = useState<string | null>(null);
  const [note, setNote] = useState<string | null>(null);
  if (line.you) {
    return null;
  }
  const run = (key: string, action: () => Promise<unknown>, after?: () => void) => {
    setNote(null);
    setBusy(key);
    action()
      .then(() => {
        setDone((previous) => ({ ...previous, [key]: true }));
        after?.();
      })
      .catch((reason: unknown) => setNote(reason instanceof Error ? reason.message : String(reason)))
      .finally(() => setBusy(null));
  };
  return (
    <span className="mdetail__actions">
      {friendState === 'friend' ? (
        <span className="row__meta mdetail__state">{t('match.alreadyFriends')}</span>
      ) : friendState === 'outgoing' ? (
        <span className="row__meta mdetail__state">{t('match.requestSent')}</span>
      ) : friendState === 'incoming' ? (
        <Button
          disabled={busy !== null}
          onClick={() =>
            run('friend', () => bridge.invoke('friends/accept', { steamId: line.steamId }), () => setFriendState('friend'))
          }
        >
          {t('match.acceptRequest')}
        </Button>
      ) : (
        <Button
          disabled={busy !== null}
          onClick={() =>
            run('friend', () => bridge.invoke('friends/add', { steamId: line.steamId }), () => setFriendState('outgoing'))
          }
        >
          {t('match.addFriend')}
        </Button>
      )}
      <Button disabled={done.invite || busy !== null} onClick={() => run('invite', () => bridge.invoke('party/invite', { steamId: line.steamId }))}>
        {done.invite ? t('match.done') : t('match.invite')}
      </Button>
      {canCommend && (
        <Button
          disabled={done.commend || busy !== null}
          onClick={() =>
            run('commend', () => bridge.invoke('player/commend', { steamId: line.steamId, matchId }), onCommended)
          }
        >
          {done.commend ? t('match.commended') : t('match.commend')}
        </Button>
      )}
      <Button onClick={() => onReport(line)}>{t('match.report')}</Button>
      {note && <span className="notice notice--warning mdetail__note">{note}</span>}
    </span>
  );
}

function Line({
  line,
  hsKnown,
  matchId,
  canCommend,
  compact,
  columns,
  onReport,
}: {
  line: MatchDetailPlayer;
  hsKnown: boolean;
  matchId: string;
  canCommend: boolean;
  compact: boolean;
  /** How many columns are showing (HS% is left out in a very narrow window). */
  columns: number;
  onReport: (line: MatchDetailPlayer) => void;
}) {
  const t = useT();
  // Kept here so a commend given on this visit shows in the row at once,
  // instead of only after the scoreboard is opened again.
  const [commends, setCommends] = useState(line.commends ?? 0);
  // Narrow window: the buttons open on their own line under this player.
  const [open, setOpen] = useState(false);
  const actions = (
    <PlayerActions
      line={line}
      matchId={matchId}
      canCommend={canCommend}
      onReport={(who) => {
        setOpen(false);
        onReport(who);
      }}
      onCommended={() => setCommends((count) => count + 1)}
    />
  );
  return (
    <>
    <tr className={`${line.you ? 'mdetail__row--you' : ''}${line.disconnected ? ' stat-table__row--former' : ''}`}>
      <td>
        <PlayerLink steamId={line.steamId} persona={line.name} />
        {line.you && <span className="row__meta"> {t('match.you')}</span>}
        {line.disconnected && <span className="row__meta"> · {t('match.leftEarly')}</span>}
        {/* A small chip (8 Oct 2026): "2 commended in this match" beside
            the name wrapped the row over three lines. The sentence stays on
            hover. */}
        {commends > 0 && (
          <span className="mdetail__commends" title={t('match.commendsReceived').replace('{n}', String(commends))}>
            {commends === 1 ? t('match.commendOne') : t('match.commendsMany').replace('{n}', String(commends))}
          </span>
        )}
      </td>
      <td className="stat-table__num">{line.kills}</td>
      <td className="stat-table__num">{line.deaths}</td>
      <td className="stat-table__num">{line.deaths > 0 ? (line.kills / line.deaths).toFixed(2) : line.kills > 0 ? '∞' : '—'}</td>
      <td className="stat-table__num mdetail__hs">{hsKnown && line.kills > 0 ? `${Math.round((line.headshots / line.kills) * 100)}%` : '—'}</td>
      <td className="stat-table__num">{line.rounds > 0 ? Math.round(line.damage / line.rounds) : '—'}</td>
      <td className="stat-table__num stat-table__num--wide">
        {line.eloDelta === null ? (
          <span className="row__meta">{line.placement ? t('match.placement') : '—'}</span>
        ) : (
          <span
            className={line.eloDelta > 0 ? 'mdetail__up' : line.eloDelta < 0 ? 'mdetail__down' : ''}
            title={line.eloBefore !== null && line.eloAfter !== null ? `${line.eloBefore} → ${line.eloAfter}` : undefined}
          >
            {line.eloDelta > 0 ? `+${line.eloDelta}` : line.eloDelta}
          </span>
        )}
      </td>
      <td className="mdetail__actions-cell">
        {!compact ? (
          actions
        ) : line.you ? null : (
          <button
            type="button"
            className={`mdetail__more${open ? ' mdetail__more--open' : ''}`}
            aria-expanded={open}
            aria-label={t('match.col.actions')}
            title={t('match.col.actions')}
            onClick={() => setOpen((value) => !value)}
          >
            <span />
            <span />
            <span />
          </button>
        )}
      </td>
    </tr>
    {compact && open && !line.you && (
      <tr className="mdetail__actions-row">
        <td colSpan={columns}>{actions}</td>
      </tr>
    )}
    </>
  );
}
