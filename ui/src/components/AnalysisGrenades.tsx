import { useMemo, useState } from 'react';

import { Choice, Radar, useFloors } from './AnalysisRadar';
import { clock } from '../analysis';
import type { AnalysisNade, AnalysisPlayer, MatchAnalysisBody } from '../analysis';
import { isLower, toRadar } from '../radar';
import type { MessageKey } from '../i18n/catalog';
import { useT } from '../i18n/i18n';

/**
 * Every grenade the player threw: a line from where they stood to where it
 * went off, and what it did. Pick one on the map or in the list to see it on
 * its own; "Watch" opens the 2D replay a few seconds before the throw.
 */

type Kind = 'all' | AnalysisNade['type'];
const KIND_LABEL: Record<AnalysisNade['type'], MessageKey> = {
  flash: 'an.nade.flash',
  he: 'an.nade.he',
  smoke: 'an.nade.smoke',
  fire: 'an.nade.fire',
  decoy: 'an.nade.decoy',
};

interface Thrown extends AnalysisNade {
  round: number;
  index: number;
}

export function GrenadesView({
  body,
  player,
  onWatch,
}: {
  body: MatchAnalysisBody;
  player: AnalysisPlayer;
  onWatch: (round: number, seconds: number) => void;
}) {
  const t = useT();
  const { info, lower, setLower } = useFloors(body.map);
  const [kind, setKind] = useState<Kind>('all');
  const [picked, setPicked] = useState<number | null>(null);

  const all = useMemo(() => {
    const out: Thrown[] = [];
    for (const round of body.rounds) {
      for (const nade of round.nades ?? []) {
        if (nade.by === player.steamId) out.push({ ...nade, round: round.n, index: out.length });
      }
    }
    return out;
  }, [body, player.steamId]);
  const shown = all.filter((nade) => kind === 'all' || nade.type === kind);

  const result = (nade: Thrown): string => {
    if (nade.type === 'flash') {
      if (!nade.enemies && !nade.mates) return t('an.nade.nobody');
      const parts: string[] = [];
      if (nade.enemies) parts.push(t('an.nade.enemies').replace('{n}', String(nade.enemies)).replace('{s}', (nade.blind ?? 0).toFixed(1)));
      if (nade.mates) parts.push(t('an.nade.mates').replace('{n}', String(nade.mates)));
      return parts.join(' · ');
    }
    if (nade.type === 'he' || nade.type === 'fire') {
      return nade.damage ? `${nade.damage} ${t('match.damageShort')}` : t('an.nade.noDamage');
    }
    // In words (8 Oct 2026): a bare "18s" did not say what it measured.
    if (nade.type === 'smoke') return nade.seconds ? t('an.nade.lasted').replace('{s}', String(Math.round(nade.seconds))) : '—';
    return '—';
  };
  const grade = (nade: Thrown): 'good' | 'bad' | '' => {
    if (nade.type === 'flash') {
      if ((nade.mates ?? 0) > (nade.enemies ?? 0)) return 'bad';
      return nade.enemies ? 'good' : '';
    }
    if (nade.type === 'he' || nade.type === 'fire') return (nade.damage ?? 0) >= 25 ? 'good' : '';
    return '';
  };

  const counts = (['flash', 'he', 'smoke', 'fire'] as const).map((type) => ({
    type,
    n: all.filter((nade) => nade.type === type).length,
  }));

  return (
    <div className="amap">
      <div className="amap__main">
        <div className="amap__controls">
          <Choice
            value={kind}
            onChange={(value) => {
              setKind(value);
              setPicked(null);
            }}
            options={[
              { value: 'all' as Kind, label: `${t('an.nade.all')} ${all.length}` },
              ...counts.map((entry) => ({ value: entry.type as Kind, label: `${t(KIND_LABEL[entry.type])} ${entry.n}` })),
            ]}
          />
        </div>
        <Radar map={body.map} lower={lower} onFloor={setLower}>
          {info &&
            shown
              .filter((nade) => nade.t1 !== undefined && isLower(info, nade.z) === lower)
              .map((nade) => {
                const from = toRadar(info, nade.x0, nade.y0);
                const to = toRadar(info, nade.x, nade.y);
                const on = picked === nade.index;
                const dim = picked !== null && !on;
                return (
                  <g
                    key={nade.index}
                    className={`anade anade--${nade.type}${on ? ' anade--on' : ''}${dim ? ' anade--dim' : ''}`}
                    onClick={() => setPicked(on ? null : nade.index)}
                  >
                    <line x1={from.x} y1={from.y} x2={to.x} y2={to.y} className="anade__path" />
                    <circle cx={from.x} cy={from.y} r={5} className="anade__from" />
                    <circle cx={to.x} cy={to.y} r={on ? 16 : 11} className="anade__land" />
                  </g>
                );
              })}
        </Radar>
        <p className="row__meta row__meta--wrap amap__caption">{t('an.nade.caption')}</p>
      </div>
      <div className="amap__side">
        <p className="overline">{t('an.nade.list')}</p>
        {shown.length === 0 && <p className="row__meta">{t('an.nade.none')}</p>}
        <div className="anades">
          {shown.map((nade) => (
            <div
              key={nade.index}
              className={`anades__row${picked === nade.index ? ' anades__row--on' : ''}`}
              onClick={() => setPicked(picked === nade.index ? null : nade.index)}
            >
              <span className={`anades__type anade--${nade.type}`} aria-hidden="true" />
              <span className="anades__what">
                {t(KIND_LABEL[nade.type])}
                <span className="row__meta">
                  {' '}
                  · {t('an.rounds.round').replace('{n}', String(nade.round))} · {clock(nade.t)}
                </span>
              </span>
              <span className={`anades__result${grade(nade) === 'good' ? ' mdetail__up' : grade(nade) === 'bad' ? ' mdetail__down' : ''}`}>
                {result(nade)}
              </span>
              <button
                type="button"
                className="awatch"
                onClick={(event) => {
                  event.stopPropagation();
                  onWatch(nade.round, Math.max(0, nade.t - 2));
                }}
              >
                {t('an.watch')}
              </button>
            </div>
          ))}
        </div>
      </div>
    </div>
  );
}
