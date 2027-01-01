import { useCallback, useEffect, useMemo, useRef, useState } from 'react';

import { Radar, useFloors } from './AnalysisRadar';
import { clock } from '../analysis';
import type { AnalysisRound, MatchAnalysisBody, ReplayBody, ReplayRound } from '../analysis';
import { isLower, toRadar } from '../radar';
import type { RadarInfo } from '../radar';
import { useT } from '../i18n/i18n';

/**
 * The 2D replay: the map from above with everybody moving on it.
 *
 * The recording gives each player's position four times a second; between
 * two of those the dots glide, so it looks smooth at any speed. Grenades fly,
 * smokes and fires sit for as long as they really lasted, the bomb is shown
 * carried, dropped and planted, and the kill feed runs in the corner. The
 * bar underneath is the whole round: kills are marked on it, and it can be
 * clicked or dragged to any moment.
 *
 * Space plays and pauses; the arrow keys step five seconds.
 */

interface Track {
  id: string;
  side: 'T' | 'CT';
  first: number;
  x: Int32Array;
  y: Int32Array;
  z: Int32Array | null;
  yaw: Uint8Array;
  hp: Uint8Array;
  blind: Uint16Array;
  weapon: Array<[number, string]>;
}

// Unpacks the positions of one round.
function decode(round: ReplayRound): Track[] {
  return round.players.map((player) => {
    const count = player.x.length;
    const x = new Int32Array(count);
    const y = new Int32Array(count);
    const z = player.z ? new Int32Array(count) : null;
    let sx = 0;
    let sy = 0;
    let sz = 0;
    for (let i = 0; i < count; i++) {
      sx += player.x[i]!;
      sy += player.y[i]!;
      x[i] = sx;
      y[i] = sy;
      if (z && player.z) {
        sz += player.z[i] ?? 0;
        z[i] = sz;
      }
    }
    const hp = new Uint8Array(count);
    let at = 0;
    let health = 0;
    for (let i = 0; i < count; i++) {
      while (at < player.hp.length && player.hp[at]![0] <= i + player.first) {
        health = player.hp[at]![1];
        at++;
      }
      hp[i] = Math.max(0, Math.min(255, health));
    }
    // For each frame, how many more frames the player is blinded for.
    const blind = new Uint16Array(count);
    for (const [frame, frames] of player.blind) {
      for (let i = Math.max(0, frame - player.first); i < Math.min(count, frame - player.first + frames); i++) {
        blind[i] = Math.max(blind[i]!, frame - player.first + frames - i);
      }
    }
    return { id: player.id, side: player.side, first: player.first, x, y, z, yaw: Uint8Array.from(player.yaw), hp, blind, weapon: player.weapon };
  });
}

const lerp = (a: number, b: number, f: number) => a + (b - a) * f;

/** A track's state at a (fractional) frame, or null before the player joined. */
function at(track: Track, position: number) {
  const local = position - track.first;
  if (local < 0 || track.x.length === 0) return null;
  const i = Math.min(track.x.length - 1, Math.floor(local));
  const j = Math.min(track.x.length - 1, i + 1);
  const f = Math.min(1, Math.max(0, local - i));
  // Turn the short way round: 119 to 0 is one step, not 119.
  let turn = track.yaw[j]! - track.yaw[i]!;
  if (turn > 60) turn -= 120;
  if (turn < -60) turn += 120;
  let weapon = '';
  for (const [frame, name] of track.weapon) {
    if (frame <= position) weapon = name;
    else break;
  }
  return {
    x: lerp(track.x[i]!, track.x[j]!, f),
    y: lerp(track.y[i]!, track.y[j]!, f),
    z: track.z ? track.z[i]! : 0,
    yaw: (track.yaw[i]! + turn * f) * 3,
    hp: track.hp[i]!,
    blind: track.blind[i]! > 0,
    weapon,
  };
}

const SPEEDS = [0.5, 1, 2, 4];

export function ReplayView({
  body,
  replay,
  selected,
  firstTeam,
  nameOf,
  jump,
}: {
  body: MatchAnalysisBody;
  replay: ReplayBody;
  /** The picked player, ringed on the map. */
  selected: string | null;
  firstTeam: number;
  nameOf: (steamId: string | undefined) => string;
  /** Asked for from another tab: open this round at this second, stop at `to`. */
  jump: { round: number; seconds: number; to?: number; key: number } | null;
}) {
  const t = useT();
  const { info, lower, setLower } = useFloors(body.map);
  const perSecond = replay.perSecond || 4;
  const [roundNumber, setRoundNumber] = useState(() => jump?.round ?? replay.rounds[0]?.n ?? 1);
  const round = replay.rounds.find((r) => r.n === roundNumber) ?? replay.rounds[0];
  const facts: AnalysisRound | undefined = body.rounds.find((r) => r.n === roundNumber);
  const tracks = useMemo(() => (round ? decode(round) : []), [round]);
  const last = Math.max(0, (round?.frames ?? 1) - 1);

  const [position, setPosition] = useState(0);
  const [playing, setPlaying] = useState(false);
  const [speed, setSpeed] = useState(1);
  const positionRef = useRef(0);
  const stopAt = useRef<number | null>(null);
  positionRef.current = position;

  // A jump from another tab, or a new round: go there.
  const lastJump = useRef<number | null>(null);
  useEffect(() => {
    if (jump && jump.key !== lastJump.current) {
      lastJump.current = jump.key;
      setRoundNumber(jump.round);
      setPosition(Math.max(0, jump.seconds * perSecond));
      stopAt.current = jump.to !== undefined ? jump.to * perSecond : null;
      setPlaying(true);
    }
  }, [jump, perSecond]);

  const goToRound = useCallback((n: number) => {
    setRoundNumber(n);
    setPosition(0);
    stopAt.current = null;
  }, []);

  useEffect(() => {
    if (!playing) return;
    let frame = 0;
    let before = performance.now();
    const tick = (now: number) => {
      const elapsed = Math.min(0.1, (now - before) / 1000);
      before = now;
      let next = positionRef.current + elapsed * perSecond * speed;
      const end = stopAt.current !== null ? Math.min(last, stopAt.current) : last;
      if (next >= end) {
        next = end;
        stopAt.current = null;
        setPlaying(false);
      }
      setPosition(next);
      frame = requestAnimationFrame(tick);
    };
    frame = requestAnimationFrame(tick);
    return () => cancelAnimationFrame(frame);
  }, [playing, speed, last, perSecond]);

  const seek = useCallback(
    (to: number) => {
      stopAt.current = null;
      setPosition(Math.max(0, Math.min(last, to)));
    },
    [last],
  );

  const rootRef = useRef<HTMLDivElement | null>(null);
  const onKey = (event: React.KeyboardEvent) => {
    if (event.key === ' ') {
      event.preventDefault();
      setPlaying((value) => !value);
    } else if (event.key === 'ArrowRight') {
      event.preventDefault();
      seek(positionRef.current + 5 * perSecond);
    } else if (event.key === 'ArrowLeft') {
      event.preventDefault();
      seek(positionRef.current - 5 * perSecond);
    }
  };

  const barRef = useRef<HTMLDivElement | null>(null);
  const seekFromPointer = (event: React.PointerEvent) => {
    const box = barRef.current?.getBoundingClientRect();
    if (!box || box.width === 0) return;
    seek(((event.clientX - box.left) / box.width) * last);
  };

  // The row of round buttons and the kill marks on the bar do not move while
  // a round plays, so they are built once per round, not once per frame.
  const roundButtons = useMemo(
    () =>
      replay.rounds.map((r) => {
        const fact = body.rounds.find((entry) => entry.n === r.n);
        const won = fact ? fact.winTeam === firstTeam : false;
        return (
          <button
            key={r.n}
            type="button"
            className={`areplay__round${r.n === roundNumber ? ' areplay__round--on' : ''}${won ? ' areplay__round--won' : ''}`}
            onClick={() => goToRound(r.n)}
          >
            {r.n}
          </button>
        );
      }),
    [replay, body, firstTeam, roundNumber, goToRound],
  );
  const killMarks = useMemo(
    () =>
      (facts?.kills ?? []).map((kill, index) => (
        <span
          key={index}
          className={`areplay__mark areplay__mark--${kill.killerSide === 'T' ? 't' : 'ct'}`}
          style={{ left: `${Math.min(100, ((kill.t * perSecond) / Math.max(1, last)) * 100)}%` }}
          title={`${nameOf(kill.killer)} › ${nameOf(kill.victim)}`}
        />
      )),
    [facts, perSecond, last, nameOf],
  );

  if (!round || !info) {
    return <p className="row__meta row__meta--wrap">{t(info ? 'an.replay.none' : 'an.map.none')}</p>;
  }

  const seconds = position / perSecond;
  const states = tracks.map((track) => ({ track, state: at(track, position) }));
  const teamOf = (side: 'T' | 'CT') => ((facts?.tTeam ?? 0) === firstTeam ? (side === 'T' ? 0 : 1) : side === 'T' ? 1 : 0);
  const order = [...states].sort((a, b) => teamOf(a.track.side) - teamOf(b.track.side));

  // The bomb: the last thing noted about it at or before this moment.
  let bomb: [number, number, number, number] | null = null;
  for (const entry of round.bomb) {
    if (entry[0] <= position) bomb = entry;
    else break;
  }
  const carrier = bomb && bomb[1] === 0 ? round.players[bomb[2]]?.id ?? null : null;

  const feed = (facts?.kills ?? []).filter((kill) => kill.t <= seconds && seconds - kill.t < 6);
  const point = (information: RadarInfo, x: number, y: number) => toRadar(information, x, y);
  const unit = 1 / info.scale; // map units to radar pixels

  return (
    <div className="areplay" ref={rootRef} tabIndex={0} onKeyDown={onKey}>
      <div className="areplay__rounds">
        {roundButtons}
      </div>
      <div className="areplay__stage">
        <div className="areplay__map">
          <Radar
            map={body.map}
            lower={lower}
            onFloor={setLower}
            over={
              <div className="areplay__feed">
                {feed.map((kill, index) => (
                  <div key={index} className="areplay__kill">
                    <span className={kill.killerSide === 'T' ? 'mrounds__t' : 'mrounds__ct'}>{nameOf(kill.killer)}</span>
                    <span className="areplay__kill-weapon">
                      {kill.weapon}
                      {kill.hs ? ' ⦿' : ''}
                    </span>
                    <span className={kill.killerSide === 'T' ? 'mrounds__ct' : 'mrounds__t'}>{nameOf(kill.victim)}</span>
                  </div>
                ))}
              </div>
            }
          >
            {/* Smokes and fires, for as long as they lasted; flash and HE as a burst. */}
            {(facts?.nades ?? []).map((nade, index) => {
              if (nade.t1 === undefined || isLower(info, nade.z) !== lower) return null;
              const since = seconds - nade.t1;
              const where = point(info, nade.x, nade.y);
              if (nade.type === 'smoke' && since >= 0 && since < (nade.seconds || 18)) {
                return <circle key={index} cx={where.x} cy={where.y} r={144 * unit} className="areplay__smoke" />;
              }
              if (nade.type === 'fire' && since >= 0 && since < (nade.seconds || 7)) {
                return <circle key={index} cx={where.x} cy={where.y} r={110 * unit} className="areplay__fire" />;
              }
              if (nade.type === 'flash' && since >= 0 && since < 0.5) {
                return <circle key={index} cx={where.x} cy={where.y} r={(40 + since * 400) * unit} className="areplay__flash" style={{ opacity: 1 - since * 2 }} />;
              }
              if (nade.type === 'he' && since >= 0 && since < 0.6) {
                return <circle key={index} cx={where.x} cy={where.y} r={(60 + since * 450) * unit} className="areplay__he" style={{ opacity: 1 - since / 0.6 }} />;
              }
              return null;
            })}

            {/* Grenades in the air, with the line they have flown so far. */}
            {round.nades.map((nade, index) => {
              const local = position - nade.first;
              const steps = nade.path.length / 2;
              if (local < 0 || local > steps - 1) return null;
              const i = Math.floor(local);
              const j = Math.min(steps - 1, i + 1);
              const f = local - i;
              const now = point(info, lerp(nade.path[i * 2]!, nade.path[j * 2]!, f), lerp(nade.path[i * 2 + 1]!, nade.path[j * 2 + 1]!, f));
              const trail = [];
              for (let k = 0; k <= i; k++) {
                const p = point(info, nade.path[k * 2]!, nade.path[k * 2 + 1]!);
                trail.push(`${p.x.toFixed(1)},${p.y.toFixed(1)}`);
              }
              trail.push(`${now.x.toFixed(1)},${now.y.toFixed(1)}`);
              return (
                <g key={`n${index}`} className={`anade anade--${nade.type}`}>
                  <polyline points={trail.join(' ')} className="areplay__trail" />
                  <circle cx={now.x} cy={now.y} r={6} className="anade__land" />
                </g>
              );
            })}

            {/* The bomb on the ground or planted. */}
            {bomb && (bomb[1] === 1 || bomb[1] === 2) && (
              <g>
                {bomb[1] === 2 && (
                  <circle cx={point(info, bomb[2], bomb[3]).x} cy={point(info, bomb[2], bomb[3]).y} r={18 + ((position * 2) % 8) * 3} className="areplay__bomb-pulse" />
                )}
                <rect x={point(info, bomb[2], bomb[3]).x - 8} y={point(info, bomb[2], bomb[3]).y - 8} width={16} height={16} rx={3} className="areplay__bomb" />
              </g>
            )}

            {/* Players: the dead first so the living are drawn over them. */}
            {[...states]
              .sort((a, b) => (a.state?.hp ?? 0) - (b.state?.hp ?? 0))
              .map(({ track, state }) => {
                if (!state) return null;
                const where = point(info, state.x, state.y);
                const side = track.side === 'T' ? 't' : 'ct';
                const otherFloor = track.z !== null && isLower(info, state.z) !== lower;
                if (state.hp <= 0) {
                  return (
                    <g key={track.id} className={`areplay__dead areplay__dead--${side}`} opacity={otherFloor ? 0.25 : 0.7}>
                      <line x1={where.x - 8} y1={where.y - 8} x2={where.x + 8} y2={where.y + 8} />
                      <line x1={where.x + 8} y1={where.y - 8} x2={where.x - 8} y2={where.y + 8} />
                    </g>
                  );
                }
                const angle = (-state.yaw * Math.PI) / 180;
                return (
                  <g key={track.id} opacity={otherFloor ? 0.35 : 1}>
                    <line x1={where.x} y1={where.y} x2={where.x + Math.cos(angle) * 30} y2={where.y + Math.sin(angle) * 30} className={`areplay__look areplay__look--${side}`} />
                    {track.id === selected && <circle cx={where.x} cy={where.y} r={21} className="areplay__ring" />}
                    {carrier === track.id && <circle cx={where.x} cy={where.y} r={17} className="areplay__carrier" />}
                    <circle cx={where.x} cy={where.y} r={12} className={`areplay__player areplay__player--${side}${state.blind ? ' areplay__player--blind' : ''}`} />
                    <text x={where.x} y={where.y - 20} className="areplay__name">
                      {nameOf(track.id).slice(0, 12)}
                    </text>
                  </g>
                );
              })}
          </Radar>
        </div>

        {/* 8 Oct 2026: the gun sits under the name and the health has a
            heading, so a name is no longer cut to three letters ("Fra...")
            to make room for the gun, and "100" says what it is. */}
        <div className="areplay__side">
          <div className="areplay__head overline" aria-hidden="true">
            <span>{t('match.col.player')}</span>
            <span>{t('an.replay.health')}</span>
          </div>
          {[0, 1].map((team) => (
            <div key={team} className="areplay__team">
              {order
                .filter(({ track }) => teamOf(track.side) === team)
                .map(({ track, state }) => (
                  <div key={track.id} className={`areplay__row${!state || state.hp <= 0 ? ' areplay__row--dead' : ''}${track.id === selected ? ' areplay__row--you' : ''}`}>
                    <span className={`areplay__pip areplay__pip--${track.side === 'T' ? 't' : 'ct'}`} aria-hidden="true" />
                    <span className="areplay__who-block">
                      <span className="areplay__who">{nameOf(track.id)}</span>
                      <span className="areplay__gun">{state && state.hp > 0 ? state.weapon : ''}</span>
                    </span>
                    <span className="areplay__health" title={t('an.replay.health')}>
                      <span className="areplay__hp-n">{state && state.hp > 0 ? state.hp : ''}</span>
                      <span className="areplay__hp" aria-hidden="true">
                        <span style={{ width: `${Math.min(100, state?.hp ?? 0)}%` }} />
                      </span>
                    </span>
                  </div>
                ))}
            </div>
          ))}
          {facts && (
            <p className="row__meta row__meta--wrap areplay__facts">
              {t('an.rounds.round').replace('{n}', String(round.n))} · T ${facts.tEquip} · CT ${facts.ctEquip}
              {facts.planted ? ` · ${t('an.replay.planted')}${facts.site ? ` ${facts.site}` : ''}` : ''}
            </p>
          )}
        </div>
      </div>

      <div className="areplay__controls">
        <button type="button" className="areplay__play" onClick={() => {
          if (!playing && position >= last) setPosition(0);
          stopAt.current = null;
          setPlaying((value) => !value);
        }} aria-label={t(playing ? 'an.replay.pause' : 'an.replay.play')}>
          {playing ? '❚❚' : '▶'}
        </button>
        <span className="areplay__time">
          {clock(seconds)} / {clock(last / perSecond)}
        </span>
        <div
          className="areplay__bar"
          ref={barRef}
          onPointerDown={(event) => {
            event.currentTarget.setPointerCapture(event.pointerId);
            seekFromPointer(event);
          }}
          onPointerMove={(event) => {
            if (event.buttons === 1) seekFromPointer(event);
          }}
        >
          <span className="areplay__bar-fill" style={{ width: `${last > 0 ? (position / last) * 100 : 0}%` }} />
          {round.endsAt > 0 && round.endsAt < round.frames && (
            <span className="areplay__bar-end" style={{ left: `${(round.endsAt / Math.max(1, last)) * 100}%` }} />
          )}
          {killMarks}
        </div>
        <div className="achoice">
          {SPEEDS.map((value) => (
            <button key={value} type="button" className={`achoice__option${speed === value ? ' achoice__option--on' : ''}`} onClick={() => setSpeed(value)}>
              {value}×
            </button>
          ))}
        </div>
        <button type="button" className="awatch" disabled={replay.rounds[0]?.n === roundNumber} onClick={() => {
          const index = replay.rounds.findIndex((r) => r.n === roundNumber);
          if (index > 0) goToRound(replay.rounds[index - 1]!.n);
        }}>
          ‹
        </button>
        <button type="button" className="awatch" disabled={replay.rounds[replay.rounds.length - 1]?.n === roundNumber} onClick={() => {
          const index = replay.rounds.findIndex((r) => r.n === roundNumber);
          if (index >= 0 && index < replay.rounds.length - 1) goToRound(replay.rounds[index + 1]!.n);
        }}>
          ›
        </button>
      </div>
      <p className="row__meta row__meta--wrap">{t('an.replay.keys')}</p>
    </div>
  );
}
