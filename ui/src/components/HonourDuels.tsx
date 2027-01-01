import { useCallback, useEffect, useRef, useState } from 'react';
import { createPortal } from 'react-dom';

import { Button } from './Button';
import { Panel } from './Panel';
import { bridge } from '../bridge/bridge';
import { useBridgeEvent } from '../bridge/useBridge';
import { useSecondTick } from '../useSecondTick';
import type { BridgeStatus, DuelAsk, DuelRecord, DuelState, DuelView } from '../bridge/types';
import { useCount, useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import './HonourDuels.css';

/* ---------------------------------------------------------------------------
 * Honour duels (2 Nov 2026).
 *
 * One player challenges another to a one against one on a small aim map. It
 * counts for nothing but honour: no rating, no rank. The host runs the duel
 * server and works out the result (duel_service.cpp); the launcher only asks
 * and shows:
 *
 *   DuelChallengeButton  on another player's profile: pick the weapon and the
 *                        map, send the challenge.
 *   DuelDock             mounted on every page (App.tsx): a challenge for you
 *                        with Accept and Decline, the duel you are in with its
 *                        Join button and live score, and how it ended.
 *   ProfileDuels         a player's duel record and last ten duels.
 * ------------------------------------------------------------------------- */

function fill(text: string, values: Record<string, string | number>): string {
  return Object.entries(values).reduce((out, [key, value]) => out.split(`{${key}}`).join(String(value)), text);
}

/* --- Sending a challenge -------------------------------------------------- */

export function DuelChallengeButton({ steamId, name }: { steamId: string; name: string }) {
  const t = useT();
  const [open, setOpen] = useState(false);
  return (
    <>
      <Button onClick={() => setOpen(true)} title={t('duel.challengeTitle')}>
        {t('duel.challenge')}
      </Button>
      {open && <DuelChallengeDialog steamId={steamId} name={name} onClose={() => setOpen(false)} />}
    </>
  );
}

export function DuelChallengeDialog({
  steamId,
  name,
  onClose,
}: {
  steamId: string;
  name: string;
  onClose: () => void;
}) {
  const t = useT();
  const [state, setState] = useState<DuelState | null>(null);
  const [weapon, setWeapon] = useState('ak47');
  const [map, setMap] = useState('random');
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState<string | null>(null);
  const [sent, setSent] = useState(false);
  // They are searching for a match: whose search has to stop.
  const [ask, setAsk] = useState<DuelAsk['ask'] | null>(null);

  useEffect(() => {
    let live = true;
    bridge
      .invoke('duel/state')
      .then((result) => {
        if (!live) return;
        setState(result);
        const first = result.weapons[0];
        if (first && !result.weapons.some((choice) => choice.id === 'ak47')) {
          setWeapon(first.id);
        }
      })
      .catch((reason: unknown) => {
        if (live) setError(reason instanceof Error ? reason.message : String(reason));
      });
    return () => {
      live = false;
    };
  }, []);

  const send = async (stopSearch: boolean) => {
    setBusy(true);
    setError(null);
    try {
      const answer = await bridge.invoke('duel/challenge', { target: steamId, map, weapon, stopSearch });
      setAsk(answer.ask ?? null);
      if (!answer.ask) setSent(true);
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBusy(false);
    }
  };

  return createPortal(
    <div
      className="dialog-overlay"
      role="dialog"
      aria-modal="true"
      aria-labelledby="duel-dialog-title"
      onMouseDown={(event) => {
        if (event.target === event.currentTarget && !busy) onClose();
      }}
    >
      <div className="dialog dialog--sm duel-dialog">
        <header className="duel-dialog__head">
          <p className="overline">{t('duel.dialog.eyebrow')}</p>
          <h2 id="duel-dialog-title" className="duel-dialog__title">
            {fill(t('duel.dialog.against'), { name })}
          </h2>
          <p className="duel-dialog__intro">{t('duel.dialog.intro')}</p>
        </header>
        {state && !state.enabled ? (
          <p className="notice">{t('duel.off')}</p>
        ) : sent ? (
          <p className="notice">{t('duel.dialog.sent')}</p>
        ) : (
          state && (
            <div className="duel-dialog__body">
              <p className="overline">{t('duel.dialog.weapon')}</p>
              <div className="duel-choices" role="radiogroup" aria-label={t('duel.dialog.weapon')}>
                {state.weapons.map((choice) => (
                  <button
                    type="button"
                    key={choice.id}
                    role="radio"
                    aria-checked={weapon === choice.id}
                    className={`duel-choice${weapon === choice.id ? ' duel-choice--on' : ''}`}
                    onClick={() => setWeapon(choice.id)}
                  >
                    {choice.name}
                  </button>
                ))}
              </div>
              {/* No map to pick since the duels moved to a multi-arena map: the
                  host sends an empty list and the pair gets a free arena. */}
              {state.maps.length > 0 && (
                <>
                  <p className="overline">{t('duel.dialog.map')}</p>
                  <div className="duel-choices" role="radiogroup" aria-label={t('duel.dialog.map')}>
                    {[{ id: 'random', name: t('duel.dialog.random') }, ...state.maps].map((choice) => (
                      <button
                        type="button"
                        key={choice.id}
                        role="radio"
                        aria-checked={map === choice.id}
                        className={`duel-choice${map === choice.id ? ' duel-choice--on' : ''}`}
                        onClick={() => setMap(choice.id)}
                      >
                        {choice.name}
                      </button>
                    ))}
                  </div>
                </>
              )}
              <p className="row__meta">{fill(t('duel.dialog.firstTo'), { n: state.firstTo })}</p>
            </div>
          )
        )}
        {ask && !sent && (
          <p className="notice notice--warning" role="alert">
            {t(ask === 'party' ? 'duel.ask.send.party' : 'duel.ask.send.you')}
          </p>
        )}
        {error && <p className="notice notice--warning">{error}</p>}
        <footer className="duel-dialog__foot">
          {!sent && state?.enabled && (
            <Button variant="primary" disabled={busy} onClick={() => send(ask !== null)}>
              {t('duel.dialog.send')}
            </Button>
          )}
          <Button disabled={busy} onClick={onClose}>
            {sent ? t('duel.dismiss') : t('common.cancel')}
          </Button>
        </footer>
      </div>
    </div>,
    document.body,
  );
}

/* --- The dock: challenges, the duel you are in, and how it ended ---------- */

const MAX_SHOWN_CHALLENGES = 2;

// The small card with your honour duels.
export function DuelDock({ status }: { status: BridgeStatus }) {
  const t = useT();
  const count = useCount();
  const [state, setState] = useState<DuelState | null>(null);
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState<string | null>(null);
  const [dismissed, setDismissed] = useState<string>('');
  const offset = useRef(0);  // host clock minus this machine's
  // Accepting this one stops a search for a match: asked first.
  const [asking, setAsking] = useState<{ duelId: string; ask: 'you' | 'party' } | null>(null);

  const read = useCallback(() => {
    if (status !== 'ready') return;
    bridge
      .invoke('duel/state')
      .then((result) => {
        offset.current = result.now - Math.floor(Date.now() / 1000);
        setState(result);
      })
      .catch(() => {
        // An older host, or not signed in yet: nothing to show.
      });
  }, [status]);

  useBridgeEvent('duel.update', read);
  const somethingOpen =
    !!state && (state.incoming.length > 0 || state.outgoing.length > 0 || state.active !== null);
  useEffect(() => {
    read();
    // Quicker while something is going on; once a minute otherwise.
    // Not while the page is hidden behind a game (10 Nov 2026 sweep); the
    // duel notice still reads at once, and the next tick catches up on show.
    const timer = window.setInterval(() => {
      if (document.visibilityState !== 'hidden') read();
    }, somethingOpen ? 3000 : 60000);
    return () => window.clearInterval(timer);
  }, [read, somethingOpen]);
  const now = useSecondTick(somethingOpen) + offset.current;

  const act = async (run: () => Promise<unknown>) => {
    setBusy(true);
    setError(null);
    try {
      await run();
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBusy(false);
      read();
    }
  };

  if (!state || !state.enabled) return null;
  const incoming = state.incoming.filter((duel) => duel.expiresAt > now);
  // 29 Nov 2026: at most two challenges show at once. Four or more used to
  // stack down the whole side of the window and cover the Party card and the
  // news. The rest wait their turn behind a short "and 3 more" line.
  const shown = incoming.slice(0, MAX_SHOWN_CHALLENGES);
  const waiting = incoming.length - shown.length;
  const outgoing = state.outgoing[0];
  const active = state.active;
  const last = state.last && state.last.id !== dismissed && !active ? state.last : null;
  if (incoming.length === 0 && !outgoing && !active && !last) return null;

  return (
    <div className="duel-dock" aria-live="polite">
      {shown.map((duel) => (
        <section className="duel-card duel-card--incoming" key={duel.id}>
          <p className="overline duel-card__eyebrow">{t('duel.incoming.title')}</p>
          <p className="duel-card__text">
            {fill(t('duel.incoming.text'), {
              name: duel.opponentName,
              weapon: duel.weaponName,
              map: duel.mapName,
              n: duel.firstTo,
            })}
          </p>
          {asking?.duelId === duel.id && (
            <p className="duel-card__text" role="alert">
              {t(asking.ask === 'party' ? 'duel.ask.accept.party' : 'duel.ask.accept.you')}
            </p>
          )}
          <div className="duel-card__actions">
            <Button
              variant="primary"
              disabled={busy}
              onClick={() =>
                act(async () => {
                  const answer = await bridge.invoke('duel/accept', {
                    duelId: duel.id,
                    stopSearch: asking?.duelId === duel.id,
                  });
                  setAsking(answer.ask ? { duelId: duel.id, ask: answer.ask } : null);
                })
              }
            >
              {t('duel.accept')}
            </Button>
            <Button disabled={busy} onClick={() => act(() => bridge.invoke('duel/decline', { duelId: duel.id }))}>
              {t('duel.decline')}
            </Button>
            <span className="duel-card__clock">{fill(t('duel.secondsLeft'), { n: Math.max(0, duel.expiresAt - now) })}</span>
          </div>
        </section>
      ))}

      {waiting > 0 && (
        <p className="duel-dock__more">{fill(count('duel.incoming.more', waiting), { n: waiting })}</p>
      )}

      {outgoing && !active && (
        <section className="duel-card">
          <p className="overline duel-card__eyebrow">{t('duel.dialog.eyebrow')}</p>
          <p className="duel-card__text">{fill(t('duel.outgoing.text'), { name: outgoing.opponentName })}</p>
          <div className="duel-card__actions">
            <Button disabled={busy} onClick={() => act(() => bridge.invoke('duel/cancel', { duelId: outgoing.id }))}>
              {t('duel.callOff')}
            </Button>
            <span className="duel-card__clock">
              {fill(t('duel.secondsLeft'), { n: Math.max(0, outgoing.expiresAt - now) })}
            </span>
          </div>
        </section>
      )}

      {active && <ActiveDuel duel={active} busy={busy} act={act} />}

      {last && (
        <section className={`duel-card duel-card--${last.result ?? 'off'}`}>
          <p className="overline duel-card__eyebrow">{t('duel.dialog.eyebrow')}</p>
          <p className="duel-card__text">{endedText(t, last)}</p>
          <div className="duel-card__actions">
            <Button onClick={() => setDismissed(last.id)}>{t('duel.dismiss')}</Button>
          </div>
        </section>
      )}
      {error && <p className="notice notice--warning duel-dock__error">{error}</p>}
    </div>
  );
}

function endedText(t: ReturnType<typeof useT>, duel: DuelView): string {
  const values = { name: duel.opponentName, a: duel.scoreYou, b: duel.scoreThem, reason: duel.reason };
  if (duel.status === 'done') {
    const line =
      duel.result === 'won'
        ? fill(t('duel.result.won'), values)
        : duel.result === 'lost'
          ? fill(t('duel.result.lost'), values)
          : fill(t('duel.result.draw'), values);
    return duel.endedHow === 'forfeit' ? `${line} ${t('duel.result.forfeit')}` : line;
  }
  if (duel.status === 'declined') return fill(t('duel.declined'), values);
  if (duel.status === 'expired') return fill(t('duel.expired'), values);
  return fill(t('duel.cancelled'), values);
}

function ActiveDuel({
  duel,
  busy,
  act,
}: {
  duel: DuelView;
  busy: boolean;
  act: (run: () => Promise<unknown>) => Promise<void>;
}) {
  const t = useT();
  let line = '';
  if (duel.status === 'queued') line = fill(t('duel.status.queued'), { n: duel.queueAhead ?? 0 });
  else if (duel.status === 'setup') line = t('duel.status.setup');
  else if (duel.status === 'warmup') {
    line = duel.youJoined
      ? fill(t('duel.status.waitingFor'), { name: duel.opponentName })
      : t('duel.status.warmup');
  }
  const canJoin = (duel.status === 'warmup' || duel.status === 'live') && !!duel.connect && !duel.youJoined;
  return (
    <section className="duel-card duel-card--active">
      <p className="overline duel-card__eyebrow">
        {t('duel.dialog.eyebrow')} · {duel.weaponName} · {duel.mapName}
      </p>
      {duel.status === 'live' ? (
        <div className="duel-score" aria-label={t('duel.status.live')}>
          <span className="duel-score__side">
            <span className="duel-score__name">{t('duel.you')}</span>
            <span className="duel-score__num">{duel.scoreYou}</span>
          </span>
          <span className="duel-score__mid">{fill(t('duel.firstToShort'), { n: duel.firstTo })}</span>
          <span className="duel-score__side duel-score__side--them">
            <span className="duel-score__num">{duel.scoreThem}</span>
            <span className="duel-score__name">{duel.opponentName}</span>
          </span>
        </div>
      ) : (
        <p className="duel-card__text">
          {fill(t('duel.against'), { name: duel.opponentName })} {line}
        </p>
      )}
      <div className="duel-card__actions">
        {canJoin && (
          <Button variant="primary" disabled={busy} onClick={() => act(() => bridge.invoke('duel/join'))}>
            {t('duel.join')}
          </Button>
        )}
        {duel.status !== 'live' && (
          <Button disabled={busy} onClick={() => act(() => bridge.invoke('duel/cancel', { duelId: duel.id }))}>
            {t('duel.callOff')}
          </Button>
        )}
      </div>
    </section>
  );
}

/* --- A player's record ---------------------------------------------------- */

// The duels on a profile.
export function ProfileDuels({ steamId, isOwn, name }: { steamId: string; isOwn: boolean; name: string }) {
  const t = useT();
  const [record, setRecord] = useState<DuelRecord | null>(null);

  const read = useCallback(() => {
    bridge
      .invoke('duel/record', { steamId })
      .then(setRecord)
      .catch(() => setRecord(null));
  }, [steamId]);
  useEffect(read, [read]);
  useBridgeEvent('duel.update', read);

  if (!record || (!record.enabled && record.recent.length === 0)) return null;
  const played = record.won + record.lost + record.drawn;
  return (
    <Panel
      title={t('duel.profile.title')}
      subtitle={t('duel.profile.subtitle')}
      actions={!isOwn && record.enabled ? <DuelChallengeButton steamId={steamId} name={name} /> : undefined}
    >
      <div className="duel-record">
        <p className="duel-record__line">
          {played === 0
            ? t('duel.profile.none')
            : fill(t('duel.profile.record'), { w: record.won, l: record.lost, d: record.drawn })}
        </p>
        {record.headToHead && record.headToHead.won + record.headToHead.lost + record.headToHead.drawn > 0 && (
          <p className="row__meta">
            {fill(t('duel.profile.h2h'), { w: record.headToHead.won, l: record.headToHead.lost })}
          </p>
        )}
      </div>
      {record.recent.length > 0 && (
        <ul className="duel-list">
          {record.recent.map((entry) => (
            <li className="duel-list__row" key={entry.id}>
              <span className={`duel-result duel-result--${entry.result}`}>{t(`duel.${entry.result}` as MessageKey)}</span>
              <span className="duel-list__score">
                {entry.scoreFor}–{entry.scoreAgainst}
              </span>
              <span className="duel-list__who">
                {fill(t('duel.against'), { name: entry.opponentName || entry.opponentId })}
                {entry.endedHow === 'forfeit' && <span className="row__meta"> · {t('duel.forfeitShort')}</span>}
              </span>
              <span className="row__meta duel-list__what">
                {entry.weaponName} · {entry.mapName} · {new Date(entry.endedAt * 1000).toLocaleDateString()}
              </span>
            </li>
          ))}
        </ul>
      )}
    </Panel>
  );
}
