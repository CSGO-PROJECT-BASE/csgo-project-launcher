import './ConnectTimer.css';
import { useT } from '../i18n/i18n';

/**
 * The connect countdown, shown beside CONNECT once the server is ready.
 *
 * The game server gives every player five minutes (csgop_time_to_start) from the
 * moment the match server comes up to actually connect and ready up. If that
 * window closes with anyone still missing, the server cancels the match and
 * kicks everyone -- so this clock is not decoration, it is the deadline a player
 * is racing. This component only DISPLAYS it: `startedAt` is when CONNECT first
 * appeared and `now` is the shared one-second tick, both handed down from Play,
 * so there is no timer of its own to drift against the veto clock beside it.
 */
const CONNECT_WINDOW_SECONDS = 5 * 60;

function clock(seconds: number): string {
  const safe = Math.max(0, seconds);
  const m = Math.floor(safe / 60);
  const s = safe % 60;
  return `${m}:${s < 10 ? '0' : ''}${s}`;
}

interface ConnectTimerProps {
  /** Unix seconds when the server became ready / CONNECT appeared. */
  startedAt: number;
  /** The shared ticking clock, in unix seconds. */
  now: number;
  /** Override the window length; defaults to the server's five minutes. */
  windowSeconds?: number;
  /**
   * How many players the match needs and how many are in the game. The server
   * waits up to two minutes more for players who are still loading (22 Dec
   * 2026), so past the five minutes this says how many it is waiting for.
   * By number, never by name. 0 needed = the host does not say.
   */
  expected?: number;
  here?: number;
}

// The clock that counts down while players join.
export function ConnectTimer({ startedAt, now, windowSeconds = CONNECT_WINDOW_SECONDS, expected = 0, here = 0 }: ConnectTimerProps) {
  const t = useT();
  const remaining = Math.max(0, startedAt + windowSeconds - now);
  const expired = remaining === 0;
  if (expired && expected > 0) {
    // Everybody is in: the match is starting and there is nothing to wait for.
    if (here >= expected) return null;
    return (
      <span className="ctimer ctimer--normal" role="timer" aria-live="polite">
        <span className="ctimer__label">{t('ply.connect.waitingFor').replace('{n}', String(expected - here))}</span>
      </span>
    );
  }
  // The last minute is where a player who wandered off needs to feel the
  // pressure, so it gets the warning tone; a closed window gets the failed tone.
  const tone = expired ? 'expired' : remaining <= 60 ? 'urgent' : 'normal';

  return (
    <span className={`ctimer ctimer--${tone}`} role="timer" aria-live="polite">
      <span className="ctimer__count">{clock(remaining)}</span>
      {/* A sentence, so sentence text (8 Oct 2026), not spaced capitals. */}
      <span className="ctimer__label">
        {expired ? t('ply.connect.closed') : t('ply.connect.left')}
      </span>
    </span>
  );
}
