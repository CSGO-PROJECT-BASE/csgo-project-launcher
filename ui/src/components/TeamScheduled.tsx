// NOT USED: matches that two teams agreed on for a day and time. The host answers
// that this has ended (team_service.cpp), because the league took its place.

import { useCallback, useEffect, useState } from 'react';

import { Button } from './Button';
import { Panel } from './Panel';
import { bridge } from '../bridge/bridge';
import { useBridgeEvent } from '../bridge/useBridge';
import { useTeamNav } from '../pages/teamNav';
import type { BridgeStatus, TeamScheduledMatch } from '../bridge/types';
import { useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import './TeamScheduled.css';

/**
 * League matches at a set date and time (25 Oct 2026).
 *
 * A manager picks a time for a scored match with another team; the other
 * team's managers accept it, decline it, or answer with another time. Once
 * agreed, both teams are reminded an hour before and told when to queue, and
 * from 15 minutes before to 30 minutes after the time the two fives pressing
 * LEAGUE are paired with each other at once. The host keeps them,
 * so nothing is lost if it restarts. Every time here is the viewer's own
 * local time; the host's notifications say UK time.
 */

/** "Sat 1 Nov, 20:00" in the viewer's own time. */
export function scheduleTimeText(seconds: number): string {
  return new Date(seconds * 1000).toLocaleString(undefined, {
    weekday: 'short',
    day: 'numeric',
    month: 'short',
    hour: '2-digit',
    minute: '2-digit',
  });
}

/** The value a datetime-local input wants, in local time. */
function localInputValue(seconds: number): string {
  const date = new Date(seconds * 1000);
  const pad = (value: number) => String(value).padStart(2, '0');
  return `${date.getFullYear()}-${pad(date.getMonth() + 1)}-${pad(date.getDate())}T${pad(date.getHours())}:${pad(date.getMinutes())}`;
}

/** Tomorrow at 20:00 local, the usual evening slot, as a starting point. */
function defaultTime(): number {
  const date = new Date();
  date.setDate(date.getDate() + 1);
  date.setHours(20, 0, 0, 0);
  return Math.floor(date.getTime() / 1000);
}

/** Pick a time (and for a new match, a note). Used to propose and to answer with another time. */
export function ScheduleForm({
  withNote,
  busy,
  submitLabel,
  onSubmit,
  onCancel,
}: {
  withNote: boolean;
  busy: boolean;
  submitLabel: string;
  onSubmit: (scheduledAt: number, note: string) => void;
  onCancel: () => void;
}) {
  const t = useT();
  const [value, setValue] = useState(() => localInputValue(defaultTime()));
  const [note, setNote] = useState('');
  const parsed = value ? Math.floor(new Date(value).getTime() / 1000) : NaN;
  const valid = Number.isFinite(parsed);
  return (
    <div className="sched-form">
      <label className="sched-form__field">
        <span className="overline">{t('tm.sched.when')}</span>
        <input
          className="field"
          type="datetime-local"
          value={value}
          min={localInputValue(Math.floor(Date.now() / 1000) + 15 * 60)}
          onChange={(event) => setValue(event.target.value)}
        />
      </label>
      {withNote && (
        <label className="sched-form__field sched-form__field--wide">
          <span className="overline">{t('tm.sched.note')}</span>
          <input
            className="field"
            type="text"
            maxLength={140}
            value={note}
            onChange={(event) => setNote(event.target.value)}
          />
        </label>
      )}
      <div className="sched-form__buttons">
        <Button variant="primary" disabled={busy || !valid} onClick={() => onSubmit(parsed, note.trim())}>
          {submitLabel}
        </Button>
        <Button disabled={busy} onClick={onCancel}>
          {t('tm.sched.cancel')}
        </Button>
      </div>
    </div>
  );
}

function statusKey(match: TeamScheduledMatch): MessageKey {
  if (match.status === 'pending') return match.yourTurn ? 'tm.sched.st.yourTurn' : 'tm.sched.st.theirTurn';
  if (match.status === 'accepted') return match.live ? 'tm.sched.st.live' : 'tm.sched.st.accepted';
  const keys: Record<string, MessageKey> = {
    declined: 'tm.sched.st.declined',
    withdrawn: 'tm.sched.st.withdrawn',
    called_off: 'tm.sched.st.calledOff',
    played: 'tm.sched.st.played',
    missed: 'tm.sched.st.missed',
    expired: 'tm.sched.st.expired',
  };
  return keys[match.status] ?? 'tm.sched.st.accepted';
}

function Pair({ match }: { match: TeamScheduledMatch }) {
  const { openTeam } = useTeamNav();
  return (
    <span className="row__name">
      <button type="button" className="player-link" onClick={() => openTeam(match.fromTeamId)}>
        [{match.fromTag}] {match.fromName}
      </button>
      <span className="sched__vs"> vs </span>
      <button type="button" className="player-link" onClick={() => openTeam(match.toTeamId)}>
        [{match.toTag}] {match.toName}
      </button>
    </span>
  );
}

/** Your own team's scheduled matches, with the answers a manager can give. */
export function TeamScheduledMatches({
  matches,
  manager,
  busy,
  run,
}: {
  matches: TeamScheduledMatch[];
  manager: boolean;
  busy: boolean;
  run: (work: () => Promise<{ message: string }>) => Promise<boolean>;
}) {
  const t = useT();
  const [proposing, setProposing] = useState<string | null>(null);
  if (matches.length === 0) return null;
  // Answers a planned match.
  const answer = (challengeId: string, value: 'accept' | 'decline' | 'withdraw' | 'call_off') =>
    void run(() => bridge.invoke('team/challenge-schedule-respond', { challengeId, answer: value }));

  return (
    <Panel title={t('tm.sched.title')} subtitle={t('tm.sched.subtitle')}>
      <ul className="rows">
        {matches.map((match) => {
          const open = match.status === 'pending' || match.status === 'accepted';
          return (
            <li key={match.challengeId} className={`row sched${match.live ? ' sched--live' : ''}${open ? '' : ' sched--closed'}`}>
              <div className="row__text">
                <Pair match={match} />
                <span className="row__meta">
                  <strong className="sched__when">{scheduleTimeText(match.scheduledAt)}</strong>
                  {' · '}
                  <span className={`sched__status sched__status--${match.status}`}>{t(statusKey(match))}</span>
                  {match.note ? ` · “${match.note}”` : ''}
                </span>
                {proposing === match.challengeId && (
                  <ScheduleForm
                    withNote={false}
                    busy={busy}
                    submitLabel={t('tm.sched.sendTime')}
                    onCancel={() => setProposing(null)}
                    onSubmit={(scheduledAt) =>
                      void run(() =>
                        bridge.invoke('team/challenge-schedule-respond', {
                          challengeId: match.challengeId,
                          answer: 'propose',
                          scheduledAt,
                        }),
                      ).then((done) => {
                        if (done) setProposing(null);
                      })
                    }
                  />
                )}
              </div>
              {manager && open && proposing !== match.challengeId && (
                <div className="row__actions">
                  {match.status === 'pending' && match.yourTurn && (
                    <>
                      <Button variant="primary" disabled={busy} onClick={() => answer(match.challengeId, 'accept')}>
                        {t('common.accept')}
                      </Button>
                      <Button disabled={busy} onClick={() => setProposing(match.challengeId)}>
                        {t('tm.sched.otherTime')}
                      </Button>
                      <Button variant="danger" disabled={busy} onClick={() => answer(match.challengeId, 'decline')}>
                        {t('common.decline')}
                      </Button>
                    </>
                  )}
                  {match.status === 'pending' && !match.yourTurn && (
                    <Button disabled={busy} onClick={() => answer(match.challengeId, 'withdraw')}>
                      {t('tm.withdraw')}
                    </Button>
                  )}
                  {match.status === 'accepted' && (
                    <Button variant="danger" disabled={busy} onClick={() => answer(match.challengeId, 'call_off')}>
                      {t('tm.sched.callOff')}
                    </Button>
                  )}
                </div>
              )}
            </li>
          );
        })}
      </ul>
    </Panel>
  );
}

/** Every agreed league match still to come, for everyone (the Leaderboard page). */
export function UpcomingLeagueMatches({ status }: { status: BridgeStatus }) {
  const t = useT();
  const [matches, setMatches] = useState<TeamScheduledMatch[] | null>(null);
  const read = useCallback(() => {
    bridge
      .invoke('team/challenges-upcoming')
      .then((result) => setMatches(result.matches ?? []))
      // An older host has no such action: the panel simply does not show.
      .catch(() => setMatches(null));
  }, []);
  useEffect(() => {
    if (status !== 'ready') return;
    read();
    const timer = window.setInterval(() => {
      if (document.visibilityState !== 'hidden') read();
    }, 60000);
    return () => window.clearInterval(timer);
  }, [status, read]);
  useBridgeEvent('team.update', read);

  if (!matches || matches.length === 0) return null;
  return (
    <Panel title={t('tm.sched.upcomingTitle')} subtitle={t('tm.sched.upcomingSub')}>
      <ul className="rows">
        {matches.map((match) => (
          <li key={match.challengeId} className={`row sched${match.live ? ' sched--live' : ''}`}>
            <div className="row__text">
              <Pair match={match} />
              <span className="row__meta">
                <strong className="sched__when">{scheduleTimeText(match.scheduledAt)}</strong>
                {match.live ? ` · ${t('tm.sched.st.liveShort')}` : ''}
              </span>
            </div>
          </li>
        ))}
      </ul>
    </Panel>
  );
}
