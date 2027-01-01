// The map ban.

import { useCallback, useEffect, useRef, useState } from 'react';

import { Panel } from '../components/Panel';
import { PlayerLink } from '../components/PlayerLink';
import { Button } from '../components/Button';
import { LeaveMatchDialog } from '../components/LeaveMatchDialog';
import { ConnectTimer } from '../components/ConnectTimer';
import { RoleChip } from '../components/RoleChip';
import { bridge } from '../bridge/bridge';
import { mapImageUrl } from '../assets';
import type { MatchmakingState, VetoChatLine, VetoMap } from '../bridge/types';
import { useT } from '../i18n/i18n';
import { errorText, explainLaunchError, offerLaunchHelp } from '../launchErrors';
import './Veto.css';

interface VetoProps {
  mm: MatchmakingState | null;
  /** Seconds since the epoch, ticking, so the turn clock moves. */
  now: number;
  /**
   * Unix seconds the server became ready (CONNECT appeared), or null before it
   * does. The HOST's stamp, carried down through Play, so the countdown is the
   * same one the game server is running and does not restart when this page is
   * navigated away from, when the game closes, or when the launcher does.
   */
  serverReadyAt: number | null;
  onChanged: (next: MatchmakingState) => void;
}

/**
 * The turn clock, as thirty blocks that go out one a second.
 *
 * This is the classic client's veto timer, brought back. A bare "27" told a
 * captain the number but not the FEELING of the number: the whole point of the
 * original was that you could see the row emptying out of the corner of your
 * eye while you were still looking at the maps, and know without reading
 * anything that you were running out of time.
 *
 * ENTIRELY CSS, and that is what makes it smooth.
 *
 * There is no interval and no requestAnimationFrame anywhere in here. A JS
 * timer at 1Hz makes the row jump a whole block at whatever moment the tick
 * lands -- which is not the same moment the second actually turns over, so it
 * drifts and stutters. Ticking faster to hide that means re-rendering this
 * component ten or thirty times a second, on the main thread, during the one
 * part of the launcher where the player is under time pressure.
 *
 * Instead one animation drains a clip-path across the lit row, with
 * `steps(30)` so it advances in exactly thirty discrete jumps -- one block per
 * second -- and `animation-delay` set to MINUS the seconds already elapsed, so
 * a page that arrives twelve seconds into a turn starts twelve blocks down
 * rather than restarting the clock. The browser runs it on the compositor and
 * this component renders once per turn.
 *
 * `key` on the turn's own deadline is what restarts it: a new turn is a new
 * element, so the animation begins again rather than being retimed.
 */
const TURN_SECONDS = 30;

function TurnTimer({ remaining, tone, label }: { remaining: number; tone: string; label: string }) {
  // Clamped, because a clock the coordinator has already let run out sends a
  // negative remainder and a negative delay would run the animation backwards.
  const left = Math.max(0, Math.min(TURN_SECONDS, remaining));
  const elapsed = TURN_SECONDS - left;
  // The head start is read ONCE, at mount, and never again. Re-writing
  // animation-delay on a running animation does not restart it -- it shifts
  // where it is -- so feeding it the ticking `elapsed` every second advanced
  // the drain a second on top of the second it had already run, emptying the
  // row at half time. The turn's deadline is this element's key, so a new turn
  // is a new element and this is re-read exactly when it should be.
  const [startElapsed] = useState(elapsed);

  return (
    <span className={`vtimer vtimer--${tone}`}>
      <span className="vtimer__blocks" aria-hidden="true">
        {/* The empty track: thirty slots, always all there. The lit row above
            is clipped back across them, so a spent second reads as an empty
            slot rather than as a row that got shorter. */}
        {Array.from({ length: TURN_SECONDS }, (_, index) => (
          <span className="vtimer__block" key={index} />
        ))}
        <span
          className="vtimer__lit"
          style={{
            animationDuration: `${TURN_SECONDS}s`,
            animationDelay: `-${startElapsed}s`,
            // The same position the animation would be at right now, as a
            // plain value. Used only under prefers-reduced-motion, where the
            // animation is off and the row still has to show the right state
            // rather than a full one. See Veto.css.
            ['--veto-spent' as string]: `${(elapsed / TURN_SECONDS) * 100}%`,
          }}
        >
          {Array.from({ length: TURN_SECONDS }, (_, index) => (
            <span className="vtimer__block vtimer__block--on" key={index} />
          ))}
        </span>
      </span>
      {/* "18s left – your turn" in words (8 Oct 2026); a bare "18" beside
          "YOUR TURN" did not say what the number was. */}
      <span className="vtimer__count">{label.replace('{n}', String(left))}</span>
    </span>
  );
}

/**
 * Ported from GraphicalClient::draw_matchmaking -- the map veto.
 *
 * Everything on this screen is the coordinator's answer. Which slot belongs to
 * whom, which map survives, whether CONNECT may unlock: all decided natively
 * and sent (see mm/state). This file places them.
 *
 * The screen is locked until a lobby forms, and it says which of the two
 * reasons applies -- still searching, or nothing started -- rather than showing
 * an empty grid.
 */

function MapTile({
  map,
  index,
  interactive,
  pending,
  playing = false,
  onBan,
}: {
  map: VetoMap;
  index: number;
  interactive: boolean;
  pending: boolean;
  /** The one map left: it is the one being played, not "available". */
  playing?: boolean;
  onBan: (index: number) => void;
}) {
  const t = useT();
  const [artFailed, setArtFailed] = useState(false);
  const label = map.banSlot >= 0 ? t('ply.veto.banN').replace('{n}', String(map.banSlot + 1)) : t('ply.veto.banned');
  // A Major best of 3 (10 Nov 2026): a picked map is played, not struck out.
  const picked = map.picked === true;
  const seriesLabel = t('ply.veto.mapN').replace('{n}', String(map.seriesNumber ?? 0));
  // No art bundled for this map (community content), or the file would not
  // decode. Either way the tile keeps its plate rather than a broken image.
  const showArt = map.art !== '' && !artFailed;

  const body = (
    <>
      {showArt && (
        <img
          className="tile__art"
          src={mapImageUrl(map.art)}
          alt=""
          onError={() => setArtFailed(true)}
        />
      )}
      {map.banned && <span className="tile__struck">{t('ply.veto.banned')}</span>}
      <span className="tile__bar">
        <span className="tile__name">{map.name}</span>
        <span
          className={`tile__state tile__state--${
            map.banned || picked ? `team${map.banTeam}` : playing ? 'playing' : 'open'
          }`}
        >
          {map.banned
            ? label
            : picked
              ? `${seriesLabel} · ${t(map.banTeam === 0 ? 'ply.veto.pickedByYou' : 'ply.veto.pickedByThem')}`
              : playing
                ? map.seriesNumber
                  ? seriesLabel
                  : t('ply.veto.playingTile')
                : t('ply.veto.available')}
        </span>
      </span>
    </>
  );

  const className = `tile${map.banned ? ' tile--banned' : ''}${picked ? ' tile--picked' : ''}`;

  // A tile is a button only when pressing it would actually do something.
  // Rendering a disabled button for the other nine-tenths of the veto would
  // put a focus stop on every map for no reason.
  return interactive ? (
    <button
      type="button"
      className={`${className} tile--actionable`}
      disabled={pending}
      onClick={() => onBan(index)}
    >
      {body}
    </button>
  ) : (
    <div className={className}>{body}</div>
  );
}

/**
 * A player's last five maps as dots, newest on the right: green won, red lost,
 * grey drawn, hollow for a map they have not played yet. Five slots always,
 * so the rows line up and "played two" reads as three empty dots rather than
 * as a shorter row.
 */
function FormDots({ form }: { form: string }) {
  const t = useT();
  const letters = form.slice(0, 5).split('').reverse();
  const slots: string[] = [...Array<string>(Math.max(0, 5 - letters.length)).fill(''), ...letters];
  const played = letters.length;
  const won = letters.filter((letter) => letter === 'W').length;
  return (
    <span
      className="form"
      title={
        played > 0
          ? t('ply.form.title')
              .replace('{n}', String(played))
              .replace('{won}', String(won))
              .replace('{lost}', String(played - won))
          : t('ply.recent.none')
      }
      aria-label={
        played > 0
          ? t('ply.form.aria').replace('{won}', String(won)).replace('{n}', String(played))
          : t('ply.recent.none')
      }
    >
      {slots.map((letter, index) => (
        <span
          key={index}
          className={`form__dot${
            letter === 'W' ? ' form__dot--win' : letter === 'L' ? ' form__dot--loss' : letter === 'D' ? ' form__dot--draw' : ''
          }`}
        />
      ))}
    </span>
  );
}

/** The host keeps 160 characters of a message; the box stops you at the same. */
const CHAT_MAX_CHARS = 160;

/** "14:05", in the player's own time, from the host's unix seconds. */
function chatTime(at: number): string {
  if (!at) return '';
  return new Date(at * 1000).toLocaleTimeString(undefined, { hour: '2-digit', minute: '2-digit' });
}

/**
 * Team chat for the veto.
 *
 * YOUR TEAM ONLY, and that is enforced by the host rather than by this page:
 * a message is filed under the sender's team, and each launcher is only ever
 * sent its own team's list. There is no "all chat" to switch to and nothing
 * here decides who can read what.
 *
 * The list follows new messages to the bottom, unless you have scrolled up to
 * read something older -- then it stays where you are until you come back
 * down, or send a message yourself.
 */
function TeamChat({
  lines,
  open,
  onSent,
}: {
  lines: VetoChatLine[];
  open: boolean;
  onSent: (next: MatchmakingState) => void;
}) {
  const t = useT();
  const [draft, setDraft] = useState('');
  const [sending, setSending] = useState(false);
  const [error, setError] = useState<string | null>(null);
  const listRef = useRef<HTMLOListElement>(null);
  const inputRef = useRef<HTMLInputElement>(null);
  /** Whether the list is (near enough) at the bottom and should follow. */
  const followRef = useRef(true);
  const newest = lines[lines.length - 1]?.seq ?? 0;

  useEffect(() => {
    const list = listRef.current;
    if (list && followRef.current) {
      list.scrollTop = list.scrollHeight;
    }
  }, [newest]);

  const onScroll = useCallback(() => {
    const list = listRef.current;
    if (!list) return;
    followRef.current = list.scrollHeight - list.scrollTop - list.clientHeight < 32;
  }, []);

  // Sends a chat message.
  const send = useCallback(() => {
    const text = draft.trim();
    if (text === '' || sending) return;
    setSending(true);
    setError(null);
    bridge
      .invoke('mm/chat', { text })
      .then((next) => {
        setDraft('');
        followRef.current = true;
        onSent(next);
      })
      .catch((reason: unknown) => {
        // The draft is kept, so a refused message ("too quickly") can simply
        // be sent again rather than typed again.
        setError(reason instanceof Error ? reason.message : String(reason));
      })
      .finally(() => {
        setSending(false);
        inputRef.current?.focus();
      });
  }, [draft, sending, onSent]);

  return (
    <Panel
      title={t('ply.chat.title')}
      subtitle={t('ply.chat.subtitle')}
      className="team-chat"
    >
      <ol className="team-chat__list" ref={listRef} onScroll={onScroll} aria-live="polite">
        {lines.length === 0 ? (
          <li className="team-chat__empty">{t('ply.chat.empty')}</li>
        ) : (
          lines.map((line) => (
            <li key={line.seq} className={`team-chat__line${line.you ? ' team-chat__line--you' : ''}`}>
              <span className="team-chat__time">{chatTime(line.at)}</span>
              <span className="team-chat__name">{line.you ? t('ply.chat.you') : line.name || t('ply.chat.teammate')}</span>
              <span className="team-chat__text">{line.text}</span>
            </li>
          ))
        )}
      </ol>
      {open ? (
        <form
          className="team-chat__form"
          onSubmit={(event) => {
            event.preventDefault();
            send();
          }}
        >
          <input
            ref={inputRef}
            className="field team-chat__input"
            type="text"
            value={draft}
            maxLength={CHAT_MAX_CHARS}
            placeholder={t('ply.chat.placeholder')}
            spellCheck
            autoComplete="off"
            aria-label={t('ply.chat.aria')}
            onChange={(event) => setDraft(event.target.value)}
          />
          {draft.length > CHAT_MAX_CHARS - 40 && (
            <span className="team-chat__count">{CHAT_MAX_CHARS - draft.length}</span>
          )}
          <Button type="submit" variant="primary" disabled={sending || draft.trim() === ''}>
            {sending ? t('ply.chat.sending') : t('ply.chat.send')}
          </Button>
        </form>
      ) : (
        <p className="team-chat__closed">{t('ply.chat.closed')}</p>
      )}
      {error && <p className="notice notice--warning">{error}</p>}
    </Panel>
  );
}

// The page of the map ban.
export function Veto({ mm, now, serverReadyAt, onChanged }: VetoProps) {
  const t = useT();
  const [busy, setBusy] = useState(false);
  const [notice, setNotice] = useState<string | null>(null);

  const ban = useCallback(
    (mapIndex: number) => {
      setBusy(true);
      setNotice(null);
      bridge
        .invoke('mm/ban', { mapIndex })
        .then((next) => onChanged(next))
        .catch((reason: unknown) => {
          setNotice(reason instanceof Error ? reason.message : String(reason));
        })
        .finally(() => setBusy(false));
    },
    [onChanged],
  );

  const connect = useCallback(() => {
    setBusy(true);
    setNotice(null);
    bridge
      .invoke('mm/connect')
      .then((result) => setNotice(result.message))
      .catch((reason: unknown) => {
        // 16 Dec 2026: Windows errors 225 and 4551 come with the steps
        setNotice(explainLaunchError(errorText(reason), t));
        // 22 Dec 2026: a button for the ones the player can fix from here.
        offerLaunchHelp(errorText(reason));
      })
      .finally(() => setBusy(false));
  }, [t]);

  // 6 Dec 2026: LEAVE MATCH asks first. The window says when leaving breaks
  // up the whole match and what rating it costs (mm.leaveRating, the host's
  // own figure for this player right now).
  const [confirmLeave, setConfirmLeave] = useState(false);
  const leave = useCallback(() => {
    setBusy(true);
    setNotice(null);
    bridge
      .invoke('mm/cancel')
      .then((next) => onChanged(next))
      .catch((reason: unknown) => {
        setNotice(reason instanceof Error ? reason.message : String(reason));
      })
      .finally(() => {
        setBusy(false);
        setConfirmLeave(false);
      });
  }, [onChanged]);
  const stay = useCallback(() => setConfirmLeave(false), []);
  // The lobby went away while the window was open (the match was cancelled,
  // or it started): close it, so it cannot pop up again over the next lobby.
  const lobbyLive = mm?.lobbyLive === true;
  useEffect(() => {
    if (!lobbyLive) setConfirmLeave(false);
  }, [lobbyLive]);

  if (mm === null || !mm.lobbyLive) {
    return (
      <Panel title={t('ply.matchmaking')} subtitle={t('ply.veto.subtitle')}>
        <div className="empty-state">
          <p className="overline empty-state__title">
            {mm?.searching
              ? t('ply.veto.searchingCount').replace('{n}', String(mm.queued)).replace('{total}', String(mm.needed))
              : t('ply.veto.waiting')}
          </p>
          <p className="empty-state__detail">
            {mm?.searching ? t('ply.veto.unlocks') : t('ply.veto.pressFind')}
          </p>
        </div>
      </Panel>
    );
  }

  const remaining = Math.max(0, mm.turnEndsAt - now);
  const yourTurn = mm.activeTeam === 0;
  const decider = mm.deciderIndex >= 0 ? mm.maps[mm.deciderIndex] : undefined;
  // Banning needs the phase open, your team on the clock, AND the captaincy.
  // All three are the launcher's answer; none is re-derived here.
  const canBan = mm.banActive && yourTurn && mm.isCaptain;
  // One map left unbanned is the decider, even before the host says so.
  const openMaps = mm.maps.filter((map) => !map.banned && !map.picked).length;
  // A Major best of 3 (10 Nov 2026): 'b' ban, 'p' pick, step by step.
  const plan = mm.vetoPlan ?? '';
  const bestOf3 = plan.length > 0;
  const pickNow = bestOf3 && !mm.bansComplete && plan[mm.banOrder.length] === 'p';
  const seriesMaps = (mm.series ?? []).map((index) => mm.maps[index]).filter((map) => map !== undefined);

  return (
    <>
      <Panel
        title={t('ply.matchmaking')}
        subtitle={t('ply.veto.subtitle')}
        actions={
          mm.bansComplete ? (
            <span
              className={`overline turn turn--${
                mm.serverFailed ? 'failed' : mm.serverReady ? 'ready' : 'waiting'
              }`}
              // The host's sentence on hover, where the chip has room for two
              // words and the reason is a line long.
              title={mm.serverMessage || undefined}
            >
              {mm.serverFailed
                ? t('ply.veto.noServer')
                : mm.serverReady
                  ? t('ply.veto.matchReady')
                  : t('ply.veto.preparing')}
            </span>
          ) : (
            <span className={`turn turn--team${mm.activeTeam}`}>
              <TurnTimer
                // A new turn is a new element, which is what restarts the
                // animation rather than leaving it retimed mid-drain.
                key={mm.turnEndsAt}
                remaining={remaining}
                tone={yourTurn ? 'you' : 'enemy'}
                label={yourTurn ? t('ply.veto.leftYourTurn') : t('ply.veto.leftTheirTurn')}
              />
            </span>
          )
        }
      >
        {/* The stepper: one chip per ban, tinted by the team that owns the
            slot, then the decider. */}
        <ol className="stepper">
          {mm.slotTeams.map((team, slot) => {
            const done = slot < mm.banOrder.length;
            const active = !mm.bansComplete && slot === mm.banOrder.length;
            return (
              <li
                key={slot}
                className={`step step--team${team}${done ? ' step--done' : ''}${
                  active ? ' step--active' : ''
                }`}
              >
                {bestOf3 && plan[slot] === 'p'
                  ? t('ply.veto.pick')
                  : t('ply.veto.banN').replace('{n}', String(slot + 1))}
              </li>
            );
          })}
          <li className={`step step--decider${mm.bansComplete ? ' step--done' : ''}`}>
            {bestOf3 ? t('ply.veto.mapN').replace('{n}', '3') : t('ply.veto.decider')}
          </li>
        </ol>

        <p className={`step-summary${!mm.bansComplete && yourTurn ? ' step-summary--you' : ''}`}>
          {mm.bansComplete
            ? mm.serverFailed
              ? // The host's own words, because it is the only side that knows
                // which of several quite different things went wrong.
                mm.serverMessage
                ? t('ply.veto.cancelledMsg').replace('{reason}', mm.serverMessage)
                : t('ply.veto.cancelledNoServer')
              : mm.serverReady
                ? t('ply.veto.readySummary').replace('{map}', decider?.name ?? t('ply.veto.theDecider'))
                : t('ply.veto.switching').replace('{map}', decider?.name ?? t('ply.veto.theDecider'))
            : t(
                pickNow
                  ? yourTurn
                    ? mm.isCaptain
                      ? 'ply.veto.pickOfYou'
                      : 'ply.veto.pickOfCaptain'
                    : 'ply.veto.pickOfEnemy'
                  : yourTurn
                    ? mm.isCaptain
                      ? 'ply.veto.banOfYou'
                      : 'ply.veto.banOfCaptain'
                    : 'ply.veto.banOfEnemy',
              )
                .replace('{n}', String(mm.banOrder.length + 1))
                .replace('{total}', String(mm.banSlots))}
        </p>
      </Panel>

      {mm.bansComplete && decider ? (
        <Panel
          title={bestOf3 ? t('ply.decider.titleBo3') : t('ply.decider.title')}
          subtitle={bestOf3 ? t('ply.decider.subtitleBo3') : t('ply.decider.subtitle')}
        >
          <div className={`decider${bestOf3 ? ' decider--series' : ''}`}>
            {bestOf3 && seriesMaps.length > 0 ? (
              seriesMaps.map((map, order) => (
                <MapTile
                  key={map.name}
                  map={{ ...map, picked: false, banned: false, seriesNumber: order + 1 }}
                  index={mm.series?.[order] ?? -1}
                  interactive={false}
                  pending={false}
                  playing
                  onBan={ban}
                />
              ))
            ) : (
              <MapTile map={decider} index={mm.deciderIndex} interactive={false} pending={false} playing onBan={ban} />
            )}
          </div>
          <div className="decider__action">
            <p className="decider__detail">
              {mm.serverFailed
                ? mm.serverMessage
                  ? t('ply.decider.cancelledMsg').replace('{reason}', mm.serverMessage)
                  : t('ply.decider.cancelledNoServer')
                : mm.serverReady
                  ? t('ply.decider.connectJoin').replace('{team}', mm.myTeamName || t('ply.decider.yourTeam'))
                  : t('ply.decider.waiting').replace('{map}', decider.name)}
            </p>
            {mm.serverReady && (
              <div className="decider__connect">
                <Button variant="primary" className="btn--hero" disabled={busy} onClick={connect}>
                  {t('ply.decider.connect')}
                </Button>
                {/* The five-minute connect window. Miss it and the server
                    cancels the match and kicks everyone, so the clock earns its
                    place next to the button. */}
                {serverReadyAt !== null && (
                  <ConnectTimer startedAt={serverReadyAt} now={now} expected={mm.joinExpected} here={mm.joinHere} />
                )}
              </div>
            )}
          </div>
        </Panel>
      ) : (
        <Panel
          title={bestOf3 ? t('ply.ban.titleBo3') : t('ply.ban.title')}
          subtitle={
            canBan
              ? pickNow
                ? t('ply.ban.pickToPlay')
                : t('ply.ban.pick')
              : yourTurn
                ? t('ply.ban.captainOnly')
                : pickNow
                  ? t('ply.ban.waitingEnemyPick')
                  : t('ply.ban.waitingEnemy')
          }
        >
          <div className="tiles">
            {mm.maps.map((map, index) => (
              <MapTile
                key={map.name}
                map={map}
                index={index}
                interactive={canBan && !map.banned && !map.picked}
                pending={busy}
                playing={!map.banned && !map.picked && openMaps === 1}
                onBan={ban}
              />
            ))}
          </div>
        </Panel>
      )}

      {/* Team chat sits straight under the maps, where the captain is looking
          while the team argues about what to ban. */}
      <TeamChat lines={mm.chat ?? []} open={!mm.serverFailed} onSent={onChanged} />

      {mm.teams.length > 0 && (
        <div className="lineups">
          {mm.teams.map((team) => (
            <Panel
              key={team.mine ? 'mine' : 'theirs'}
              title={team.name || (team.mine ? t('match.side.yours') : t('match.side.opponents'))}
              className={team.mine ? 'lineup lineup--mine' : 'lineup'}
            >
              {team.players.length === 0 ? (
                <p className="empty-state__detail">{t('ply.lineup.unnamed')}</p>
              ) : (
                <ul className="lineup__list">
                  {/* A heading over the dots (8 Oct 2026): coloured dots with
                      nothing to say what they were. */}
                  <li className="lineup__head" aria-hidden="true">
                    <span className="overline">{t('ply.lineup.lastFive')}</span>
                  </li>
                  {team.players.map((slot) => (
                    <li className="lineup__row" key={slot.steamId}>
                      <span className="lineup__name">
                        {/* The other side is anonymous: the host sends seats,
                            not people, so there is nothing to link to and
                            nothing to fetch an avatar for. What it does send
                            is form, drawn beside every seat. */}
                        {team.anonymous ? (
                          <span className="lineup__seat">{slot.persona}</span>
                        ) : (
                          <PlayerLink steamId={slot.steamId} persona={slot.persona} />
                        )}
                        {slot.you && <span className="lineup__you"> {t('match.you')}</span>}
                        {/* Beside the name, not beside the dots, so every
                            row's dots sit in the same place under "Last 5". */}
                        {slot.captain && <span className="overline lineup__tag">{t('ply.lineup.captain')}</span>}
                      </span>
                      <span className="lineup__side">
                        {/* How each seat usually plays (2 Nov 2026), for
                            both teams. Before the dots so the dots stay in
                            one column under "Last 5". */}
                        <RoleChip role={slot.role} />
                        <FormDots form={slot.form} />
                      </span>
                    </li>
                  ))}
                </ul>
              )}
            </Panel>
          ))}
        </div>
      )}

      <Panel>
        <div className="veto-footer">
          <p className="veto-footer__note">{t('ply.veto.footer')}</p>
          <Button disabled={busy} onClick={() => setConfirmLeave(true)}>
            {t('ply.veto.leave')}
          </Button>
        </div>
        {notice && <p className="notice notice--warning">{notice}</p>}
      </Panel>
      {confirmLeave && (
        <LeaveMatchDialog
          rating={mm.leaveRating ?? 0}
          players={mm.teams.reduce((total, team) => total + team.players.length, 0) || (mm.mode === 'wingman' ? 4 : 10)}
          busy={busy}
          onStay={stay}
          onLeave={leave}
        />
      )}
    </>
  );
}
