// The Missions page: the weekly missions, how far you are and claiming what
// you earned.

import { useCallback, useEffect, useMemo, useState } from 'react';

import { Button } from '../components/Button';
import { Panel } from '../components/Panel';
import { bridge } from '../bridge/bridge';
import { useMissions } from '../bridge/useBridge';
import type { BridgeStatus, MissionSummary } from '../bridge/types';
import type { MessageKey } from '../i18n/catalog';
import { useT } from '../i18n/i18n';
import './Missions.css';

interface MissionsProps {
  status: BridgeStatus;
}

/**
 * Ported from GraphicalClient::draw_missions.
 *
 * Same board, same order: an overall progress card, then the PLAY and WIN
 * tracks side by side on a wide window and stacked on a narrow one.
 *
 * Nothing here computes anything. The catalog, each mission's progress,
 * whether it is complete and whether it has been paid are all decided on the
 * community host -- progress from the match results the game server reports,
 * claims from the wallet ledger, rewards from the admin's table -- and arrive
 * over `missions/list`. This file only decides where they sit on screen and
 * which command a button sends. The two "Simulate" buttons the GDI board
 * carried are gone for good: the counters they moved were the only thing the
 * board ever read, which is why it sat at 0 / 75 through real matches.
 *
 * CLAIMING. Opening this page used to pay out every finished mission
 * automatically, which made the board a receipt: there was no state a card
 * could be in that a player could do anything about, and the reward arrived as
 * a number that had already changed. A finished mission is now CLAIMABLE and
 * stays that way until the player presses the button. Three states per card --
 * in progress, ready to claim, claimed -- and the middle one is why the page
 * exists.
 */

interface ProgressBarProps {
  value: number;
  max: number;
  tone: 'accent' | 'success';
}

/** The web equivalent of draw_progress_bar: a track, a fill, and nothing else. */
function ProgressBar({ value, max, tone }: ProgressBarProps) {
  // max is never zero for a real mission, but a divide-by-zero here would
  // render as NaN% and silently blank the bar rather than error.
  const percent = max > 0 ? Math.round((Math.min(value, max) / max) * 100) : 0;
  return (
    <div
      className={`bar bar--${tone}`}
      role="progressbar"
      aria-label={`${Math.min(value, max)} / ${max}`}
      aria-valuenow={value}
      aria-valuemin={0}
      aria-valuemax={max}
    >
      <div className="bar__fill" style={{ width: `${percent}%` }} />
    </div>
  );
}

function MissionCard({
  mission,
  busy,
  onClaim,
}: {
  mission: MissionSummary;
  busy: boolean;
  onClaim: (mission: MissionSummary) => void;
}) {
  const t = useT();
  const state = mission.claimable ? 'claimable' : mission.claimed ? 'claimed' : 'active';
  return (
    <article className={`mission mission--${state}`}>
      <div className="mission__top">
        <h3 className="mission__title">{mission.title}</h3>
        <span className="mission__rewards">
          <span className="mission__reward">{mission.reward}</span>
          {/* Season Pass Stars (6 Nov 2026), paid with the money. The host
              says how many; none is drawn as nothing. */}
          {(mission.rewardStars ?? 0) > 0 && (
            <span className="mission__reward mission__reward--stars" title={t('missions.starsTitle')}>
              {t('missions.stars').replace('{n}', String(mission.rewardStars))}
            </span>
          )}
        </span>
      </div>
      <p className="mission__description">{mission.description}</p>
      <div className="mission__progress">
        <ProgressBar
          value={mission.progress}
          max={mission.target}
          tone={mission.complete ? 'success' : 'accent'}
        />
        <span className="mission__count">
          {mission.progress} / {mission.target}
        </span>
      </div>

      {/* The footer only exists once the objective is met. An in-progress card
          shows its bar and nothing else, so a board of thirty missions is not
          also a board of thirty disabled buttons. */}
      {mission.claimable && (
        <Button
          variant="primary"
          className="mission__claim"
          disabled={busy}
          onClick={() => onClaim(mission)}
        >
          {busy
            ? t('soc.missions.claiming')
            : t('soc.missions.claimReward').replace('{reward}', mission.reward)}
        </Button>
      )}
      {mission.claimed && (
        <p className="mission__claimed">
          <span aria-hidden="true">✓</span> {t('missions.claimed')}
        </p>
      )}
    </article>
  );
}

interface TrackProps {
  label: string;
  missions: MissionSummary[];
  busy: ReadonlySet<number>;
  onClaim: (mission: MissionSummary) => void;
}

/** "5h 20m" or "3d 4h" until a unix time, with the units in the player's language. */
function untilText(resetsAt: number, t: (key: MessageKey) => string): string {
  const seconds = Math.max(0, resetsAt - Math.floor(Date.now() / 1000));
  const days = Math.floor(seconds / 86400);
  const hours = Math.floor((seconds % 86400) / 3600);
  const minutes = Math.floor((seconds % 3600) / 60);
  const d = t('time.daysShort');
  const h = t('time.hoursShort');
  const m = t('time.minutesShort');
  if (days > 0) return `${days}${d} ${hours}${h}`;
  if (hours > 0) return `${hours}${h} ${minutes}${m}`;
  return `${minutes}${m}`;
}

// The daily or the weekly missions.
function Track({ label, missions, busy, onClaim }: TrackProps) {
  const t = useT();
  const done = missions.filter((mission) => mission.complete).length;
  const ready = missions.filter((mission) => mission.claimable).length;
  return (
    <section className="track">
      <header className="track__header">
        <span className="overline track__label">{label}</span>
        {/* The count of what is WAITING leads, because that is the actionable
            number; the completed count follows it. */}
        {ready > 0 && (
          <span className="track__ready">{t('soc.missions.toClaim').replace('{n}', String(ready))}</span>
        )}
        <span className="track__count">
          {done} / {missions.length}
        </span>
      </header>
      {missions.map((mission) => (
        <MissionCard
          key={mission.id}
          mission={mission}
          busy={busy.has(mission.id)}
          onClaim={onClaim}
        />
      ))}
    </section>
  );
}

export function Missions({ status }: MissionsProps) {
  const { board, error, refresh } = useMissions(status);
  const [busy, setBusy] = useState<ReadonlySet<number>>(new Set());
  const [notice, setNotice] = useState<string | null>(null);
  // 7 Oct 2026: missions whose claim has answered but whose board has not
  // been read again yet. The Claim button used to come back in that gap,
  // still saying "Claim", and a second press sent a second claim.
  const [settling, setSettling] = useState<ReadonlySet<number>>(new Set());
  useEffect(() => {
    setSettling((previous) => (previous.size === 0 ? previous : new Set()));
  }, [board]);
  const held = useMemo(() => new Set([...busy, ...settling]), [busy, settling]);

  // Claims a mission.
  const claim = useCallback(
    (mission: MissionSummary) => {
      setBusy((previous) => new Set(previous).add(mission.id));
      setNotice(null);
      bridge
        .invoke('missions/claim', { missionId: mission.id })
        .then((result) => {
          setNotice(result.message);
          // Re-read rather than patching the card locally: the wallet and the
          // claimed flag both live natively, and a local edit is a second
          // opinion about state the launcher owns.
          refresh();
        })
        .catch((reason: unknown) => {
          setNotice(reason instanceof Error ? reason.message : String(reason));
          // A claim that failed because it was ALREADY claimed means this
          // board is stale, so re-reading is the right response to the error
          // as well as to success.
          refresh();
        })
        .finally(() => {
          setSettling((previous) => new Set(previous).add(mission.id));
          setBusy((previous) => {
            const next = new Set(previous);
            next.delete(mission.id);
            return next;
          });
        });
    },
    [refresh],
  );

  // Split once per board rather than filtering twice inside the render.
  const t = useT();
  const tracks = useMemo(() => {
    const missions = board?.missions ?? [];
    const lifetime = missions.filter((mission) => (mission.period ?? 'lifetime') === 'lifetime');
    return {
      play: lifetime.filter((mission) => mission.track === 'play'),
      win: lifetime.filter((mission) => mission.track === 'win'),
      lifetime,
      repeating: missions.filter((mission) => mission.period === 'daily' || mission.period === 'weekly'),
    };
  }, [board]);

  // The "Resets in" countdown ticks, and when a reset passes the board is
  // read again, so yesterday's claimed daily mission does not keep showing
  // "Claimed" (and the countdown "0m") until something else refreshes it.
  const [, setTick] = useState(0);
  useEffect(() => {
    if (tracks.repeating.length === 0) return;
    const timer = window.setInterval(() => {
      setTick((tick) => tick + 1);
      const now = Math.floor(Date.now() / 1000);
      if (tracks.repeating.some((mission) => (mission.resetsAt ?? 0) > 0 && (mission.resetsAt ?? 0) <= now)) {
        refresh();
      }
    }, 30_000);
    return () => window.clearInterval(timer);
  }, [tracks.repeating, refresh]);

  if (error) {
    return (
      <Panel title={t('nav.missions')}>
        <div className="empty-state">
          <p className="overline empty-state__title">{t('soc.missions.unavailable')}</p>
          <p className="empty-state__detail">{error}</p>
        </div>
      </Panel>
    );
  }

  if (board === null) {
    return (
      <Panel title={t('nav.missions')}>
        <div className="empty-state">
          <p className="overline empty-state__title">
            {status === 'ready' ? t('common.loading') : t('soc.notConnected')}
          </p>
          <p className="empty-state__detail">
            {status === 'ready'
              ? t('soc.missions.reading')
              : t('soc.missions.notConnectedDetail')}
          </p>
        </div>
      </Panel>
    );
  }

  if (!board.signedIn) {
    return (
      <Panel title={t('nav.missions')}>
        <div className="empty-state">
          <p className="overline empty-state__title">{t('soc.missions.notSignedIn')}</p>
          <p className="empty-state__detail">{t('soc.missions.signInDetail')}</p>
        </div>
      </Panel>
    );
  }

  // The overall bar is the lifetime board: repeating missions start again and
  // would make "completed" go backwards every morning.
  const completed = tracks.lifetime.filter((mission) => mission.complete).length;
  const total = tracks.lifetime.length;
  const readyCount = board.missions.filter((mission) => mission.claimable).length;
  // 25 Oct 2026: the season missions start again with each new season. The
  // host says when (0 from an older host, and then nothing is said).
  const seasonResetsAt = tracks.lifetime.reduce((latest, mission) => Math.max(latest, mission.resetsAt ?? 0), 0);

  return (
    <>
      <Panel
        title={t('missions.overall')}
        subtitle={t('soc.missions.overallNote')}
        actions={
          <span className="overall__count">
            {t('soc.missions.completed')
              .replace('{done}', String(completed))
              .replace('{total}', String(total))}
          </span>
        }
      >
        <ProgressBar value={completed} max={total} tone="success" />
        {/* The host's own counts, unclamped, so a player can check the bars
            against the numbers. Matches you left before the end are not in
            either figure. */}
        {board.played !== undefined && (
          <p className="overall__record">
            {t(board.perSeason === false ? 'missions.recordSoFar' : 'soc.missions.record')
              .replace('{played}', String(board.played))
              .replace('{won}', String(board.won ?? 0))}
          </p>
        )}
        {seasonResetsAt > Math.floor(Date.now() / 1000) && (
          <p className="overall__record">
            {t(board.perSeason === false ? 'missions.seasonResetsFirst' : 'missions.seasonResets').replace(
              '{time}',
              untilText(seasonResetsAt, t),
            )}
          </p>
        )}
        <p className="overall__wallet">
          {t('soc.missions.available').replace('{amount}', board.wallet ?? '--')}
          {/* What is owed, said once at the top, so a player does not have to
              scroll thirty cards to find out whether anything is waiting. The
              total comes from the launcher already formatted -- see
              MissionsView.ready. */}
          {readyCount > 0 && board.ready && (
            <span className="overall__claimed">
              {' '}&middot; {t('soc.missions.readyToClaim').replace('{amount}', board.ready)}
            </span>
          )}
        </p>
        {notice && <p className="notice">{notice}</p>}
      </Panel>

      {tracks.repeating.length > 0 && (
        <Panel title={t('missions.repeating')} subtitle={t('missions.repeatingNote')}>
          <div className="repeating">
            {tracks.repeating.map((mission) => (
              <div key={mission.id} className="repeating__item">
                <span className="overline repeating__reset">
                  {t('missions.resetsIn')} {untilText(mission.resetsAt ?? 0, t)}
                </span>
                <MissionCard mission={mission} busy={held.has(mission.id)} onClaim={claim} />
              </div>
            ))}
          </div>
        </Panel>
      )}

      <div className="tracks">
        <Track label={t('soc.missions.play')} missions={tracks.play} busy={held} onClaim={claim} />
        <Track label={t('soc.missions.win')} missions={tracks.win} busy={held} onClaim={claim} />
      </div>
    </>
  );
}
