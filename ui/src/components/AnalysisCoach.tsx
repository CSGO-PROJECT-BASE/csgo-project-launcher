import { Fragment, useEffect, useState } from 'react';

import { clock } from '../analysis';
import type { Coach, CoachKeyRound, CoachMoment, CoachPersonalPoint, CoachPoint } from '../analysis';
import { bridge } from '../bridge/bridge';
import type { MessageKey } from '../i18n/catalog';
import { useI18n, useT } from '../i18n/i18n';
import { warmupCoachRoutine, warmupRoutineFromDrills } from '../warmupCode';
import { MembersLock } from './MembersLock';

/**
 * The after-match coach (2 Nov 2026, rebuilt 18 Nov 2026): worked out by the
 * host (match_coach.cpp). It reads like a coach going through the map with
 * the player:
 *
 *   1. the verdict, how it compares with the player's own usual form, and
 *      the story of the map in a few lines;
 *   2. how they did on the focus they were given last match;
 *   3. this match's one focus: what went wrong, how many rounds it cost,
 *      where on the map it kept happening, the goal for next match, how to
 *      fix it, and the moments to watch;
 *   4. what to keep doing, and what else to work on;
 *   5. the best round and the round that hurt most;
 *   6. a short practice plan, and (30 Nov 2026) "Make this my warm-up
 *      routine": the things to work on turned into a routine of training
 *      modes on the map that was played, saved on the Warm-up page and
 *      ready to start (warmupCoachRoutine in warmupCode.ts).
 *
 * Answers stored by the first coach (no version) still show: they simply
 * have no story, focus goal or plan.
 */

type T = (key: MessageKey) => string;

const PERCENT = new Set([
  'openingWinPct',
  'tradedDeathPct',
  'tradeKillPct',
  'kast',
  'headshotPct',
  'counterStrafe',
  'sprayAccuracy',
  'clutchWinPct',
]);
const LOWER_IS_BETTER = new Set([
  'unusedUtility',
  'teamPerFlash',
  'crosshairDegrees',
  'reactionMs',
  'teamKill',
  'ecoBroken',
  'teamBlindDeaths',
  'bombLost',
  'missedTrades',
  'damageUnfinished',
]);

// How many decimal places each figure is shown with in a sentence.
const PLACES: Record<string, number> = {
  enemiesPerFlash: 1,
  teamPerFlash: 2,
  utilityAdr: 1,
  crosshairDegrees: 1,
  swing: 1,
  weakT: 2,
  weakCT: 2,
};

/** A figure with its unit, as the player reads it: "42%", "$650", "310 ms". */
function figure(id: string, value: number): string {
  const text = value.toFixed(PLACES[id] ?? 0);
  if (PERCENT.has(id)) return `${text}%`;
  if (id === 'unusedUtility') return `$${text}`;
  if (id === 'reactionMs') return `${text} ms`;
  if (id === 'crosshairDegrees') return `${text}°`;
  return text;
}

/** "BombsiteA" -> "Bombsite A", "CTSpawn" -> "CT Spawn" (same as match_coach.cpp place_name). */
export function placeName(place: string): string {
  let out = '';
  for (let i = 0; i < place.length; i++) {
    const c = place[i]!;
    if (c === '_') {
      if (out && !out.endsWith(' ')) out += ' ';
      continue;
    }
    const prev = place[i - 1] ?? '';
    const next = place[i + 1] ?? '';
    const upper = (x: string) => x >= 'A' && x <= 'Z';
    const lower = (x: string) => x >= 'a' && x <= 'z';
    const digit = (x: string) => x >= '0' && x <= '9';
    if (
      i > 0 &&
      out &&
      !out.endsWith(' ') &&
      ((upper(c) && (lower(prev) || digit(prev) || (upper(prev) && lower(next)))) ||
        (digit(c) && (upper(prev) || lower(prev))))
    ) {
      out += ' ';
    }
    out += c;
  }
  // The game writes some names with a small "of": "TopofMid" -> "Top of Mid".
  if (out === 'Snipers Nest') return "Sniper's Nest";
  return out.replace(/([a-z])of ([A-Z])/g, '$1 of $2');
}

function fill(text: string, values: Record<string, string>): string {
  let out = text;
  for (const [name, value] of Object.entries(values)) {
    out = out.split(`{${name}}`).join(value);
  }
  return out;
}

function sentence(text: string, point: CoachPoint): string {
  return fill(text, {
    value: point.value.toFixed(PLACES[point.id] ?? 0),
    count: String(point.count ?? 0),
    total: String(point.total ?? 0),
    other: ((point.count ?? 0) / 100).toFixed(2),
    place: placeName(point.where?.place ?? ''),
    side: point.side ?? '',
  });
}

/** The goal line for a point, or '' when it has none. */
function goal(t: T, point: CoachPoint): string {
  if (typeof point.target !== 'number') return '';
  const lower = LOWER_IS_BETTER.has(point.id);
  if (lower && point.target === 0) return t('coach.goal.zero');
  return fill(t(lower ? 'coach.goal.down' : 'coach.goal.up'), { target: figure(point.id, point.target) });
}

/** Green from 7 in 10, red at 2 in 10 or under, blue between (the launcher's colour rule). */
function tone(better: number): 'good' | 'mid' | 'bad' {
  return better >= 7 ? 'good' : better <= 2 ? 'bad' : 'mid';
}

function BetterBar({ better }: { better: number }) {
  const t = useT();
  if (better < 0) return null;
  return (
    <span className={`acoach-bar acoach-bar--${tone(better)}`} title={fill(t('coach.betterShort'), { n: String(better) })}>
      <span className="acoach-bar__track" aria-hidden="true">
        {Array.from({ length: 10 }, (_, i) => (
          <span key={i} className={i < better ? 'acoach-bar__cell acoach-bar__cell--on' : 'acoach-bar__cell'} style={{ animationDelay: `${i * 35}ms` }} />
        ))}
      </span>
      <span className="acoach-bar__label">{fill(t('coach.betterShort'), { n: String(better) })}</span>
    </span>
  );
}

function Moments({
  moments,
  hasReplay,
  onWatch,
}: {
  moments: CoachMoment[];
  hasReplay: boolean;
  onWatch: (round: number, seconds: number) => void;
}) {
  const t = useT();
  if (moments.length === 0) return null;
  return (
    <span className="acoach__moments">
      {moments.map((moment, index) => (
        <span key={index} className="acoach__moment">
          <span className="areview__when">
            {t('an.rounds.round').replace('{n}', String(moment.round))} · {clock(moment.t)}
          </span>
          {hasReplay && (
            <button type="button" className="awatch" onClick={() => onWatch(moment.round, Math.max(0, moment.t - 6))}>
              {t('an.watch')}
            </button>
          )}
        </span>
      ))}
    </span>
  );
}

/** The facts under a point: rounds it cost, where it happened, the usual. */
function Facts({ point, showLost = true }: { point: CoachPoint; showLost?: boolean }) {
  const t = useT();
  const lines: string[] = [];
  if (showLost && typeof point.lostRounds === 'number' && (point.rounds ?? 0) >= 2 && point.lostRounds > 0) {
    lines.push(fill(t('coach.lost'), { lost: String(point.lostRounds), rounds: String(point.rounds) }));
  }
  if (point.where && point.where.place && point.id !== 'deathSpot') {
    lines.push(
      fill(t('coach.where'), {
        place: placeName(point.where.place),
        count: String(point.where.count),
        of: String(point.where.of),
      }),
    );
  }
  if (lines.length === 0) return null;
  return (
    <span className="acoach__facts">
      {lines.map((line) => (
        <span key={line}>{line}</span>
      ))}
    </span>
  );
}

// The small labels at the top of the coach.
function Chips({ coach }: { coach: Coach }) {
  const t = useT();
  const chips: Array<{ text: string; kind: 'good' | 'bad' | 'plain' }> = [];
  const best = coach.story?.find((line) => line.id === 'bestInMaps');
  if (best) {
    chips.push({ text: fill(t('coach.chip.best'), { n: String(best.count) }), kind: 'good' });
  } else if ((coach.formMaps ?? 0) > 0 && typeof coach.usualRating === 'number' && typeof coach.rating === 'number') {
    const gap = coach.rating - coach.usualRating;
    if (Math.abs(gap) >= 0.05) {
      chips.push({
        text: fill(t(gap > 0 ? 'coach.chip.up' : 'coach.chip.down'), { n: Math.abs(gap).toFixed(2) }),
        kind: gap > 0 ? 'good' : 'bad',
      });
    }
  }
  if (coach.teamPlace && coach.teamSize && coach.teamSize >= 2) {
    chips.push(
      coach.teamPlace === 1
        ? { text: t('coach.chip.top'), kind: 'good' }
        : { text: fill(t('coach.chip.place'), { n: String(coach.teamPlace), total: String(coach.teamSize) }), kind: 'plain' },
    );
  }
  if (chips.length === 0) return null;
  return (
    <span className="acoach__chips">
      {chips.map((chip) => (
        <span key={chip.text} className={`acoach-chip acoach-chip--${chip.kind}`}>
          {chip.text}
        </span>
      ))}
    </span>
  );
}

function KeyRoundCard({
  kind,
  round,
  hasReplay,
  onWatch,
}: {
  kind: 'best' | 'worst';
  round: CoachKeyRound;
  hasReplay: boolean;
  onWatch: (round: number, seconds: number) => void;
}) {
  const t = useT();
  const line =
    kind === 'best'
      ? fill(t('coach.rounds.line'), { n: String(round.round), kills: String(round.kills), damage: String(round.damage) })
      : t('coach.rounds.round').replace('{n}', String(round.round));
  const why =
    kind === 'worst' && round.why
      ? t(`coach.why.${round.why}` as MessageKey).replace('{equip}', round.equip.toLocaleString())
      : '';
  return (
    <div className={`acoach-round acoach-round--${kind}`}>
      <p className="overline">{t(kind === 'best' ? 'coach.rounds.best' : 'coach.rounds.worst')}</p>
      <p className="acoach-round__line">{line}</p>
      {why && <p className="acoach-round__why">{why}</p>}
      {hasReplay && (
        <button type="button" className="awatch" onClick={() => onWatch(round.round, Math.max(0, round.t - 6))}>
          {t('an.watch')}
        </button>
      )}
    </div>
  );
}

export function CoachView({
  coach,
  hasReplay,
  locked = false,
  map = '',
  onWatch,
}: {
  coach: Coach | undefined;
  hasReplay: boolean;
  /** The map that was played ("de_mirage"), for the coach's warm-up routine. */
  map?: string;
  /**
   * 22 Dec 2026: the personal coach is for Supporters and above (staff too).
   * Everyone else sees the verdict and a short note that it is a Supporter
   * feature: no advice, and not the old coach either (it told entries to sit
   * back). Comes from profile/perks limits.coach.
   */
  locked?: boolean;
  onWatch: (round: number, seconds: number) => void;
}) {
  const t = useT();
  const { language } = useI18n();
  const english = language === 'en';
  const [routineNote, setRoutineNote] = useState('');
  const [routineBusy, setRoutineBusy] = useState(false);
  const [more, setMore] = useState(false);
  if (locked) {
    // The host decided this player holds no membership: no advice is sent.
    return <MembersLock title={t('coach.supporter.title')} text={t('coach.supporter.text')} />;
  }
  if (!coach || !coach.ok) {
    return <p className="row__meta row__meta--wrap">{t('coach.none')}</p>;
  }
  const verdict = coach.verdict ?? 'average';
  const better =
    typeof coach.ratingBetter === 'number' && coach.ratingBetter >= 0
      ? (coach.against ? t('coach.betterRank').replace('{tier}', coach.against) : t('coach.betterAll')).replace(
          '{n}',
          String(coach.ratingBetter),
        )
      : '';
  const work = coach.work ?? [];
  const good = coach.good ?? [];
  // The first coach had no focus: the first thing to work on that is not a team kill.
  const focusId = coach.focus || work.find((point) => point.id !== 'teamKill')?.id || work[0]?.id || '';
  const focus = work.find((point) => point.id === focusId);
  const others = work.filter((point) => point !== focus);
  const story = (coach.story ?? []).map((line) =>
    fill(t(`coach.story.${line.id}` as MessageKey), {
      value: String(Math.round(line.value)),
      other: line.id.startsWith('form') ? line.other.toFixed(2) : String(Math.round(line.other)),
      count: String(line.count),
      total: String(line.total),
    }),
  );
  const drills = coach.drills ?? [];
  const practice = drills.filter((drill) => drill.minutes > 0);
  const inMatch = drills.filter((drill) => drill.minutes <= 0);
  const minutes = practice.reduce((sum, drill) => sum + drill.minutes, 0);
  const follow = coach.followUp;
  const personal = (coach.version ?? 0) >= 3 && (coach.roles?.length ?? 0) > 0;
  const points = coach.points ?? [];

  // The coach's routine: saved with the player's own routines on the Warm-up
  // page, and started straight away when asked.
  const makeRoutine = (startNow: boolean) => {
    if (routineBusy) return;
    setRoutineBusy(true);
    setRoutineNote('');
    const bare = map.replace(/^[a-z]{2}_/, '').replace(/_/g, ' ');
    const title = bare ? bare.charAt(0).toUpperCase() + bare.slice(1) : '';
    bridge
      .invoke('warmup/read')
      .then((result) => {
        const name = fill(t('coach.plan.routineName'), { map: title || t('wu.newName') }).slice(0, 40);
        const routine = personal
          ? warmupRoutineFromDrills(
              points.filter((point) => point.drill).map((point) => point.drill as string),
              map,
              result.maps,
              name,
            )
          : warmupCoachRoutine(
              focusId,
              work.map((point) => point.id),
              map,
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
          if (startNow) {
            return bridge.invoke('warmup/start', { routine }).then((started) => setRoutineNote(started.message));
          }
          return undefined;
        });
      })
      .catch((reason: unknown) => setRoutineNote(reason instanceof Error ? reason.message : String(reason)))
      .finally(() => setRoutineBusy(false));
  };

  return (
    <div className="acoach">
      <section className={`acoach__hero acoach__hero--${verdict}`}>
        <div className="acoach__heroTop">
          <div>
            <p className="acoach__verdict">{t(`coach.v.${verdict}` as MessageKey)}</p>
            <p className="row__meta">
              {t('coach.rating').replace('{rating}', (coach.rating ?? 0).toFixed(2))}
              {better ? ` · ${better}` : ''}
            </p>
          </div>
          <Chips coach={coach} />
        </div>
        {coach.version && coach.version >= 2 && !locked && (!personal || more) && (
          <div className="acoach__speech">
            <p>{t(`coach.intro.${verdict}` as MessageKey)}</p>
            {story.map((line) => (
              <p key={line}>{line}</p>
            ))}
          </div>
        )}
      </section>

      {locked && <MembersLock title={t('coach.supporter.title')} text={t('coach.supporter.text')} />}

      {!locked && personal && (
        <>
          <RoleLines coach={coach} english={english} />
          <RoleCheck coach={coach} english={english} />
          {follow && (
            <section className={`acoach__follow acoach__follow--${follow.state}`}>
              <p className="overline">{t('coach.follow.title')}</p>
              <p className="acoach__followWhat">{t(`coach.s.${follow.id}` as MessageKey)}</p>
              {follow.share && (
                <p className="acoach__followNumbers">
                  {fill(t('coach.follow.line'), {
                    before: fill(t('coach.inTen'), { n: String(Math.round(follow.before * 10)) }),
                    now: fill(t('coach.inTen'), { n: String(Math.round(follow.now * 10)) }),
                  })}
                </p>
              )}
              <p className="acoach__followSay">{t(`coach.follow.${follow.state}` as MessageKey)}</p>
            </section>
          )}
          <p className="overline">{t('coach.points.title')}</p>
          {points.length === 0 ? (
            <section className="acoach__focus acoach__focus--clear">
              {/* Too short, a clean map, or no clear mistake (coach check, changes 9 and 11). */}
              <p className="acoach__focusText">
                {coach.note ? t(`coach.note.${coach.note}` as MessageKey) : t('coach.nothing')}
              </p>
            </section>
          ) : (
            // Up to five (22 Dec 2026): the top one in full, the
            // rest as one line each that opens when clicked. On a rough day
            // a good round first, then "pick just this" before the one fix.
            points.map((point, index) => {
              const firstFix = point.kind !== 'praise' && points.findIndex((p) => p.kind !== 'praise') === index;
              // The lead-in once, not on every point (change 13): only when the role changes.
              const prev = index > 0 ? points[index - 1] : null;
              const showLead = !prev || prev.role !== point.role || prev.side !== point.side;
              return (
                <Fragment key={`${point.id}-${point.side}`}>
                  {coach.note === 'rough' && firstFix && (
                    <p className="acoach__roughNote">{t('coach.note.rough')}</p>
                  )}
                  <PersonalPoint
                    point={point}
                    english={english}
                    hasReplay={hasReplay}
                    onWatch={onWatch}
                    folded={index > 0 && !(coach.note === 'rough' && firstFix)}
                    showLead={showLead}
                  />
                </Fragment>
              );
            })
          )}
          {points.some((point) => point.drill) && (
            <section className="acoach__plan acoach__routine">
              <p className="overline">{t('coach.plan.routine')}</p>
              <p className="row__meta row__meta--wrap">{t('coach.plan.routineAbout')}</p>
              <div className="acoach__routineButtons">
                <button type="button" className="btn btn--secondary" disabled={routineBusy} onClick={() => makeRoutine(false)}>
                  {t('coach.plan.routine')}
                </button>
                <button type="button" className="btn btn--primary" disabled={routineBusy} onClick={() => makeRoutine(true)}>
                  {t('coach.plan.startNow')}
                </button>
              </div>
              {routineNote && <p className="row__meta row__meta--wrap">{routineNote}</p>}
            </section>
          )}
          <button type="button" className="btn btn--secondary acoach__more" onClick={() => setMore((open) => !open)}>
            {t('coach.more')}
          </button>
          {more && (coach.bestRound || coach.worstRound) && (
            <section className="acoach__rounds">
              <p className="overline">{t('coach.rounds.title')}</p>
              <div className="acoach__roundsRow">
                {coach.bestRound && <KeyRoundCard kind="best" round={coach.bestRound} hasReplay={hasReplay} onWatch={onWatch} />}
                {coach.worstRound && <KeyRoundCard kind="worst" round={coach.worstRound} hasReplay={hasReplay} onWatch={onWatch} />}
              </div>
            </section>
          )}
        </>
      )}

      {follow && !locked && !personal && (
        <section className={`acoach__follow acoach__follow--${follow.state}`}>
          <p className="overline">{t('coach.follow.title')}</p>
          <p className="acoach__followWhat">{t(`coach.s.${follow.id}` as MessageKey)}</p>
          <p className="acoach__followNumbers">
            {fill(t('coach.follow.line'), { before: figure(follow.id, follow.before), now: figure(follow.id, follow.now) })}
            {typeof follow.target === 'number' &&
              ` · ${goal(t, { id: follow.id, value: follow.now, better: -1, moments: [], target: follow.target })}`}
          </p>
          <p className="acoach__followSay">{t(`coach.follow.${follow.state}` as MessageKey)}</p>
        </section>
      )}

      {locked || personal ? null : focus ? (
        <section className="acoach__focus">
          <p className="overline acoach__focusLabel">{t('coach.focus.title')}</p>
          <p className="acoach__focusText">{sentence(t(`coach.w.${focus.id}` as MessageKey), focus)}</p>
          <Facts point={focus} />
          <div className="acoach__focusRow">
            {goal(t, focus) && <span className="acoach-goal">{goal(t, focus)}</span>}
            {typeof focus.usual === 'number' && (
              <span className="acoach-usual">{fill(t('coach.usual'), { usual: figure(focus.id, focus.usual) })}</span>
            )}
            <BetterBar better={focus.better} />
          </div>
          <p className="acoach__tip">
            <span className="overline">{t('coach.how')}</span> {t(`coach.tip.${focus.id}` as MessageKey)}
          </p>
          <Moments moments={focus.moments} hasReplay={hasReplay} onWatch={onWatch} />
        </section>
      ) : (
        <section className="acoach__focus acoach__focus--clear">
          <p className="acoach__focusText">{t('coach.noWork')}</p>
        </section>
      )}

      {!locked && !personal && (
      <div className="areview__columns">
        <div className="areview__column acoach__list">
          <p className="overline">{t('coach.keep')}</p>
          {good.length === 0 && <p className="row__meta">{t('coach.noGood')}</p>}
          {good.map((point) => (
            <div key={point.id} className="acoach__item areview__item--good">
              <span className="acoach__text">{sentence(t(`coach.g.${point.id}` as MessageKey), point)}</span>
              <span className="acoach__itemRow">
                <BetterBar better={point.better} />
                {typeof point.usual === 'number' && (
                  <span className="acoach-usual">{fill(t('coach.usual'), { usual: figure(point.id, point.usual) })}</span>
                )}
              </span>
              <Facts point={point} showLost={false} />
              <Moments moments={point.moments} hasReplay={hasReplay} onWatch={onWatch} />
            </div>
          ))}
        </div>
        <div className="areview__column acoach__list">
          <p className="overline">{t('coach.alsoWork')}</p>
          {others.length === 0 && <p className="row__meta">{t('coach.noWork')}</p>}
          {others.map((point) => (
            <div key={point.id} className={`acoach__item areview__item--bad${point.id === 'teamKill' ? ' acoach__item--urgent' : ''}`}>
              <span className="acoach__text">{sentence(t(`coach.w.${point.id}` as MessageKey), point)}</span>
              <Facts point={point} />
              <span className="acoach__itemRow">
                {goal(t, point) && <span className="acoach-goal acoach-goal--small">{goal(t, point)}</span>}
                <BetterBar better={point.better} />
              </span>
              <span className="acoach__tip">
                <span className="overline">{t('coach.how')}</span> {t(`coach.tip.${point.id}` as MessageKey)}
              </span>
              <Moments moments={point.moments} hasReplay={hasReplay} onWatch={onWatch} />
            </div>
          ))}
        </div>
      </div>
      )}

      {!locked && !personal && (coach.bestRound || coach.worstRound) && (
        <section className="acoach__rounds">
          <p className="overline">{t('coach.rounds.title')}</p>
          <div className="acoach__roundsRow">
            {coach.bestRound && <KeyRoundCard kind="best" round={coach.bestRound} hasReplay={hasReplay} onWatch={onWatch} />}
            {coach.worstRound && <KeyRoundCard kind="worst" round={coach.worstRound} hasReplay={hasReplay} onWatch={onWatch} />}
          </div>
        </section>
      )}

      {!locked && !personal && drills.length > 0 && (
        <section className="acoach__plan">
          <p className="overline">{t('coach.plan.title')}</p>
          {practice.length > 0 && (
            <>
              <p className="row__meta">{fill(t('coach.plan.total'), { n: String(minutes) })}</p>
              <ol className="acoach__drills">
                {practice.map((drill) => (
                  <li key={drill.id} className="acoach__drill">
                    <span className="acoach__drillTime">{fill(t('coach.plan.minutes'), { n: String(drill.minutes) })}</span>
                    <span>{t(`coach.drill.${drill.id}` as MessageKey)}</span>
                  </li>
                ))}
              </ol>
            </>
          )}
          {inMatch.length > 0 && (
            <>
              <p className="acoach__planSub">{t('coach.plan.inMatch')}</p>
              <ul className="acoach__drills">
                {inMatch.map((drill) => (
                  <li key={drill.id} className="acoach__drill acoach__drill--match">
                    <span>{t(`coach.drill.${drill.id}` as MessageKey)}</span>
                  </li>
                ))}
              </ul>
            </>
          )}
        </section>
      )}

      {!locked && !personal && work.length > 0 && (
        <section className="acoach__plan acoach__routine">
          <p className="overline">{t('coach.plan.routine')}</p>
          <p className="row__meta row__meta--wrap">{t('coach.plan.routineAbout')}</p>
          <div className="acoach__routineButtons">
            <button type="button" className="btn btn--secondary" disabled={routineBusy} onClick={() => makeRoutine(false)}>
              {t('coach.plan.routine')}
            </button>
            <button type="button" className="btn btn--primary" disabled={routineBusy} onClick={() => makeRoutine(true)}>
              {t('coach.plan.startNow')}
            </button>
          </div>
          {routineNote && <p className="row__meta row__meta--wrap">{routineNote}</p>}
        </section>
      )}

      {hasReplay && !locked && <p className="row__meta row__meta--wrap">{t('coach.hint')}</p>}
    </div>
  );
}

// ---------------------------------------------------------------------------
// 22 Dec 2026, the personal coach (coach version 3, Supporter and above).
//
// Up to five points (the owner, 22 Dec 2026; the first in full, the rest open on a click) made for the player's role and habits: each names a
// real round, says one thing to do and links a warm-up drill. The role
// lines always show what the coach thinks they play next to a role they
// picked. The verdict, story and key rounds fold away under "More from this
// map". Rating is never judged by role.
// ---------------------------------------------------------------------------

/** A role's name as the screen says it; lower case mid-sentence in English. */
function roleName(t: T, role: string, english: boolean, midSentence = false): string {
  const name = t(`st.role.${role}` as MessageKey);
  const second = name.charAt(1);
  if (!midSentence || !english || !second || second !== second.toLowerCase()) return name;
  return name.charAt(0).toLowerCase() + name.slice(1);
}

// What the coach thinks your role is, next to what you picked.
function RoleLines({ coach, english }: { coach: Coach; english: boolean }) {
  const t = useT();
  const lines = coach.roles ?? [];
  if (lines.length === 0) return null;
  return (
    <div className="acoach__roles">
      {lines.map((line) => {
        const name = (role: string) => roleName(t, role, english, true);
        const sideLabel = fill(t('coach.point.side'), { side: line.side });
        let text: string;
        if (line.set) {
          // Their pick, and always what the coach sees next to it.
          text = fill(t('coach.role.picked'), { role: roleName(t, line.set, english) });
          if (line.seen) {
            text += ' ' + fill(t(line.maps >= 5 ? 'coach.role.seen' : 'coach.role.seenMap'), {
              n: String(line.maps),
              seen: name(line.seen),
            });
          }
        } else if (line.kind === 'flex' && line.other) {
          text = fill(t('coach.role.flex'), { role: name(line.role), other: name(line.other) });
        } else if (line.kind === 'main') {
          text = fill(t('coach.role.main'), { n: String(line.maps), role: name(line.role) });
        } else if (line.kind === 'leaning') {
          text = fill(t('coach.role.leaning'), { role: name(line.role) });
        } else if (line.role === 'allround') {
          text = t('coach.role.allround');
        } else {
          text = fill(t('coach.role.map'), { role: name(line.role) });
        }
        if (line.usual && line.usual !== line.role && !line.set) {
          text += ' ' + fill(t('coach.role.usual'), { role: name(line.role), usual: name(line.usual) });
        }
        return (
          <p key={line.side} className="acoach__role">
            <span className="acoach__roleSide">{sideLabel}</span> {text}
          </p>
        );
      })}
      {coach.igl && <p className="acoach__role">{t('coach.role.igl')}</p>}
    </div>
  );
}

function PersonalPoint({
  point,
  english,
  hasReplay,
  onWatch,
  folded = false,
  showLead = true,
}: {
  point: CoachPersonalPoint;
  english: boolean;
  hasReplay: boolean;
  onWatch: (round: number, seconds: number) => void;
  /** Points after the first show one line until clicked. */
  folded?: boolean;
  /** "As your team's entry fragger" once, not on every point (coach check, change 13). */
  showLead?: boolean;
}) {
  const t = useT();
  const [open, setOpen] = useState(!folded);
  const where = point.place ? fill(t('coach.at'), { place: placeName(point.place) }) : '';
  // Numbers for the lines: {m} of your {n} {side} deaths, {mates}, {kills} ... (coach check).
  const values: Record<string, string> = { round: String(point.moment.round), where, side: point.side };
  for (const [key, value] of Object.entries(point.vals ?? {})) values[key] = String(value);
  const moment = fill(t(`coach.moment.${point.what}` as MessageKey), values);
  const lead =
    showLead && point.kind !== 'teamKill' && point.kind !== 'aim' && point.role && point.role !== 'allround'
      ? fill(t('coach.point.as'), { role: roleName(t, point.role, english, true) })
      : '';
  let praise = '';
  if (point.kind === 'praise' && point.group !== 'round' && point.group !== 'good') {
    const thing = t(`coach.thing.${point.id}` as MessageKey);
    const maps = String(point.vals?.maps ?? 5);
    if (point.group === 'own') {
      praise =
        typeof point.now === 'number'
          ? fill(t('coach.praise.up'), { thing, now: String(point.now), maps }) +
            (typeof point.before === 'number' ? ' ' + fill(t('coach.praise.upBefore'), { before: String(point.before) }) : '')
          : fill(t('coach.praise.upPlain'), { thing, maps });
    } else {
      praise = fill(t(point.group === 'lobby' ? 'coach.praise.lobby' : 'coach.praise.strong'), { thing });
    }
  }
  // Proof on every point (change 12): "That was 3 of your 7 first duels."
  const proof = (point.proof ?? []).map((key) => fill(t(`coach.proof.${key}` as MessageKey), values));
  if (proof.length === 0 && (point.kind === 'fix' || point.kind === 'teamKill') && point.count > 1) {
    proof.push(fill(t('coach.often'), { count: String(point.count) }));
  }
  const habit =
    point.kind === 'fix' && point.habit && typeof point.habitMaps === 'number'
      ? fill(t('coach.habit'), { n: String(point.habitMaps), of: String(point.habitOf ?? point.habitMaps) })
      : '';
  const drillType = point.drill ? point.drill.split(':')[0] : '';
  if (!open) {
    return (
      <button
        type="button"
        className={`acoach__pointShort acoach__pointShort--${point.kind}`}
        aria-expanded={false}
        onClick={() => setOpen(true)}
      >
        {praise || moment}
      </button>
    );
  }
  // The same point as last map: say how it went in one line, not the tip again.
  if (point.still) {
    return (
      <section className={`acoach__point acoach__point--${point.kind} acoach__point--still`}>
        <p className="acoach__pointText">{moment}</p>
        <p className="row__meta">{[...proof, t('coach.still')].join(' ')}</p>
        <Moments moments={point.moments} hasReplay={hasReplay} onWatch={onWatch} />
      </section>
    );
  }
  return (
    <section
      className={`acoach__point acoach__point--${point.kind}${point.kind === 'teamKill' ? ' acoach__item--urgent' : ''}`}
    >
      {lead && <p className="overline acoach__pointLead">{lead}</p>}
      {praise && <p className="acoach__pointPraise">{praise}</p>}
      <p className="acoach__pointText">{moment}</p>
      {(proof.length > 0 || habit) && <p className="row__meta">{[...proof, habit].filter(Boolean).join(' ')}</p>}
      <p className="acoach__tip">{t(`coach.tip.${point.tip}` as MessageKey)}</p>
      <div className="acoach__pointRow">
        {drillType && (
          <span className="acoach-goal acoach-goal--small">
            {fill(t('coach.drill'), { drill: t(`wu.type.${drillType}` as MessageKey) })}
          </span>
        )}
      </div>
      <Moments moments={point.moments} hasReplay={hasReplay} onWatch={onWatch} />
    </section>
  );
}

// Lets the player say which role they play.
function RoleCheck({ coach, english }: { coach: Coach; english: boolean }) {
  const t = useT();
  const [state, setState] = useState<'ask' | 'busy' | 'saved' | 'kept' | 'failed'>('ask');
  const check = coach.roleCheck;
  if (!check || state === 'kept') return null;
  const set = roleName(t, check.set, english, true);
  const seen = roleName(t, check.seen, english, true);
  const use = () => {
    setState('busy');
    // Only the side that was asked about changes; the other keeps what was set.
    const line = (side: 'T' | 'CT') => coach.roles?.find((r) => r.side === side)?.set ?? '';
    bridge
      .invoke('profile/coach-role-set', {
        t: check.side === 'T' ? check.seen : line('T'),
        ct: check.side === 'CT' ? check.seen : line('CT'),
        igl: coach.igl === true,
      })
      .then(() => setState('saved'))
      .catch(() => setState('failed'));
  };
  return (
    <section className="acoach__check">
      <p>{fill(t('coach.check.ask'), { set, seen, n: String(check.maps) })}</p>
      {state === 'saved' ? (
        <p className="row__meta">{t('st.myrole.saved')}</p>
      ) : (
        <div className="acoach__routineButtons">
          <button type="button" className="btn btn--secondary" disabled={state === 'busy'} onClick={use}>
            {fill(t('coach.check.yes'), { seen })}
          </button>
          <button type="button" className="btn btn--secondary" disabled={state === 'busy'} onClick={() => setState('kept')}>
            {fill(t('coach.check.keep'), { set })}
          </button>
        </div>
      )}
      {state === 'failed' && <p className="row__meta">{t('st.myrole.failed')}</p>}
    </section>
  );
}

// ---------------------------------------------------------------------------
// 22 Dec 2026: the coach is no longer in the public map answer. The match
// window asks the host for the signed-in player's own coach (profile/coach,
// POST /v1/stats/coach), and the host decides from its own records whether
// they may see it. Another player's coach is never shown.
// ---------------------------------------------------------------------------

type OwnCoachAnswer =
  | { access: 'loading' }
  | { access: 'open'; coach: Coach | null }
  | { access: 'locked' }
  | { access: 'unknown' };

export function OwnCoachView({
  matchId,
  mine,
  hasReplay,
  map,
  onWatch,
}: {
  matchId: string;
  /** The player picked in the match window is the signed-in player. */
  mine: boolean;
  hasReplay: boolean;
  map: string;
  onWatch: (round: number, seconds: number) => void;
}) {
  const t = useT();
  const [answer, setAnswer] = useState<OwnCoachAnswer>({ access: 'loading' });
  const [attempt, setAttempt] = useState(0);
  useEffect(() => {
    if (!mine) return undefined;
    let cancelled = false;
    setAnswer({ access: 'loading' });
    bridge
      .invoke('profile/coach', { matchId })
      .then((result) => {
        if (cancelled) return;
        if (result.access === 'open') setAnswer({ access: 'open', coach: (result.coach as Coach | null) ?? null });
        else if (result.access === 'locked') setAnswer({ access: 'locked' });
        else setAnswer({ access: 'unknown' });
      })
      .catch(() => {
        if (!cancelled) setAnswer({ access: 'unknown' });
      });
    return () => {
      cancelled = true;
    };
  }, [matchId, mine, attempt]);

  if (!mine) {
    return <p className="row__meta row__meta--wrap">{t('coach.notYours')}</p>;
  }
  if (answer.access === 'loading') {
    return <p className="row__meta">{t('coach.loading')}</p>;
  }
  if (answer.access === 'unknown') {
    // Not "you have not paid": the host could not check, so try again.
    return (
      <div className="acoach__check">
        <p>{t('coach.unknown')}</p>
        <div className="acoach__routineButtons">
          <button type="button" className="btn btn--secondary" onClick={() => setAttempt((n) => n + 1)}>
            {t('common.retry')}
          </button>
        </div>
      </div>
    );
  }
  return (
    <CoachView
      coach={answer.access === 'open' ? answer.coach ?? undefined : undefined}
      hasReplay={hasReplay}
      locked={answer.access === 'locked'}
      map={map}
      onWatch={onWatch}
    />
  );
}
