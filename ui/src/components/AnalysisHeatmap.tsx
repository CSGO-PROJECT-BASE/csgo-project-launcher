import { useEffect, useMemo, useRef, useState } from 'react';

import { Choice, Radar, useFloors } from './AnalysisRadar';
import type { AnalysisPlayer, MatchAnalysisBody } from '../analysis';
import { RADAR_SIZE, isLower, placeName, toRadar } from '../radar';
import { useT } from '../i18n/i18n';

/**
 * Where the kills happened. Green is where the player (or everyone) got
 * kills from, red is where they died; the more that happened in one spot the
 * brighter it glows. Beside it, the same thing by the map's own place names:
 * where this player wins fights and where they lose them.
 */

interface Point {
  x: number;
  y: number;
  kill: boolean;
  round: number;
  /** The other end of the fight, for the line drawn on hover. */
  ox: number;
  oy: number;
  label: string;
}

const HEAT_PIXELS = 512;

export function HeatmapView({
  body,
  player,
  nameOf,
}: {
  body: MatchAnalysisBody;
  player: AnalysisPlayer;
  nameOf: (steamId: string | undefined) => string;
}) {
  const t = useT();
  const { info, lower, setLower } = useFloors(body.map);
  const [who, setWho] = useState<'player' | 'everyone'>('player');
  const [what, setWhat] = useState<'both' | 'kills' | 'deaths'>('both');
  const [side, setSide] = useState<'all' | 'T' | 'CT'>('all');
  const [hover, setHover] = useState<number | null>(null);
  const canvasRef = useRef<HTMLCanvasElement | null>(null);

  const points = useMemo(() => {
    const out: Point[] = [];
    if (!info) return out;
    for (const round of body.rounds) {
      for (const kill of round.kills) {
        if (!kill.killer || kill.teamKill) continue;
        const killerSide = kill.killerSide ?? 'T';
        const victimSide = killerSide === 'T' ? 'CT' : 'T';
        const from = toRadar(info, kill.kx, kill.ky);
        const to = toRadar(info, kill.vx, kill.vy);
        const label = `${nameOf(kill.killer)} › ${nameOf(kill.victim)} · ${kill.weapon} · ${t('an.rounds.round').replace('{n}', String(round.n))}`;
        const killShown = (who === 'everyone' || kill.killer === player.steamId) && (side === 'all' || side === killerSide);
        const deathShown = (who === 'everyone' || kill.victim === player.steamId) && (side === 'all' || side === victimSide);
        if (what !== 'deaths' && killShown && isLower(info, kill.kz ?? kill.vz) === lower) {
          out.push({ x: from.x, y: from.y, kill: true, round: round.n, ox: to.x, oy: to.y, label });
        }
        if (what !== 'kills' && deathShown && isLower(info, kill.vz) === lower) {
          out.push({ x: to.x, y: to.y, kill: false, round: round.n, ox: from.x, oy: from.y, label });
        }
      }
    }
    return out;
  }, [body, info, lower, nameOf, player.steamId, side, t, what, who]);

  // The glow: every point is a soft blob, and blobs add up where they overlap.
  useEffect(() => {
    const canvas = canvasRef.current;
    const context = canvas?.getContext('2d');
    if (!canvas || !context) return;
    context.clearRect(0, 0, HEAT_PIXELS, HEAT_PIXELS);
    context.globalCompositeOperation = 'lighter';
    const ratio = HEAT_PIXELS / RADAR_SIZE;
    for (const point of points) {
      const x = point.x * ratio;
      const y = point.y * ratio;
      const glow = context.createRadialGradient(x, y, 0, x, y, 30);
      const colour = point.kill ? '59, 203, 115' : '227, 75, 87';
      glow.addColorStop(0, `rgba(${colour}, 0.42)`);
      glow.addColorStop(1, `rgba(${colour}, 0)`);
      context.fillStyle = glow;
      context.fillRect(x - 30, y - 30, 60, 60);
    }
  }, [points]);

  const places = useMemo(() => {
    const table = new Map<string, { kills: number; deaths: number }>();
    for (const round of body.rounds) {
      for (const kill of round.kills) {
        if (!kill.killer || kill.teamKill) continue;
        if (kill.killer === player.steamId && kill.kp) {
          const row = table.get(kill.kp) ?? { kills: 0, deaths: 0 };
          row.kills++;
          table.set(kill.kp, row);
        }
        if (kill.victim === player.steamId && kill.vp) {
          const row = table.get(kill.vp) ?? { kills: 0, deaths: 0 };
          row.deaths++;
          table.set(kill.vp, row);
        }
      }
    }
    return [...table.entries()]
      .map(([place, row]) => ({ place, ...row }))
      .sort((a, b) => b.kills + b.deaths - (a.kills + a.deaths))
      .slice(0, 10);
  }, [body, player.steamId]);
  const most = Math.max(1, ...places.map((row) => Math.max(row.kills, row.deaths)));
  const active = hover === null ? null : points[hover] ?? null;

  return (
    <div className="amap">
      <div className="amap__main">
        <div className="amap__controls">
          <Choice
            value={who}
            onChange={setWho}
            options={[
              { value: 'player', label: nameOf(player.steamId) },
              { value: 'everyone', label: t('an.heat.everyone') },
            ]}
          />
          <Choice
            value={what}
            onChange={setWhat}
            options={[
              { value: 'both', label: t('an.heat.both') },
              { value: 'kills', label: t('an.col.kills') },
              { value: 'deaths', label: t('an.heat.deaths') },
            ]}
          />
          <Choice
            value={side}
            onChange={setSide}
            options={[
              { value: 'all', label: t('an.heat.bothSides') },
              { value: 'T', label: 'T' },
              { value: 'CT', label: 'CT' },
            ]}
          />
        </div>
        <Radar
          map={body.map}
          lower={lower}
          onFloor={setLower}
          under={<canvas ref={canvasRef} className="aradar__heat" width={HEAT_PIXELS} height={HEAT_PIXELS} />}
        >
          {active && <line x1={active.x} y1={active.y} x2={active.ox} y2={active.oy} className="amap__link" />}
          {points.map((point, index) => (
            <circle
              key={index}
              cx={point.x}
              cy={point.y}
              r={hover === index ? 11 : 7}
              className={point.kill ? 'amap__dot amap__dot--kill' : 'amap__dot amap__dot--death'}
              onPointerEnter={() => setHover(index)}
              onPointerLeave={() => setHover((current) => (current === index ? null : current))}
            />
          ))}
        </Radar>
        <p className="row__meta row__meta--wrap amap__caption">
          {active ? active.label : t('an.heat.caption')}
        </p>
      </div>
      <div className="amap__side">
        <p className="overline">{t('an.heat.places').replace('{name}', nameOf(player.steamId))}</p>
        {places.length === 0 && <p className="row__meta">{t('an.heat.noPlaces')}</p>}
        {places.map((row) => (
          <div className="aplace" key={row.place}>
            {/* In words: "BombsiteA" printed run together (8 Oct 2026). */}
            <span className="aplace__name">{placeName(row.place)}</span>
            <span className="aplace__bars" aria-hidden="true">
              <span className="aplace__bar aplace__bar--kills" style={{ width: `${(row.kills / most) * 100}%` }} />
              <span className="aplace__bar aplace__bar--deaths" style={{ width: `${(row.deaths / most) * 100}%` }} />
            </span>
            <span className="aplace__count">
              <span className="mdetail__up">{row.kills}</span>–<span className="mdetail__down">{row.deaths}</span>
            </span>
          </div>
        ))}
      </div>
    </div>
  );
}
