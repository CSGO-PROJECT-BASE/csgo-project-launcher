import { useMemo, useState } from 'react';

import { Panel } from './Panel';
import { OVERALL_METRICS, grade, gradeClass, gradePair } from '../analysis';
import type { Grade, Metrics, PlayerAnalysisMap } from '../analysis';
import type { RecentMatch } from '../bridge/types';
import type { MessageKey } from '../i18n/catalog';
import { useT } from '../i18n/i18n';
import { mapTitle, placeName } from '../radar';
import './StatsCharts.css';
import './StatsMore.css';

/**
 * The rest of the Stats page (4 Oct 2026, late): rounds by what the team
 * bought, clutches, the rounds that turn on one moment, best and worst spots,
 * weapons, teammates and rivals, habits, when the player plays best, and
 * records.
 *
 * 5 Oct 2026: these used to be one block with its own five tabs. Each panel
 * is now exported on its own, and the Stats page puts it on the tab it
 * belongs to (clutches with the duels, weapons with the aim, and so on).
 *
 * Everything here is worked out from the plain counts the host adds up
 * (match_analysis.cpp, style_counts and style_detail). A count about one
 * named thing has bars in its key: "pk|de_mirage|BombsiteA", "g|AK-47|k",
 * "vk|<steam id>".
 */

/** The player's counts, the same counts for whoever they are measured against, and what that group is called. */
interface PoolProps {
  style: Metrics | undefined;
  pool: Metrics | undefined;
  poolLabel: string;
}

const num = (style: Metrics | undefined, key: string): number => {
  const value = style?.[key];
  return typeof value === 'number' && Number.isFinite(value) ? value : 0;
};
/** a / b as a share, or undefined when there is nothing to divide by. */
const share = (style: Metrics | undefined, a: string, b: string): number | undefined => {
  const under = num(style, b);
  return under > 0 ? num(style, a) / under : undefined;
};
const percent = (value: number | undefined) => (value === undefined ? '—' : `${Math.round(value * 100)}%`);
/** Green, blue or red for a share against the others' share: five points either way is level. */
const against = (mine: number | undefined, theirs: number | undefined, lowerIsBetter = false): Grade | null => {
  if (mine === undefined || theirs === undefined) return null;
  const lead = (mine - theirs) * (lowerIsBetter ? -1 : 1);
  return lead > 0.05 ? 'good' : lead < -0.05 ? 'bad' : 'ok';
};
// 8 Oct 2026: map and place names come from radar.ts (mapTitle, placeName),
// so "dust2" reads "Dust 2" and "TopofMid" reads "Top of Mid" here as in the
// match analysis.

function Bar({ value, tone }: { value: number | undefined; tone?: Grade | null }) {
  return (
    <span className="smore__bar" aria-hidden="true">
      <span
        className={`smore__fill${tone ? ` smore__fill--${tone}` : ''}`}
        style={{ width: `${Math.max(0, Math.min(1, value ?? 0)) * 100}%` }}
      />
    </span>
  );
}

/* --- Rounds --------------------------------------------------------------- */

const BUYS: Array<[string, MessageKey]> = [
  ['buyPistol', 'st.buy.pistol'],
  ['buyEco', 'st.buy.eco'],
  ['buyForce', 'st.buy.force'],
  ['buyFull', 'st.buy.full'],
];

const KEY_ROUNDS: Array<[MessageKey, string, string]> = [
  ['st.turn.ok', 'okW', 'okR'],
  ['st.turn.od', 'odW', 'odR'],
  ['st.turn.plant', 'tPlantW', 'tPlantR'],
  ['st.turn.retake', 'ctRetakeW', 'ctRetakeR'],
];

/** How rounds go by what the team bought. */
export function BuyRoundsPanel({ style, pool, poolLabel }: PoolProps) {
  const t = useT();
  const adr = OVERALL_METRICS.find((metric) => metric.key === 'adr')!;
  return (
      <Panel title={t('st.buy.title')} className="smore__wide">
        <div className="mdetail__scroll">
          <table className="stat-table smore__table">
            <thead>
              <tr>
                <th className="overline">{t('st.buy.type')}</th>
                <th className="overline stat-table__num">{t('st.col.rounds')}</th>
                <th className="overline stat-table__num">{t('st.col.won')}</th>
                <th className="overline stat-table__num">{poolLabel}</th>
                <th className="overline stat-table__num">{t('st.col.kd')}</th>
                <th className="overline stat-table__num">ADR</th>
              </tr>
            </thead>
            <tbody>
              {BUYS.map(([key, label]) => {
                const rounds = num(style, `${key}R`);
                const won = share(style, `${key}W`, `${key}R`);
                const others = share(pool, `${key}W`, `${key}R`);
                const damage = rounds > 0 ? num(style, `${key}Dmg`) / rounds : undefined;
                return (
                  <tr key={key}>
                    <td>{t(label)}</td>
                    <td className="stat-table__num">{rounds || '—'}</td>
                    <td className={`stat-table__num${gradeClass(against(won, others))}`}>{percent(won)}</td>
                    <td className="stat-table__num">{percent(others)}</td>
                    {/* Everybody loses the fights on a saving round, so that row is not coloured. */}
                    <td
                      className={`stat-table__num${gradeClass(
                        rounds > 0 && key !== 'buyEco' ? gradePair(num(style, `${key}K`), num(style, `${key}D`)) : null,
                      )}`}
                    >
                      {rounds > 0 ? `${num(style, `${key}K`)}–${num(style, `${key}D`)}` : '—'}
                    </td>
                    {/* Damage on a saving round says little, so only bought rounds are coloured. */}
                    <td className={`stat-table__num${key === 'buyFull' || key === 'buyForce' ? gradeClass(grade(adr, damage)) : ''}`}>
                      {damage === undefined ? '—' : Math.round(damage)}
                    </td>
                  </tr>
                );
              })}
            </tbody>
          </table>
        </div>
      </Panel>
  );
}

/** Clutches won out of tried, 1 against 1 up to 1 against 5. */
export function ClutchPanel({ style, pool, poolLabel }: PoolProps) {
  const t = useT();
  return (
      <Panel title={t('st.clutch.title')} subtitle={t('st.clutch.sub')}>
        <div className="smore__rows">
          {[1, 2, 3, 4, 5].map((n) => {
            const tried = num(style, `c${n}N`);
            const won = share(style, `c${n}W`, `c${n}N`);
            const others = share(pool, `c${n}W`, `c${n}N`);
            const tone = against(won, others);
            return (
              <div className="smore__row" key={n}>
                <span className="smore__label">{t('st.clutch.row').replace('{n}', String(n))}</span>
                <Bar value={won} tone={tone} />
                <span className={`smore__value${gradeClass(tone)}`}>
                  {tried > 0 ? `${num(style, `c${n}W`)} / ${tried}` : '—'}
                </span>
                <span className="smore__note">{others === undefined ? '' : `${poolLabel} ${percent(others)}`}</span>
              </div>
            );
          })}
        </div>
      </Panel>
  );
}

/** Rounds that turn on one moment: the first kill, the first death, the plant. */
export function TurnPanel({ style, pool, poolLabel }: PoolProps) {
  const t = useT();
  return (
      <Panel title={t('st.turn.title')}>
        <div className="smore__rows">
          {KEY_ROUNDS.map(([label, wonKey, roundsKey]) => {
            const won = share(style, wonKey, roundsKey);
            const others = share(pool, wonKey, roundsKey);
            const tone = against(won, others);
            return (
              <div className="smore__row" key={wonKey}>
                <span className="smore__label">{t(label)}</span>
                <Bar value={won} tone={tone} />
                <span className={`smore__value${gradeClass(tone)}`}>{percent(won)}</span>
                <span className="smore__note">
                  {[
                    num(style, roundsKey) > 0 ? `${num(style, wonKey)} / ${num(style, roundsKey)}` : '',
                    others === undefined ? '' : `${poolLabel} ${percent(others)}`,
                  ]
                    .filter(Boolean)
                    .join(' · ')}
                </span>
              </div>
            );
          })}
        </div>
      </Panel>
  );
}

/* --- Maps and weapons ----------------------------------------------------- */

/** Fights needed in a place before it is called a good or a bad spot. */
const SPOT_MIN_FIGHTS = 3;

/** The counts about named places and named weapons, sorted out of the rest. */
function usePlacesAndGuns(style: Metrics | undefined) {
  return useMemo(() => {
    const places = new Map<string, Map<string, { k: number; d: number }>>();
    const guns = new Map<string, { k: number; hs: number; s: number; h: number; d: number }>();
    for (const [key, value] of Object.entries(style ?? {})) {
      if (typeof value !== 'number') continue;
      const parts = key.split('|');
      if ((parts[0] === 'pk' || parts[0] === 'pd') && parts.length === 3) {
        const map = places.get(parts[1]!) ?? new Map<string, { k: number; d: number }>();
        const place = map.get(parts[2]!) ?? { k: 0, d: 0 };
        if (parts[0] === 'pk') place.k += value;
        else place.d += value;
        map.set(parts[2]!, place);
        places.set(parts[1]!, map);
      } else if (parts[0] === 'g' && parts.length === 3) {
        const gun = guns.get(parts[1]!) ?? { k: 0, hs: 0, s: 0, h: 0, d: 0 };
        const field = parts[2] as 'k' | 'hs' | 's' | 'h' | 'd';
        if (field in gun) gun[field] += value;
        guns.set(parts[1]!, gun);
      }
    }
    const fights = (map: Map<string, { k: number; d: number }>) =>
      [...map.values()].reduce((sum, place) => sum + place.k + place.d, 0);
    return {
      maps: [...places.entries()].sort((a, b) => fights(b[1]) - fights(a[1])),
      weapons: [...guns.entries()]
        .filter(([, gun]) => gun.k > 0 || gun.s >= 20)
        .sort((a, b) => b[1].k - a[1].k || b[1].d - a[1].d)
        .slice(0, 12),
    };
  }, [style]);
}

/** Best and worst spots: kills against deaths in each named place, map by map. */
export function SpotsPanel({ style }: { style: Metrics | undefined }) {
  const t = useT();
  const { maps } = usePlacesAndGuns(style);
  const [picked, setPicked] = useState('');
  const current = maps.find(([map]) => map === picked) ?? maps[0];
  const spots = current
    ? [...current[1].entries()]
        .filter(([, place]) => place.k + place.d >= SPOT_MIN_FIGHTS)
        .map(([name, place]) => ({ name, ...place, lead: place.k - place.d }))
    : [];
  const best = [...spots].filter((spot) => spot.lead > 0).sort((a, b) => b.lead - a.lead || b.k - a.k).slice(0, 5);
  const worst = [...spots].filter((spot) => spot.lead < 0).sort((a, b) => a.lead - b.lead || b.d - a.d).slice(0, 5);
  const most = Math.max(1, ...spots.map((spot) => Math.max(spot.k, spot.d)));
  const list = (title: MessageKey, entries: typeof spots, tone: Grade) => (
    <div className="smore__spots">
      <p className="overline">{t(title)}</p>
      {entries.length === 0 ? (
        <p className="smore__note">{t('st.spots.none')}</p>
      ) : (
        entries.map((spot) => (
          <div className="smore__spot" key={spot.name}>
            <span className="smore__label">{placeName(spot.name)}</span>
            <span className="smore__pair" aria-hidden="true">
              <span className="smore__pair-k" style={{ width: `${(spot.k / most) * 100}%` }} />
              <span className="smore__pair-d" style={{ width: `${(spot.d / most) * 100}%` }} />
            </span>
            <span className={`smore__value grade--${tone}`}>
              {spot.k}–{spot.d}
            </span>
          </div>
        ))
      )}
    </div>
  );
  return (
      <Panel
        title={t('st.spots.title')}
        subtitle={t('st.spots.sub')}
        actions={maps.length === 1 && current ? <span className="overline">{mapTitle(current[0])}</span> : undefined}
      >
        {/* The map buttons sit on their own row under the heading. Beside the
            heading they squeezed it into a one-word-wide column (5 Oct 2026). */}
        {maps.length > 1 && (
          <div className="manalysis__tabs smore__maps" role="tablist">
            {maps.slice(0, 8).map(([map]) => (
              <button
                key={map}
                type="button"
                role="tab"
                aria-selected={current?.[0] === map}
                className={`manalysis__tab${current?.[0] === map ? ' manalysis__tab--on' : ''}`}
                onClick={() => setPicked(map)}
              >
                {mapTitle(map)}
              </button>
            ))}
          </div>
        )}
        {!current ? (
          <p className="empty-state__detail">{t('st.spots.none')}</p>
        ) : (
          <div className="smore__two">
            {list('st.spots.best', best, 'good')}
            {list('st.spots.worst', worst, 'bad')}
          </div>
        )}
      </Panel>
  );
}

/** Kills, headshot share, shots that hit and damage for each weapon. */
export function WeaponsPanel({ style }: { style: Metrics | undefined }) {
  const t = useT();
  const { weapons } = usePlacesAndGuns(style);
  return (
      // Full width (8 Oct 2026): beside the habits, five columns left the
      // weapon names no room at all.
      <Panel title={t('st.guns.title')} className="smore__wide">
        {weapons.length === 0 ? (
          <p className="empty-state__detail">{t('st.spots.none')}</p>
        ) : (
          <div className="mdetail__scroll">
            <table className="stat-table smore__table">
              <thead>
                <tr>
                  <th className="overline">{t('an.col.weapon')}</th>
                  <th className="overline stat-table__num">{t('an.col.kills')}</th>
                  <th className="overline stat-table__num">{t('prf.stats.headshots')}</th>
                  <th className="overline stat-table__num">{t('st.guns.hit')}</th>
                  <th className="overline stat-table__num">{t('an.col.damage')}</th>
                </tr>
              </thead>
              <tbody>
                {weapons.map(([name, gun]) => (
                  <tr key={name}>
                    <td>{name}</td>
                    <td className="stat-table__num">{gun.k}</td>
                    <td className="stat-table__num">{gun.k > 0 ? `${Math.round((gun.hs * 100) / gun.k)}%` : '—'}</td>
                    <td className="stat-table__num">{gun.s > 0 ? `${Math.round((gun.h * 100) / gun.s)}%` : '—'}</td>
                    <td className="stat-table__num">{Math.round(gun.d).toLocaleString()}</td>
                  </tr>
                ))}
              </tbody>
            </table>
          </div>
        )}
      </Panel>
  );
}

/* --- Teammates and rivals ------------------------------------------------- */

/** Who the player plays with, and who they fight most: two panels side by side. */
export function PeoplePanels({ style, people }: { style: Metrics | undefined; people: Record<string, string> | undefined }) {
  const t = useT();
  const { mates, rivals } = useMemo(() => {
    const ids = new Set<string>();
    for (const key of Object.keys(style ?? {})) {
      const [kind, id] = key.split('|');
      if (id && (kind === 'wm' || kind === 'vk' || kind === 'vd')) ids.add(`${kind === 'wm' ? 'm' : 'r'}:${id}`);
    }
    const mateList = [...ids]
      .filter((entry) => entry.startsWith('m:'))
      .map((entry) => entry.slice(2))
      .map((id) => ({ id, maps: num(style, `wm|${id}`), won: num(style, `ww|${id}`) }))
      .sort((a, b) => b.maps - a.maps || b.won - a.won)
      .slice(0, 8);
    const rivalList = [...new Set([...ids].filter((entry) => entry.startsWith('r:')).map((entry) => entry.slice(2)))]
      .map((id) => ({
        id,
        kills: num(style, `vk|${id}`),
        deaths: num(style, `vd|${id}`),
        maps: num(style, `om|${id}`),
        won: num(style, `ow|${id}`),
      }))
      .sort((a, b) => b.kills + b.deaths - (a.kills + a.deaths))
      .slice(0, 8);
    return { mates: mateList, rivals: rivalList };
  }, [style]);
  // The host names the people at the top of each list; anybody else is shown
  // by the end of their Steam number rather than left blank.
  const nameOf = (id: string) => people?.[id] || `…${id.slice(-5)}`;
  const winTone = (won: number, maps: number): Grade | null =>
    maps < 2 ? null : won * 100 >= maps * 55 ? 'good' : won * 100 <= maps * 45 ? 'bad' : 'ok';
  return (
    <div className="smore__grid">
      <Panel title={t('st.people.mates')}>
        {mates.length === 0 ? (
          <p className="empty-state__detail">{t('st.people.none')}</p>
        ) : (
          <table className="stat-table smore__table">
            <thead>
              <tr>
                <th className="overline">{t('match.col.player')}</th>
                <th className="overline stat-table__num">{t('st.people.maps')}</th>
                <th className="overline stat-table__num">{t('st.col.won')}</th>
              </tr>
            </thead>
            <tbody>
              {mates.map((mate) => (
                <tr key={mate.id}>
                  <td>{nameOf(mate.id)}</td>
                  <td className="stat-table__num">{mate.maps}</td>
                  <td className={`stat-table__num${gradeClass(winTone(mate.won, mate.maps))}`}>
                    {percent(mate.maps > 0 ? mate.won / mate.maps : undefined)}
                  </td>
                </tr>
              ))}
            </tbody>
          </table>
        )}
      </Panel>
      <Panel title={t('st.people.rivals')}>
        {rivals.length === 0 ? (
          <p className="empty-state__detail">{t('st.people.none')}</p>
        ) : (
          <table className="stat-table smore__table">
            <thead>
              <tr>
                <th className="overline">{t('match.col.player')}</th>
                <th className="overline stat-table__num">{t('st.col.kd')}</th>
                <th className="overline stat-table__num">{t('st.people.maps')}</th>
                <th className="overline stat-table__num">{t('st.col.won')}</th>
              </tr>
            </thead>
            <tbody>
              {rivals.map((rival) => (
                <tr key={rival.id}>
                  <td>{nameOf(rival.id)}</td>
                  <td className={`stat-table__num${gradeClass(gradePair(rival.kills, rival.deaths))}`}>
                    {rival.kills}–{rival.deaths}
                  </td>
                  <td className="stat-table__num">{rival.maps}</td>
                  <td className={`stat-table__num${gradeClass(winTone(rival.won, rival.maps))}`}>
                    {percent(rival.maps > 0 ? rival.won / rival.maps : undefined)}
                  </td>
                </tr>
              ))}
            </tbody>
          </table>
        )}
      </Panel>
    </div>
  );
}

/* --- Habits, and when the player plays best ------------------------------- */

/** Game units to metres. */
const METRES = 0.01905;

type HabitKey = 'flashHit' | 'flashKill' | 'firstBullet' | 'ttk' | 'unspent' | 'ecoBroken' | 'distT' | 'distCT';

/**
 * Habits measured by the newer recordings reader. `only` picks which ones
 * this panel shows, so the flashbang habits can sit with the utility figures
 * and the first bullet with the aim.
 */
export function HabitsPanel({ style, pool, poolLabel, only, title }: PoolProps & { only: HabitKey[]; title?: string }) {
  const t = useT();
  const metres = (value: number | undefined) => (value === undefined ? '—' : `${(value * METRES).toFixed(1)} m`);
  const money = (value: number | undefined) => (value === undefined ? '—' : `$${Math.round(value).toLocaleString()}`);
  const seconds = (value: number | undefined) => (value === undefined ? '—' : `${value.toFixed(2)} s`);
  const all: Record<
    HabitKey,
    { a: string; b: string; show: (value: number | undefined) => string; lower?: boolean; plain?: boolean }
  > = {
    flashHit: { a: 'flashesHit', b: 'flashesThrown', show: percent },
    flashKill: { a: 'flashesLedToKill', b: 'flashesThrown', show: percent },
    firstBullet: { a: 'firstBulletHits', b: 'firstBulletShots', show: percent },
    ttk: { a: 'ttkSum', b: 'ttkN', show: seconds, lower: true },
    unspent: { a: 'unspentLostSum', b: 'unspentLostN', show: money, lower: true },
    ecoBroken: { a: 'ecoBroken', b: 'ecoRounds', show: percent, lower: true },
    // How far from the team somebody plays is a style, not a merit.
    distT: { a: 'tMateDistSum', b: 'tMateDistN', show: metres, plain: true },
    distCT: { a: 'ctMateDistSum', b: 'ctMateDistN', show: metres, plain: true },
  };
  const measured = num(style, 'mateDistN') > 0 || num(style, 'firstBulletShots') > 0;
  return (
    <Panel title={title ?? t('st.habit.title')} subtitle={t('st.habit.sub')}>
      {!measured ? (
        <p className="empty-state__detail">{t('st.habit.none')}</p>
      ) : (
        <div className="smore__rows">
          {only.map((key) => {
            const habit = all[key];
            const mine = share(style, habit.a, habit.b);
            const others = share(pool, habit.a, habit.b);
            // Judged by how far from the others' figure, as a share of it.
            const lead =
              mine === undefined || others === undefined || others === 0
                ? null
                : ((mine - others) / Math.abs(others)) * (habit.lower ? -1 : 1);
            const tone: Grade | null = habit.plain || lead === null ? null : lead > 0.1 ? 'good' : lead < -0.1 ? 'bad' : 'ok';
            return (
              <div className="smore__row smore__row--fact" key={key}>
                <span className="smore__label">{t(`st.habit.${key}` as MessageKey)}</span>
                <span className={`smore__value${gradeClass(tone)}`}>{habit.show(mine)}</span>
                <span className="smore__note">{others === undefined ? '' : `${poolLabel} ${habit.show(others)}`}</span>
              </div>
            );
          })}
        </div>
      )}
    </Panel>
  );
}

/** When the player plays best: average rating by weekday and by time of day. */
export function WhenPanel({ recent }: { recent: PlayerAnalysisMap[] }) {
  const t = useT();
  const rating = OVERALL_METRICS.find((metric) => metric.key === 'rating')!;
  // In the player's own clock.
  const when = useMemo(() => {
    const days = Array.from({ length: 7 }, () => ({ sum: 0, n: 0 }));
    const parts = Array.from({ length: 4 }, () => ({ sum: 0, n: 0 }));
    for (const map of recent) {
      if (typeof map.rating !== 'number' || !map.at) continue;
      const at = new Date(map.at * 1000);
      const day = (at.getDay() + 6) % 7; // Monday first
      days[day]!.sum += map.rating;
      days[day]!.n += 1;
      const hour = at.getHours();
      const part = hour < 6 ? 3 : hour < 12 ? 0 : hour < 18 ? 1 : 2;
      parts[part]!.sum += map.rating;
      parts[part]!.n += 1;
    }
    return { days, parts };
  }, [recent]);
  // 1 January 2024 was a Monday: the weekday names come from the player's own language.
  const dayName = (index: number) => new Date(2024, 0, 1 + index).toLocaleDateString(undefined, { weekday: 'short' });
  const partNames: MessageKey[] = ['st.when.morning', 'st.when.afternoon', 'st.when.evening', 'st.when.night'];
  const columns = (entries: Array<{ sum: number; n: number }>, name: (index: number) => string) => (
    <div className="smore__when" style={{ gridTemplateColumns: `repeat(${entries.length}, minmax(0, 1fr))` }}>
      {entries.map((entry, index) => {
        const value = entry.n > 0 ? entry.sum / entry.n : undefined;
        const tone = grade(rating, value) ?? 'ok';
        return (
          <div className="smore__when-col" key={index} title={`${entry.n}`}>
            <span className={`smore__when-value${value === undefined ? '' : ` grade--${tone}`}`}>
              {value === undefined ? '—' : value.toFixed(2)}
            </span>
            <span className="smore__when-plot">
              {value !== undefined && (
                <span className={`smore__when-bar smore__fill--${tone}`} style={{ height: `${Math.min(100, (value / 1.6) * 100)}%` }} />
              )}
            </span>
            <span className="smore__when-name">{name(index)}</span>
            <span className="smore__when-n">{entry.n > 0 ? entry.n : ''}</span>
          </div>
        );
      })}
    </div>
  );
  return (
    <Panel title={t('st.when.title')} subtitle={t('st.when.sub')}>
      {columns(when.days, dayName)}
      {columns(when.parts, (index) => t(partNames[index]!))}
    </Panel>
  );
}

/* --- Records -------------------------------------------------------------- */

export function RecordsPanel({
  rows,
  recent,
  best,
}: {
  rows: RecentMatch[];
  recent: PlayerAnalysisMap[];
  /** 23 Dec 2026: the host's most kills over the whole scope; the newest maps alone missed older ones. */
  best?: RecentMatch;
}) {
  const t = useT();
  // `rows` is newest first. A drawn map ends a streak either way.
  const results = rows.map((row) => (row.roundsWon > row.roundsLost ? 1 : row.roundsWon < row.roundsLost ? -1 : 0));
  let longest = 0;
  let run = 0;
  for (const result of results) {
    run = result === 1 ? run + 1 : 0;
    longest = Math.max(longest, run);
  }
  let current = 0;
  for (const result of results) {
    if (result === 0 || (current !== 0 && Math.sign(current) !== result)) break;
    current += result;
  }
  const dayOf = (seconds: number) =>
    new Date(seconds * 1000).toLocaleDateString(undefined, { day: 'numeric', month: 'short', year: 'numeric' });
  const bestRow = (value: (row: RecentMatch) => number | null) =>
    rows.reduce<{ row: RecentMatch; value: number } | null>((best, row) => {
      const mine = value(row);
      return mine !== null && (best === null || mine > best.value) ? { row, value: mine } : best;
    }, null);
  const bestMap = (key: 'rating' | 'adr') =>
    recent.reduce<PlayerAnalysisMap | null>(
      (best, map) => (typeof map[key] === 'number' && (best === null || (map[key] as number) > (best[key] as number)) ? map : best),
      null,
    );
  const kills = best ? { row: best, value: best.kills } : bestRow((row) => row.kills);
  const gain = bestRow((row) => (row.mode !== 'wingman' && row.mode !== 'league' && row.mode !== 'cup' && typeof row.eloDelta === 'number' ? row.eloDelta : null));
  const rating = bestMap('rating');
  const adr = bestMap('adr');
  const tiles: Array<{ label: MessageKey; value: string; note?: string; tone?: Grade }> = [
    // 29 Nov 2026: "1 win" / "1 loss", not "1 wins" / "1 losses".
    { label: 'st.rec.streak', value: longest > 0 ? (longest === 1 ? t('st.rec.win') : t('st.rec.wins').replace('{n}', String(longest))) : '—' },
    {
      label: 'st.rec.now',
      value:
        current === 0
          ? '—'
          : Math.abs(current) === 1
            ? t(current > 0 ? 'st.rec.win' : 'st.rec.loss')
            : t(current > 0 ? 'st.rec.wins' : 'st.rec.losses').replace('{n}', String(Math.abs(current))),
      tone: current > 0 ? 'good' : current < 0 ? 'bad' : undefined,
    },
    {
      label: 'st.rec.kills',
      value: kills ? String(kills.value) : '—',
      note: kills ? `${kills.row.mapLabel || mapTitle(kills.row.map)} · ${dayOf(kills.row.timestamp)}` : undefined,
    },
    {
      label: 'st.rec.rating',
      value: rating ? (rating.rating as number).toFixed(2) : '—',
      note: rating ? `${mapTitle(rating.map)} · ${dayOf(rating.at)}` : undefined,
    },
    {
      label: 'st.rec.adr',
      value: adr ? String(Math.round(adr.adr as number)) : '—',
      note: adr ? `${mapTitle(adr.map)} · ${dayOf(adr.at)}` : undefined,
    },
    {
      label: 'st.rec.gain',
      value: gain && gain.value > 0 ? `+${gain.value} SR` : '—',
      note: gain && gain.value > 0 ? `${gain.row.mapLabel || mapTitle(gain.row.map)} · ${dayOf(gain.row.timestamp)}` : undefined,
      tone: gain && gain.value > 0 ? 'good' : undefined,
    },
  ];
  return (
    <Panel title={t('st.rec.title')}>
      <div className="smore__records">
        {tiles.map((tile) => (
          <div className="smore__record" key={tile.label}>
            <p className="overline">{t(tile.label)}</p>
            <p className={`smore__record-value${tile.tone ? ` grade--${tile.tone}` : ''}`}>{tile.value}</p>
            {tile.note && <p className="smore__note">{tile.note}</p>}
          </div>
        ))}
      </div>
    </Panel>
  );
}
