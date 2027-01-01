// Decides when the accept prompt shows, on any page.

import { useCallback, useEffect, useRef, useState } from 'react';

import { AcceptMatchPopup } from './AcceptMatchPopup';
import { bridge } from '../bridge/bridge';
import { useMatchmaking } from '../bridge/useBridge';
import { useSecondTick } from '../useSecondTick';
import type { BridgeStatus, MatchmakingState } from '../bridge/types';

interface MatchAcceptGateProps {
  status: BridgeStatus;
}

const READY_CHECK_PHASE = 'ready_check';

/**
 * How long past `readyEndsAt` a prompt is still believed, in seconds.
 *
 * The snapshot is kept on a failed read now (see useMatchmaking), which is what
 * stops a network blip taking the prompt off the screen mid-countdown. The cost
 * of keeping it is that a snapshot which STOPS updating stays on `ready_check`
 * forever -- and the popup does not unmount itself, it only disables Accept and
 * says "Time is up". Without this the player would be left holding a dead card
 * over the rest of the launcher.
 *
 * The host tears the check down at its own deadline, so a snapshot still
 * claiming `ready_check` well past that is stale by definition. The margin is
 * generous because `readyEndsAt` is the HOST's clock and `now` is this
 * machine's: a few seconds of skew must not cut a real prompt short.
 */
const READY_CHECK_STALE_GRACE_SECONDS = 10;

/** Fire-and-forget: a launcher sound must never be able to break the prompt. */
function playSound(id: string): void {
  void bridge.invoke('sound/play', { id }).catch(() => {});
}
function stopSound(id: string): void {
  void bridge.invoke('sound/stop', { id }).catch(() => {});
}

/**
 * The match ready-check, mounted once at the shell so it is above every page.
 *
 * A match can be found while the player is looking at their inventory or their
 * friends list, not only on the Play page -- so the prompt, and the sounds that
 * go with it, live here rather than inside Play.tsx. It reads the same
 * coordinator snapshot Play does (an extra `mm/state` read on each nudge, which
 * the coordinator answers idempotently) and renders nothing at all unless the
 * phase is `ready_check`.
 *
 * THE SOUNDS, and why they are driven from here:
 *
 *  - Entering `ready_check` starts "accept timer countdown.mp3" -- the launcher
 *    plays it natively, on this machine, for this player.
 *  - Leaving `ready_check` STOPS that clip first, and only then, if the lobby
 *    actually formed (phase advanced to the veto / a live lobby), plays
 *    "match found.mp3". Stopping before playing is what keeps the two from ever
 *    overlapping -- the countdown is silenced the instant the match is real, and
 *    the match-found sting lands into that silence.
 *  - Leaving `ready_check` for anything else (the check timed out, someone
 *    declined, the search was cancelled) stops the countdown and plays nothing.
 *
 * The transition is detected by comparing the new phase against the previous
 * one, so a run of identical `ready_check` snapshots (each teammate accepting)
 * re-triggers nothing.
 */
export function MatchAcceptGate({ status }: MatchAcceptGateProps) {
  const { mm, apply } = useMatchmaking(status);
  const phase = mm?.phase ?? null;
  const inReadyCheck = phase === READY_CHECK_PHASE;

  // On the host's clock: readyEndsAt is the host's, and a PC whose clock is
  // set by hand can be minutes out. Before this, a PC running a few minutes
  // fast never showed the prompt at all (its clock said the deadline had
  // passed), and one running slow counted from far too many seconds.
  const now = useSecondTick(inReadyCheck) + (mm?.clockOffset ?? 0);

  // The prompt is live while the host says so AND its deadline has not lapsed
  // beyond the grace above. A missing deadline (0) is treated as live rather
  // than as long expired -- the host always sends one, and defaulting the other
  // way would hide a real prompt over a malformed field.
  const promptLive =
    inReadyCheck &&
    (!mm || mm.readyEndsAt <= 0 || now < mm.readyEndsAt + READY_CHECK_STALE_GRACE_SECONDS);

  const [busy, setBusy] = useState(false);
  const [error, setError] = useState<string | null>(null);

  // The phase the last snapshot carried, so a transition can be told from a
  // repeat. Null until the first snapshot lands, and null covers a dropped read
  // -- neither is treated as a transition.
  const prevPhase = useRef<string | null>(null);

  useEffect(() => {
    const previous = prevPhase.current;
    if (phase === null) {
      // A dropped read is not a transition: keep whatever is playing and wait
      // for the next nudge rather than cutting the countdown on a blip.
      return;
    }

    if (phase === READY_CHECK_PHASE && previous !== READY_CHECK_PHASE) {
      playSound('accept-timer');
    } else if (previous === READY_CHECK_PHASE && phase !== READY_CHECK_PHASE) {
      // Always silence the countdown first, so it can never sound under the
      // match-found sting.
      stopSound('accept-timer');
      // The lobby actually formed -- everyone accepted and the veto is next.
      // Anything else (searching / idle / failed) is a check that fell through,
      // and gets no sound.
      const formed = phase === 'veto' || phase === 'changing_map' || mm?.lobbyLive === true;
      if (formed) {
        playSound('match-found');
      }
    }

    prevPhase.current = phase;
  }, [phase, mm?.lobbyLive]);

  // A prompt that lapsed while the phase is still `ready_check` is a snapshot
  // that stopped updating. The phase-transition effect above cannot see that --
  // nothing transitioned -- so the countdown would keep looping under a card
  // that is no longer shown. Silence it here, on the same condition that stops
  // rendering it.
  useEffect(() => {
    if (inReadyCheck && !promptLive) {
      stopSound('accept-timer');
    }
  }, [inReadyCheck, promptLive]);

  // If this gate ever unmounts mid-check (status drops), make sure the launcher
  // is not left looping the countdown with no prompt on screen.
  useEffect(() => {
    return () => {
      if (prevPhase.current === READY_CHECK_PHASE) {
        stopSound('accept-timer');
      }
    };
  }, []);

  const respond = useCallback(
    (command: 'mm/accept' | 'mm/decline') => {
      setBusy(true);
      setError(null);
      bridge
        .invoke(command)
        .then((next: MatchmakingState) => apply(next))
        .catch((reason: unknown) => {
          setError(reason instanceof Error ? reason.message : String(reason));
        })
        .finally(() => setBusy(false));
    },
    [apply],
  );

  // Clear a stale error once the prompt is gone, so it does not flash on the
  // next match.
  useEffect(() => {
    if (!inReadyCheck) setError(null);
  }, [inReadyCheck]);

  if (!mm || !promptLive) {
    return null;
  }

  return (
    <AcceptMatchPopup
      mm={mm}
      now={now}
      busy={busy}
      error={error}
      onAccept={() => respond('mm/accept')}
      onDecline={() => respond('mm/decline')}
    />
  );
}
