import { Suspense, useEffect, useState } from 'react';

import { bridge } from '../bridge/bridge';
import type { MessageKey } from '../i18n/catalog';
import { useI18n, useT } from '../i18n/i18n';
import { warmupRoutineFromDrills } from '../warmupCode';
import { placeName } from './AnalysisCoach';
import { MatchDetail } from './MatchDetail';
import { MembersLock } from './MembersLock';
import { Panel } from './Panel';
import './SundayCoaching.css';

/**
 * 22 Dec 2026, the Sunday coaching session (Supporter and above). Every Sunday
 * at 18:00 UK the host makes one session from the player's week (Sunday 17:00
 * to Sunday 17:00): your week, last week's focus, two rounds to learn from, a
 * round to be proud of, your habits with proof, this week's focus with a goal,
 * and a 15-minute plan. Everything shown comes from the host's session; the
 * page adds no facts of its own.
 *
 * Players without a membership see one made-up example, clearly marked. A
 * player whose membership ended keeps their earlier sessions. Player page:
 * calm, no glow except the one main button (the members card's).
 */

type Goal = { kind: 'of20' | 'figure' | 'perMatch'; g: number; up: boolean; habit?: string };
type Focus = {
  none?: boolean;
  /** Fourth read: no habit, but the costliest after-match fix this week. Not tracked. */
  pointer?: { id: string; side: string };
  id?: string;
  side?: string;
  value?: number;
  share?: boolean;
  habit?: boolean;
  goal?: Goal;
  kept?: boolean;
  /** Sundays in a row the goal was hit (fifth read: one more and it is done). */
  met?: number;
  drill?: string;
  inMatches?: number;
  matches?: number;
};
type Last = {
  state: 'first' | 'none' | 'better' | 'same' | 'worse' | 'few' | 'hit' | 'within';
  id?: string;
  side?: string;
  before?: number;
  now?: number;
  share?: boolean;
  habit?: boolean;
  met?: boolean;
  ended?: 'met' | 'rest' | 'parked';
  endedInside?: boolean;
};
type KeyRound = {
  r: number;
  side: string;
  id: string;
  match: string;
  map: string;
  t?: number;
  try: string;
  us?: number;
  them?: number;
  buy?: string;
  buyThem?: string;
  place?: string;
  weapon?: string;
  traded?: boolean;
  own?: boolean;
  first?: boolean;
  held?: string;
  mate?: number;
  flashAgo?: number;
  /** A team flash round: team-mates it blinded, and how many were killed while blind. */
  mates?: number;
  died?: number;
  /** flashNoFollow: enemies the flash blinded. */
  enemies?: number;
  /** missedTrade: where the team-mate died. */
  matePlace?: string;
  /** awpStay: seconds from the AWP kill to the death. */
  secs?: number;
};
type Habit = { habit: string; side?: string; share?: boolean; m: number; n: number; maps?: number; v?: number; good?: boolean };
export type SessionBody = {
  v: number;
  week: number;
  kind: 'full' | 'short';
  readerOld?: boolean;
  yourWeek: {
    matches: number;
    wins: number;
    rating: number;
    usual?: number;
    lost?: boolean;
    good?: { id: string; side?: string; m?: number; n?: number; map?: string; rating?: number };
  };
  last?: Last;
  focus?: Focus;
  key: KeyRound[];
  proud?: { kind: 'clutch' | 'multi'; r: number; against?: number; kills?: number; map: string; match: string };
  habits?: Habit[];
  plan?: { map: string; drills: string[]; mostPlayed?: boolean };
};
type Session = { week: number; opened: boolean; useful?: boolean; body: SessionBody };

/**
 * The example for players without a membership. Made up, about nobody: no
 * names, no real match. Marked as an example wherever it shows.
 */
const EXAMPLE: Session = {
  week: 0,
  opened: true,
  body: {
    v: 1,
    week: 0,
    kind: 'full',
    yourWeek: {
      matches: 6,
      wins: 4,
      rating: 108,
      usual: 101,
      good: { id: 'openings', side: 'T', m: 7, n: 9 },
    },
    last: { state: 'better', id: 'untraded', side: 'T', before: 0.5, now: 0.33, share: true, habit: true },
    focus: {
      id: 'repeek',
      side: 'CT',
      value: 0.3,
      share: true,
      habit: true,
      goal: { kind: 'of20', g: 2, up: false },
      drill: 'repeek',
    },
    key: [
      {
        r: 14,
        side: 'CT',
        id: 'repeek',
        match: '',
        map: 'de_mirage',
        try: 'repeek.a',
        us: 4,
        them: 3,
        buy: 'full',
        buyThem: 'full',
        place: 'Connector',
        weapon: 'AK-47',
        traded: false,
      },
      {
        r: 6,
        side: 'T',
        id: 'untraded',
        match: '',
        map: 'de_inferno',
        try: 'untraded.a',
        us: 5,
        them: 5,
        buy: 'force',
        buyThem: 'full',
        place: 'Banana',
        weapon: 'M4A1-S',
        traded: false,
      },
    ],
    proud: { kind: 'clutch', r: 19, against: 2, map: 'de_mirage', match: '' },
    habits: [
      { habit: 'repeek', side: 'CT', share: true, m: 6, n: 20, maps: 15 },
      { habit: 'tradeKill', side: 'T', share: true, m: 9, n: 21, maps: 15, good: true },
    ],
    plan: { map: 'de_mirage', drills: ['dm', 'repeek', 'xfire'] },
  },
};

// The recording already gives a weapon's own name ("Desert Eagle"): shown as it is.

function fill(text: string, values: Record<string, string | number>): string {
  return text.replace(/\{(\w+)\}/g, (all, name: string) => (name in values ? String(values[name]) : all));
}

function mapName(map: string): string {
  const bare = map.replace(/^[a-z]{2}_/, '').replace(/_/g, ' ');
  return bare ? bare.charAt(0).toUpperCase() + bare.slice(1) : map;
}

const FOCUS_KEYS = new Set([
  'openingDuels', 'untraded', 'diedAhead', 'caughtOut', 'awpStay', 'awpNoPick', 'repeek', 'teamFlash',
  'unusedUtility', 'missedTrade', 'lurkEarly', 'anchorEarly', 'rotateLate', 'deathSpot', 'bombLost',
  'flashNoFollow', 'teamAfterFirst', 'noUtility',
]);
const HABIT_KEYS = new Set([
  'dryDuels', 'firstDuelWin', 'farDeaths', 'missedTrades', 'earlyAlone', 'early20', 'flashLed', 'teamFlash',
  'unused', 'awpLost', 'repeek', 'tradeKill', 'enemiesPerFlash', 'firstPicks', 'lateKills', 'untraded',
  'clutches', 'noDamage',
]);
const BUYS = new Set(['pistol', 'eco', 'force', 'full']);

/** The Coaching tab on the player's own Stats page. */
export function SundayCoaching() {
  const t = useT();
  const [state, setState] = useState<{
    access: 'loading' | 'open' | 'locked' | 'unknown';
    sessions: Session[];
    lastWeek?: number;
  }>({ access: 'loading', sessions: [] });
  const [attempt, setAttempt] = useState(0);
  const [week, setWeek] = useState<number | null>(null);
  useEffect(() => {
    let cancelled = false;
    bridge
      .invoke('profile/coaching', { opened: true })
      .then((answer) => {
        if (cancelled) return;
        const sessions = Array.isArray(answer.sessions) ? (answer.sessions as Session[]) : [];
        const access = answer.enabled ? answer.access : 'unknown';
        setState({ access, sessions, lastWeek: typeof answer.lastWeek === 'number' ? answer.lastWeek : undefined });
        window.dispatchEvent(new CustomEvent(COACHING_SEEN_EVENT));
      })
      .catch(() => {
        if (!cancelled) setState({ access: 'unknown', sessions: [] });
      });
    return () => {
      cancelled = true;
    };
  }, [attempt]);

  if (state.access === 'loading') return null;
  if (state.access === 'unknown') {
    return (
      <Panel title={t('sun.title')}>
        <p className="row__meta row__meta--wrap">{t('coach.unknown')}</p>
        <button type="button" className="btn btn--secondary" onClick={() => setAttempt((n) => n + 1)}>
          {t('common.retry')}
        </button>
      </Panel>
    );
  }
  const locked = state.access === 'locked';
  if (locked && state.sessions.length === 0) {
    return (
      <div className="sunday">
        <MembersLock title={t('sun.lockedTitle')} text={t('sun.lockedText')} />
        <p className="sunday__example-note">{t('sun.example')}</p>
        <SessionView session={EXAMPLE} example />
      </div>
    );
  }
  if (state.sessions.length === 0) {
    return (
      <Panel title={t('sun.title')}>
        <p className="row__meta row__meta--wrap">{t('sun.about')}</p>
        <p className="row__meta row__meta--wrap">{t('sun.waiting')}</p>
      </Panel>
    );
  }
  const shown = state.sessions.find((s) => s.week === week) ?? state.sessions[0]!;
  // No session for the week just gone: no full matches. Said on the page only,
  // never as a message, and only once that week's sessions are out.
  const quietWeek =
    !locked &&
    state.lastWeek !== undefined &&
    state.sessions[0]!.week < state.lastWeek &&
    Date.now() / 1000 >= state.lastWeek + 7 * 86400 + 2 * 3600;
  return (
    <div className="sunday">
      {locked && <p className="sunday__note">{t('sun.lockedOld')}</p>}
      {quietWeek && <p className="sunday__note">{t('sun.none.week')}</p>}
      {state.sessions.length > 1 && (
        <div className="sunday__weeks" role="tablist" aria-label={t('sun.pick')}>
          {state.sessions.map((s) => (
            <button
              key={s.week}
              type="button"
              role="tab"
              aria-selected={s.week === shown.week}
              className={`tab${s.week === shown.week ? ' tab--current' : ''}`}
              onClick={() => setWeek(s.week)}
            >
              <WeekLabel week={s.week} />
              {!s.opened && <span className="sunday__new">{t('sun.new')}</span>}
            </button>
          ))}
        </div>
      )}
      <SessionView key={shown.week} session={shown} />
      {!locked && <p className="sunday__note">{t('sun.next')}</p>}
    </div>
  );
}

/** Fired when the Coaching tab has loaded, so the dot on the tab clears. */
export const COACHING_SEEN_EVENT = 'cs-coaching-seen';

function WeekLabel({ week }: { week: number }) {
  const t = useT();
  const { language } = useI18n();
  // The week ends seven days after it starts (Sunday 17:00 UK).
  const end = new Date((week + 7 * 86400) * 1000);
  const date = end.toLocaleDateString(language, { day: 'numeric', month: 'short', timeZone: 'Europe/London' });
  return <>{fill(t('sun.weekOf'), { date })}</>;
}

// One weekly coaching session.
function SessionView({ session, example = false }: { session: Session; example?: boolean }) {
  const t = useT();
  const body = session.body;
  const [watching, setWatching] = useState<{ match: string; round: number; seconds: number } | null>(null);
  const [useful, setUseful] = useState<boolean | null>(session.useful ?? null);
  const [usefulNote, setUsefulNote] = useState('');
  const [routineNote, setRoutineNote] = useState('');
  const [routineBusy, setRoutineBusy] = useState(false);

  // A share is "x in 10"; a point with no habit figure is counted a match;
  // any other habit figure is shown as it is.
  // Sunday faults, 23 Dec 2026: grenades left on death is money, so "$465", not "464.7".
  const share = (
    value: number | undefined,
    isShare: boolean | undefined,
    isHabit: boolean | undefined,
    id?: string,
  ) =>
    value === undefined
      ? '—'
      : isShare
        ? fill(t('sun.in20'), { n: Math.round(value * 20) })
        : !isHabit
          ? fill(t('sun.perMatch'), { n: Math.round(value * 10) / 10 })
          : id === 'unusedUtility'
            ? `$${Math.round(value)}`
            : String(Math.round(value * 10) / 10);
  const focusName = (id: string | undefined) =>
    id && FOCUS_KEYS.has(id) ? t(`sun.focus.${id}` as MessageKey) : t('sun.focus.other');
  const sideName = (side: string | undefined) => (side === 'CT' ? 'CT' : 'T');

  const answerUseful = (yes: boolean) => {
    if (example) {
      setUseful(yes);
      return;
    }
    bridge
      .invoke('profile/coaching', { useful: yes, week: session.week })
      .then(() => {
        setUseful(yes);
        setUsefulNote(t('sun.useful.thanks'));
      })
      .catch((reason: unknown) => setUsefulNote(reason instanceof Error ? reason.message : String(reason)));
  };

  // Saves the session's drills as a routine on the Warm-up page.
  const saveRoutine = () => {
    if (!body.plan || example) return;
    setRoutineBusy(true);
    setRoutineNote('');
    const plan = body.plan;
    bridge
      .invoke('warmup/read')
      .then((result) => {
        const name = fill(t('sun.plan.name'), { map: mapName(plan.map) }).slice(0, 40);
        const routine = warmupRoutineFromDrills(
          plan.drills.filter((d) => d !== 'dm'),
          plan.map,
          result.maps,
          name,
        );
        if (!routine) {
          setRoutineNote(t('coach.none'));
          return undefined;
        }
        let document: { routines?: unknown[]; runs?: unknown[] } = {};
        try {
          document = JSON.parse(result.document || '{}') as typeof document;
        } catch {
          document = {};
        }
        const next = {
          routines: [...(Array.isArray(document.routines) ? document.routines : []), routine],
          runs: Array.isArray(document.runs) ? document.runs : [],
        };
        return bridge.invoke('warmup/save', { document: JSON.stringify(next) }).then(() => {
          setRoutineNote(fill(t('coach.plan.made'), { name: routine.name }));
        });
      })
      .catch((reason: unknown) => setRoutineNote(reason instanceof Error ? reason.message : String(reason)))
      .finally(() => setRoutineBusy(false));
  };

  // --- Your week, with the one true good thing (first after a losing week).
  const w = body.yourWeek;
  const good = w.good;
  // Fourth read: a one-match week can have no good thing at all.
  const goodText = !good?.id
    ? ''
    : good.id === 'openings'
      ? fill(t('sun.week.good.openings'), { n: good.n ?? 0, m: good.m ?? 0, side: sideName(good.side) })
      : good.id === 'clutches'
        ? fill(t('sun.week.good.clutches'), { m: good.m ?? 0, n: good.n ?? 0 })
        : good.id === 'rating'
          ? t('sun.week.good.rating')
          : good.id === 'bestMatch'
            ? fill(t('sun.week.good.bestMatch'), { map: mapName(good.map ?? ''), rating: ((good.rating ?? 0) / 100).toFixed(2) })
            : fill(t('sun.week.good.mostKills'), { n: good.n ?? 0, map: mapName(good.map ?? '') });
  const weekLine = fill(t('sun.week.line'), {
    matches: w.matches,
    wins: w.wins,
    rating: (w.rating / 100).toFixed(2),
  });

  const last = body.last;
  const focus = body.focus;


  return (
    <div className={`sunday__session${example ? ' sunday__session--example' : ''}`}>
      {example && <p className="sunday__badge">{t('sun.example')}</p>}
      {body.kind === 'short' && (
        <p className="sunday__note">{fill(t(focus?.id ? 'sun.short' : 'sun.short.noFocus'), { n: w.matches })}</p>
      )}

      <Panel title={t('sun.week.title')}>
        <div className="sunday__lines">
          {w.lost && goodText && <p className="sunday__good">{goodText}</p>}
          <p>
            {weekLine}
            {w.usual !== undefined && <> {fill(t('sun.week.usual'), { usual: (w.usual / 100).toFixed(2) })}</>}
          </p>
          {!w.lost && goodText && <p className="sunday__good">{goodText}</p>}
        </div>
      </Panel>

      {last?.state === 'first' && (
        <Panel title={t('sun.last.title')}>
          <p className="row__meta row__meta--wrap">{t('sun.last.first')}</p>
        </Panel>
      )}
      {last && last.state !== 'first' && last.state !== 'none' && last.id && (
        <Panel title={t('sun.last.title')}>
          <div className="sunday__lines">
            <p>
              {fill(t(`sun.last.${last.state}` as MessageKey), {
                focus: focusName(last.id),
                before: share(last.before, last.share, last.habit, last.id),
                now: share(last.now, last.share, last.habit, last.id),
              })}
            </p>
            {last.met && !last.ended && last.state !== 'hit' && last.state !== 'within' && <p>{t('sun.last.met')}</p>}
            {last.ended && (
              <p>{t(last.ended === 'met' && last.endedInside ? 'sun.last.ended.metInside' : (`sun.last.ended.${last.ended}` as MessageKey))}</p>
            )}
          </div>
        </Panel>
      )}

      {body.key.length > 0 && (
        <Panel title={t('sun.key.title')}>
          <ul className="sunday__rounds">
            {body.key.map((k) => (
              <li key={`${k.match}-${k.r}`} className="sunday__round">
                <p className="sunday__roundHead">
                  {fill(t('sun.key.head'), { map: mapName(k.map), r: k.r, side: sideName(k.side) })}
                </p>
                <p className="row__meta row__meta--wrap">{whatHappened(t, k).join(' ')}</p>
                <p className="row__meta row__meta--wrap">
                  {k.us !== undefined && k.them !== undefined && k.buy && k.buyThem && BUYS.has(k.buy) && BUYS.has(k.buyThem) && (
                    <>
                      {fill(t('sun.key.facts'), {
                        us: k.us,
                        them: k.them,
                        buy: t(`sun.buy.${k.buy}` as MessageKey),
                        buyThem: t(`sun.buy.${k.buyThem}` as MessageKey),
                      })}{' '}
                    </>
                  )}
                  {k.place && <>{fill(t('sun.key.place'), { place: placeName(k.place) })} </>}
                  {k.weapon && (
                    <>
                      {fill(t('sun.key.died'), { weapon: k.weapon })}{' '}
                      {k.traded ? t('sun.key.traded') : k.us === 1 ? '' : t('sun.key.notTraded')}
                    </>
                  )}
                </p>
                <p className="sunday__try">
                  <span className="overline">{t('sun.key.try')}</span>
                  <span>{t(`sun.try.${k.try}` as MessageKey)}</span>
                </p>
                {!example && k.match && (
                  <button
                    type="button"
                    className="btn btn--secondary btn--small"
                    onClick={() =>
                      setWatching((now) =>
                        now?.match === k.match && now.round === k.r
                          ? null
                          : { match: k.match, round: k.r, seconds: Math.max(0, (k.t ?? 5) - 5) },
                      )
                    }
                  >
                    {watching?.match === k.match && watching.round === k.r ? t('sun.key.close') : t('sun.key.watch')}
                  </button>
                )}
                {watching?.match === k.match && watching.round === k.r && (
                  <div className="sunday__watch">
                    <Suspense fallback={null}>
                      <MatchDetail matchId={k.match} startAt={{ round: watching.round, seconds: watching.seconds }} />
                    </Suspense>
                  </div>
                )}
              </li>
            ))}
          </ul>
        </Panel>
      )}

      {body.proud && (
        <Panel title={t('sun.proud.title')}>
          <p className="sunday__good">
            {body.proud.kind === 'clutch'
              ? fill(t('sun.proud.clutch'), { map: mapName(body.proud.map), r: body.proud.r, n: body.proud.against ?? 0 })
              : fill(t('sun.proud.multi'), { map: mapName(body.proud.map), r: body.proud.r, n: body.proud.kills ?? 0 })}
          </p>
        </Panel>
      )}

      {body.habits && body.habits.length > 0 && (
        <Panel title={t('sun.habits.title')} subtitle={fill(t('sun.habits.about'), { maps: body.habits[0]?.maps ?? 15 })}>
          <HabitList habits={body.habits.filter((h) => h.good)} title={t('sun.habits.good')} />
          <HabitList habits={body.habits.filter((h) => !h.good)} title={t('sun.habits.bad')} />
        </Panel>
      )}

      {focus && (focus.none || focus.id) && (
        <Panel title={t('sun.focus.title')}>
          <div className="sunday__lines">
            {focus.none ? (
              <p>
                {focus.pointer
                  ? fill(t('sun.focus.pointer'), { focus: focusName(focus.pointer.id), side: sideName(focus.pointer.side) })
                  : t((body.habits ?? []).some((h) => h.good) ? 'sun.focus.none' : 'sun.focus.noneNoGood')}
              </p>
            ) : (
              <>
                <p className="sunday__focus">
                  {focusName(focus.id)}
                  {focus.side && <span className="row__meta"> · {sideName(focus.side)}</span>}
                </p>
                {focus.kept && (
                  <p className="row__meta">{t((focus.met ?? 0) >= 1 ? 'sun.focus.keptMet' : 'sun.focus.kept')}</p>
                )}
                {focus.inMatches !== undefined && focus.matches !== undefined && focus.inMatches > 0 && (
                  <p className="row__meta">{fill(t('sun.focus.why'), { m: focus.inMatches, n: focus.matches })}</p>
                )}
                <p>{fill(t('sun.focus.now'), { now: share(focus.value, focus.share, focus.habit, focus.id) })}</p>
                {focus.goal && <p>{goalText(t, focus.goal)}</p>}
              </>
            )}
          </div>
        </Panel>
      )}

      {body.plan && (
        <Panel title={t('sun.plan.title')}>
          <p className="row__meta">
            {fill(t(body.plan.mostPlayed ? 'sun.plan.aboutMost' : 'sun.plan.about'), { map: mapName(body.plan.map) })}
          </p>
          <ol className="sunday__drills">
            {body.plan.drills.map((d) => (
              <li key={d}>{t(`wu.type.${d.split(':')[0]}` as MessageKey)}</li>
            ))}
          </ol>
          {!example && (
            <button type="button" className="btn btn--secondary" disabled={routineBusy} onClick={saveRoutine}>
              {t('sun.plan.save')}
            </button>
          )}
          {routineNote && <p className="row__meta">{routineNote}</p>}
        </Panel>
      )}

      {body.readerOld && <p className="sunday__note">{t('sun.readerOld')}</p>}
      <p className="sunday__note">{t('sun.footer')}</p>

      <div className="sunday__useful">
        <span>{t('sun.useful')}</span>
        <button
          type="button"
          className={`btn btn--secondary btn--small${useful === true ? ' btn--on' : ''}`}
          aria-pressed={useful === true}
          onClick={() => answerUseful(true)}
        >
          {t('sun.useful.yes')}
        </button>
        <button
          type="button"
          className={`btn btn--secondary btn--small${useful === false ? ' btn--on' : ''}`}
          aria-pressed={useful === false}
          onClick={() => answerUseful(false)}
        >
          {t('sun.useful.no')}
        </button>
        {usefulNote && <span className="row__meta">{usefulNote}</span>}
      </div>
    </div>
  );
}

/** The goal lines that name what is counted (game-designer table 3). */
const GOAL_KEYS = new Set([
  'dryDuels', 'firstDuelWin', 'farDeaths', 'earlyAlone', 'early20', 'missedTrades', 'awpLost',
  'repeek', 'flashLed', 'teamFlash', 'unused', 'tradeKill',
]);

function goalText(t: (key: MessageKey) => string, goal: Goal): string {
  if (goal.habit && GOAL_KEYS.has(goal.habit)) {
    // dryDuels counts first duels WITHOUT a flash; the line says how many with one.
    const g = goal.habit === 'dryDuels' ? 20 - goal.g : goal.habit === 'unused' ? '$' + goal.g : goal.g;
    // Third read: never "no more than 1 times" or "0 times".
    if (goal.habit === 'teamFlash' && goal.g <= 1) return t(goal.g <= 0 ? 'sun.goal.teamFlash0' : 'sun.goal.teamFlash1');
    return fill(t(('sun.goal.' + goal.habit) as MessageKey), { g });
  }
  if (goal.kind === 'of20') return fill(t(goal.up ? 'sun.focus.goal.up' : 'sun.focus.goal.down'), { g: goal.g });
  if (goal.kind === 'figure') return fill(t(goal.up ? 'sun.focus.goal.figureUp' : 'sun.focus.goal.figureDown'), { g: goal.g });
  return goal.g <= 0 ? t('sun.focus.goal.perMatchZero') : fill(t('sun.focus.goal.perMatch'), { g: goal.g });
}

/**
 * "What happened" in a key round (game-designer): the time, then up to two
 * facts that are true for that moment. Death facts only for a round about the
 * player's own death.
 */
function whatHappened(t: (key: MessageKey) => string, k: KeyRound): string[] {
  const out: string[] = [];
  if (k.t !== undefined) out.push(fill(t('sun.key.time'), { t: Math.round(k.t) }));
  // A team flash round says how many it blinded and whether one was killed (second read).
  if (k.id === 'teamFlash' && k.mates !== undefined && k.mates > 0) {
    out.push(k.mates === 1 ? t('sun.key.mate1') : fill(t('sun.key.mates'), { n: k.mates }));
    if (k.died !== undefined && k.died > 0) out.push(t('sun.key.mateDied'));
  }
  // 23 Dec 2026: the other moments say what happened too.
  if (k.id === 'flashNoFollow' && k.enemies !== undefined && k.enemies > 0) {
    out.push(fill(t('sun.key.flashNoFollow'), { n: k.enemies }));
  }
  if (k.id === 'missedTrade') {
    out.push(k.matePlace ? fill(t('sun.key.missedAt'), { place: placeName(k.matePlace) }) : t('sun.key.missed'));
  }
  if (k.own === false) return out;
  // Third read: these rounds also say what went wrong.
  if (k.id === 'unusedUtility') out.push(t('sun.key.unused'));
  if (k.id === 'awpStay' && k.secs !== undefined) out.push(fill(t('sun.key.awpStay'), { t: k.secs }));
  if (k.id === 'awpNoPick') out.push(t('sun.key.awpNoPick'));
  const extra: string[] = [];
  if (k.first) extra.push(t('sun.key.first'));
  if (k.held === 'Knife' || k.held === 'knife') extra.push(t('sun.key.knife'));
  else if (k.held && /grenade|flash|smoke|molotov|incendiary|decoy/i.test(k.held)) extra.push(t('sun.key.nade'));
  if (k.mate !== undefined && k.mate > 1000) extra.push(t('sun.key.far'));
  if (k.id === 'openingDuels' && k.flashAgo !== undefined && k.flashAgo >= 4) {
    extra.push(fill(t('sun.key.ownFlash'), { s: Math.round(k.flashAgo) }));
  }
  return out.concat(extra.slice(0, 2));
}

// The list of habits with their numbers.
function HabitList({ habits, title }: { habits: Habit[]; title: string }) {
  const t = useT();
  const shown = habits.filter((h) => HABIT_KEYS.has(h.habit));
  if (shown.length === 0) return null;
  return (
    <div className="sunday__habits">
      <p className="overline">{title}</p>
      <ul>
        {shown.map((h) => (
          <li key={`${h.habit}-${h.side ?? ''}`}>
            {fill(t((!h.good && h.habit === 'tradeKill' ? 'sun.habit.tradeKillLow' : h.good && h.habit === 'early20' ? 'sun.habit.early20Good' : `sun.habit.${h.habit}`) as MessageKey), {
              m: h.m,
              n: h.n,
              v: h.habit === 'unused' ? `$${Math.round(h.v ?? h.m)}` : (Math.round((h.v ?? h.m) * 10) / 10).toString(),
            })}
            {h.side && <span className="row__meta"> · {h.side === 'CT' ? 'CT' : 'T'}</span>}
          </li>
        ))}
      </ul>
    </div>
  );
}
