// The Major page.

import { useCallback, useEffect, useMemo, useRef, useState } from 'react';

import { Button } from '../components/Button';
import { Panel } from '../components/Panel';
import { MajorBracket, emptyBracket } from '../components/MajorBracket';
import type { BracketRound } from '../components/MajorBracket';
import { MajorTimesGrid } from '../components/MajorTimesGrid';
import type { PageId } from '../components/Sidebar';
import { TeamRewardsTable } from '../components/TeamRewardsTable';
import { TeamSeasonBanner } from '../components/TeamSeasonBanner';
import { bridge } from '../bridge/bridge';
import { useTeamSeasons } from '../bridge/useBridge';
import type {
  AuctionFeatures,
  BridgeStatus,
  MajorInfo,
  MajorMatchEntry,
  MajorRange,
  MajorState,
  TeamAvailabilityBlock,
  TeamRewards,
} from '../bridge/types';
import { formatMoney } from '../money';
import type { MoneyFormat } from '../money';
import { useI18n, useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import { auctionScope } from '../auctionScope';
import './Major.css';

interface MajorProps {
  status: BridgeStatus;
  /** To send a team whose match is open to the Play page. */
  onNavigate?: (page: PageId) => void;
}

type MajorTab = 'bracket' | 'rewards';

const USD: MoneyFormat = { code: 'USD', symbol: '$', rateFromUsd: 1, decimals: 2 };

/**
 * The Major tab: the eight-team bracket that plays out after each team
 * season, and (8 Oct 2026) what each placement in it pays. The bracket is
 * drawn now, empty, so everyone sees the shape of what the season leads to;
 * seeding, scheduling and the match waiting room fill it in with steps 4
 * and 5 of the team-mode work order. The Rewards tab is live: it is the
 * table an admin edits under Admin -> Major. Only mounted while the host's
 * gate check passes.
 */
export function Major({ status, onNavigate }: MajorProps) {
  const t = useT();
  const { seasons } = useTeamSeasons(status);
  const running = seasons?.current ?? null;
  const [tab, setTab] = useState<MajorTab>('bracket');
  const [rewards, setRewards] = useState<TeamRewards | null>(null);
  const [rewardsError, setRewardsError] = useState<string | null>(null);
  // The auction house's rules, for the pool note (what percent feeds it).
  // Optional: an older host has no auction route, and the note is then quiet.
  const [auctionRules, setAuctionRules] = useState<AuctionFeatures | null>(null);
  // The Major itself (10 Nov 2026): bracket, times, the viewer's team.
  const [major, setMajor] = useState<MajorState | null>(null);
  const [majorError, setMajorError] = useState<string | null>(null);
  // 10 Nov 2026 sweep: only the newest read is shown, so a slow older answer
  // (the minute timer) cannot land after a save and put the old times back.
  const majorTicket = useRef(0);
  const readMajor = useCallback(() => {
    majorTicket.current += 1;
    const ticket = majorTicket.current;
    bridge
      .invoke('team/major-state')
      .then((result) => {
        if (ticket !== majorTicket.current) return;
        setMajor(result);
        setMajorError(null);
      })
      .catch((reason: unknown) => {
        if (ticket !== majorTicket.current) return;
        setMajorError(reason instanceof Error ? reason.message : String(reason));
      });
  }, []);
  useEffect(() => {
    if (status !== 'ready') return;
    readMajor();
    const stop = bridge.on('team.update', readMajor);
    // The open window and the countdowns move with the clock. Not while the
    // page is hidden behind a game (10 Nov 2026 sweep); it is read again the
    // moment the page is shown.
    const timer = window.setInterval(() => {
      if (document.visibilityState !== 'hidden') readMajor();
    }, 60_000);
    const onShow = () => {
      if (document.visibilityState === 'visible') readMajor();
    };
    document.addEventListener('visibilitychange', onShow);
    return () => {
      stop();
      window.clearInterval(timer);
      document.removeEventListener('visibilitychange', onShow);
    };
  }, [status, readMajor]);

  useEffect(() => {
    if (status !== 'ready') return;
    let cancelled = false;
    const read = () => {
      bridge
        .invoke('team/rewards')
        .then((result) => {
          if (!cancelled) {
            setRewards(result);
            setRewardsError(null);
          }
        })
        .catch((reason: unknown) => {
          if (!cancelled) setRewardsError(reason instanceof Error ? reason.message : String(reason));
        });
      bridge
        .invoke('auction/features')
        .then((result) => {
          if (!cancelled) setAuctionRules(result);
        })
        .catch(() => undefined);
    };
    read();
    const stopTeam = bridge.on('team.update', read);
    // Only the pool and the rules are on this page (22 Oct 2026); a bid or a
    // listing somewhere does not change either.
    const stopAuction = bridge.on('auction.update', (payload) => {
      const scope = auctionScope(payload);
      if (scope === '' || scope === 'pool' || scope === 'config') read();
    });
    return () => {
      cancelled = true;
      stopTeam();
      stopAuction();
    };
  }, [status]);

  return (
    <>
      <TeamSeasonBanner status={status} />
      <Panel
        title={
          major?.found && major.major
            ? t('tm.major.titleSeason').replace('{season}', major.major.seasonName)
            : running
              ? t('tm.major.titleSeason').replace('{season}', running.name)
              : t('nav.major')
        }
        subtitle={
          running
            ? t('tm.major.subtitleRunning')
            : t('tm.major.subtitleIdle')
        }
      >
        {/* The prize pool (10 Oct 2026): fed by the auction house, paid out
            by placement when the Major is decided. Shown on both tabs. */}
        {rewards && rewards.poolCents >= 0 && (
          <div className="major__pool">
            <div className="major__pool-text">
              <span className="overline">{t('tm.major.pool')}</span>
              <span className="major__pool-amount">{formatMoney(rewards.poolCents, rewards.money)}</span>
            </div>
            <p className="row__meta row__meta--wrap major__pool-note">
              {t('tm.major.poolNote')
                .replace('{pool}', String(auctionRules?.poolPercent ?? 5))
                .replace('{qs}', String(auctionRules?.quickSellPoolPercent ?? 3))}
            </p>
          </div>
        )}
        <nav className="tabs" aria-label={t('nav.major')} style={{ marginBottom: 'var(--space-4)' }}>
          {(['bracket', 'rewards'] as const).map((id) => (
            <button
              key={id}
              type="button"
              className={`tab${tab === id ? ' tab--current' : ''}`}
              aria-current={tab === id ? 'page' : undefined}
              onClick={() => setTab(id)}
            >
              {t(id === 'bracket' ? 'tm.tab.bracket' : 'tm.tab.rewards')}
            </button>
          ))}
        </nav>
        {tab === 'bracket' ? (
          major?.found && major.major ? (
            <MajorLive state={major} onChanged={readMajor} onNavigate={onNavigate} />
          ) : (
            <>
              {majorError && <p className="notice notice--warning">{majorError}</p>}
              <MajorBracket rounds={emptyBracket(t)} />
              {/* Wraps: the note is a full sentence and was cut to "Schedulin..." (8 Oct 2026). */}
              <p className="row__meta row__meta--wrap" style={{ marginTop: 'var(--space-4)' }}>
                {t('mj.howItWorks')}
              </p>
            </>
          )
        ) : (
          <TeamRewardsTable
            kind="major"
            tiers={rewards ? rewards.major : null}
            money={rewards?.money ?? USD}
            poolCents={rewards?.poolCents}
            error={rewardsError}
          />
        )}
      </Panel>
    </>
  );
}

// ---------------------------------------------------------------------------
// The Major as it happens (10 Nov 2026)
// ---------------------------------------------------------------------------

const ROUND_TITLE: Record<string, MessageKey> = {
  quarter: 'tm.major.quarterFinals',
  semi: 'tm.major.semiFinals',
  final: 'tm.major.final',
};

/** One match of a round: "quarter-final", not "quarter-finals". */
const ROUND_ONE: Record<string, MessageKey> = {
  quarter: 'mj.one.quarter',
  semi: 'mj.one.semi',
  final: 'mj.one.final',
};

function useWhen() {
  const { locale } = useI18n();
  return useCallback(
    (seconds: number) =>
      seconds
        ? new Date(seconds * 1000).toLocaleString(locale, {
            weekday: 'short',
            day: 'numeric',
            month: 'short',
            hour: '2-digit',
            minute: '2-digit',
          })
        : '',
    [locale],
  );
}

function teamLabel(info: MajorInfo, seed: number): string {
  const team = info.teams.find((entry) => entry.seed === seed);
  return team ? team.name : '';
}

function MajorLive({
  state,
  onChanged,
  onNavigate,
}: {
  state: MajorState;
  onChanged: () => void;
  onNavigate?: (page: PageId) => void;
}) {
  const t = useT();
  const when = useWhen();
  const info = state.major as MajorInfo;
  const viewer = state.viewer ?? { seed: 0, canEditTimes: false, isAdmin: false };
  const [busy, setBusy] = useState(false);
  const [message, setMessage] = useState<string | null>(null);
  const [weekly, setWeekly] = useState<TeamAvailabilityBlock[] | null>(null);
  const myTeam = info.teams.find((team) => team.seed === viewer.seed);

  useEffect(() => {
    if (!myTeam || !viewer.canEditTimes) return;
    let cancelled = false;
    bridge
      .invoke('team/availability-get', { teamId: myTeam.teamId })
      .then((result) => {
        if (!cancelled) setWeekly(result.availability);
      })
      .catch(() => undefined);
    return () => {
      cancelled = true;
    };
  }, [myTeam?.teamId, viewer.canEditTimes]);

  const rounds: BracketRound[] = useMemo(() => {
    const out: BracketRound[] = [];
    for (let round = 1; round <= info.rounds; round += 1) {
      const matches = info.matches.filter((match) => match.round === round).sort((a, b) => a.slot - b.slot);
      const key = matches[0]?.roundKey ?? 'round';
      out.push({
        title: ROUND_TITLE[key] ? t(ROUND_TITLE[key]) : t('mj.round').replace('{n}', String(round)),
        matches: matches.map((match) => {
          const slot = (seed: number, score: number) => {
            const team = info.teams.find((entry) => entry.seed === seed);
            return team
              ? {
                  teamId: team.teamId,
                  name: team.name,
                  tag: team.tag,
                  seed: team.seed,
                  score: match.status === 'done' && !match.bye ? score : undefined,
                  winner: match.status === 'done' && match.winner === seed,
                }
              : {};
          };
          const state =
            match.status === 'live' || match.open ? 'live' : match.status === 'done' ? 'done' : match.status === 'scheduled' ? 'scheduled' : undefined;
          return {
            id: `m${match.matchNo}`,
            a: slot(match.seedA, match.scoreA),
            b: slot(match.seedB, match.scoreB),
            when: matchWhen(match),
            state,
          };
        }),
      });
    }
    return out;
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [info, t, when]);

  function matchWhen(match: MajorMatchEntry): string {
    const bo = t('mj.bestOf').replace('{n}', String(match.bestOf));
    if (match.bye) return t('mj.bye');
    if (match.status === 'done') return match.winner ? t('mj.done') : '';
    if (match.status === 'live') return `${t('mj.liveNow')} · ${bo}`;
    if (match.status === 'stuck') return t('mj.needsAdmin');
    if (match.open) return `${t('mj.openNow')} · ${bo}`;
    if (match.status === 'scheduled') return `${when(match.scheduledAt)} · ${bo}`;
    if (match.seedA && match.seedB) return t('mj.findingTime');
    return t('tm.major.tbd');
  }

  // The viewer's team's next match, if it still has one.
  const myMatch = viewer.seed
    ? info.matches.find(
        (match) => (match.seedA === viewer.seed || match.seedB === viewer.seed) && match.status !== 'done' && !match.bye,
      )
    : undefined;
  const opponentSeed = myMatch ? (myMatch.seedA === viewer.seed ? myMatch.seedB : myMatch.seedA) : 0;
  const champion = info.teams.find((team) => team.place === 1);

  const saveTimes = (ranges: MajorRange[]) => {
    setBusy(true);
    setMessage(null);
    bridge
      .invoke('team/major-times-set', { ranges })
      .then((result) => {
        setMessage(result.message);
        onChanged();
      })
      .catch((reason: unknown) => setMessage(reason instanceof Error ? reason.message : String(reason)))
      .finally(() => setBusy(false));
  };

  const headline =
    info.status === 'times'
      ? t('mj.status.times').replace('{deadline}', when(info.timesDeadline)).replace('{until}', when(info.finalBy))
      : info.status === 'running'
        ? t('mj.status.running').replace('{until}', when(info.finalBy))
        : info.status === 'finished'
          ? champion
            ? t('mj.status.won').replace('{team}', champion.name).replace('{season}', info.seasonName)
            : t('mj.status.finished')
          : info.note || t('mj.status.cancelled');

  return (
    <>
      <p className={`notice ${info.status === 'finished' ? 'notice--positive' : 'notice--neutral'} major__headline`}>
        {headline}
      </p>

      {myTeam && (
        <div className="major__mine">
          <p className="overline">{t('mj.yourTeam').replace('{team}', myTeam.name).replace('{seed}', String(myTeam.seed))}</p>
          {myTeam.out ? (
            <p className="row__meta row__meta--wrap">
              {myTeam.place > 0 ? t('mj.youFinished').replace('{place}', String(myTeam.place)) : t('mj.youAreOut')}
            </p>
          ) : myMatch ? (
            <>
              <p className="major__next">
                {t('mj.nextMatch')
                  .replace('{round}', t(ROUND_ONE[myMatch.roundKey] ?? 'mj.match'))
                  .replace('{team}', opponentSeed ? teamLabel(info, opponentSeed) : t('tm.major.tbd'))
                  .replace('{bo}', String(myMatch.bestOf))}
              </p>
              <p className="row__meta row__meta--wrap">
                {myMatch.open
                  ? t('mj.openDetail').replace('{closes}', when(myMatch.windowClosesAt))
                  : myMatch.status === 'scheduled'
                    ? t('mj.scheduledDetail')
                        .replace('{when}', when(myMatch.scheduledAt))
                        .replace('{opens}', when(myMatch.windowOpensAt))
                        .replace('{forfeit}', String(state.forfeitMinutes))
                    : myMatch.status === 'live'
                      ? t('mj.liveDetail')
                      : myMatch.status === 'stuck'
                        ? t('mj.stuckDetail')
                        : t('mj.waitingDetail')}
                {myMatch.fallback && myMatch.status === 'scheduled' ? ` ${t('mj.fallbackDetail')}` : ''}
              </p>
              {myMatch.open && (
                <div className="major__play">
                  <Button variant="primary" onClick={() => onNavigate?.('play')}>
                    {t('mj.goPlay')}
                  </Button>
                  <span className="row__meta">
                    {(myMatch.seedA === viewer.seed ? myMatch.queuedA : myMatch.queuedB)
                      ? t('mj.youQueued')
                      : t('mj.notQueued')}
                  </span>
                </div>
              )}
            </>
          ) : null}
        </div>
      )}

      {myTeam && !myTeam.out && (info.status === 'times' || info.status === 'running') && (
        <div className="major__times">
          <p className="overline">{t('mj.times.title')}</p>
          <p className="row__meta row__meta--wrap">
            {viewer.canEditTimes
              ? info.status === 'times'
                ? t('mj.times.captain').replace('{deadline}', when(info.timesDeadline))
                : t('mj.times.captainLate')
              : t('mj.times.member')}
          </p>
          <MajorTimesGrid
            from={Math.max(info.timesDeadline, state.now)}
            until={info.finalBy}
            ranges={myTeam.times ?? []}
            editable={viewer.canEditTimes}
            busy={busy}
            weekly={weekly}
            onSave={saveTimes}
          />
          {message && <p className="notice notice--neutral">{message}</p>}
        </div>
      )}

      <MajorBracket rounds={rounds} />
      <p className="row__meta row__meta--wrap" style={{ marginTop: 'var(--space-4)' }}>
        {t('mj.howItWorks')}
      </p>
    </>
  );
}

