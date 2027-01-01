// The analysis under a match, with its tabs.

import { useCallback, useEffect, useMemo, useRef, useState } from 'react';

import { bridge } from '../bridge/bridge';
import {
  AIM_METRICS,
  DUEL_METRICS,
  OVERALL_METRICS,
  PLAIN_FIGURES,
  UTILITY_METRICS,
  beats,
  clock,
  communityAverages,
  formatMetric,
  grade,
  gradeClass,
  gradePair,
  standing,
} from '../analysis';
import type {
  AnalysisPlayer,
  AnalysisRound,
  Coach,
  Deciles,
  MatchAnalysisBody,
  MatchAnalysisResult,
  MetricDef,
  Metrics,
  Perks,
  ReplayResult,
} from '../analysis';
import { GrenadesView } from './AnalysisGrenades';
import { HeatmapView } from './AnalysisHeatmap';
import { ReplayView } from './AnalysisReplay';
import { ReviewView } from './AnalysisReview';
import { OwnCoachView } from './AnalysisCoach';
import { MembersLock } from './MembersLock';
import { replayLocked } from '../membership';
import { EntriesTradesMatch } from './EntriesTrades';
import { Select } from './Select';
import type { MessageKey } from '../i18n/catalog';
import { useT } from '../i18n/i18n';
import { GradeKey } from './StatsCharts';
import './MatchAnalysis.css';

/**
 * The analysis of one played map, under its scoreboard (4 Oct 2026).
 *
 * The figures come from the match recording: a reader on the game server box
 * goes through every finished recording and sends what it found to the host,
 * usually within ten minutes of the final round. Until then this says the
 * analysis is on its way; for a map that was never recorded it says nothing
 * at all, so an old match looks exactly as it did before.
 *
 * Nine views. Everyone's headline figures; one player's aim, utility and
 * duels next to the community average (or next to another player); the map
 * round by round; a heat map of where the kills happened; every grenade the
 * player threw; the 2D replay; and the moments worth watching again.
 */

type Tab = 'coach' | 'overview' | 'aim' | 'utility' | 'duels' | 'rounds' | 'heat' | 'grenades' | 'replay' | 'review';
const TABS: Array<{ id: Tab; label: MessageKey }> = [
  { id: 'coach', label: 'coach.tab' },
  { id: 'overview', label: 'an.tab.overview' },
  { id: 'aim', label: 'an.tab.aim' },
  { id: 'utility', label: 'an.tab.utility' },
  { id: 'duels', label: 'an.tab.duels' },
  { id: 'rounds', label: 'an.tab.rounds' },
  { id: 'heat', label: 'an.tab.heat' },
  { id: 'grenades', label: 'an.tab.grenades' },
  { id: 'replay', label: 'an.tab.replay' },
  { id: 'review', label: 'an.tab.review' },
];

const fillHours = (text: string, hours: number) => text.replace('{hours}', String(hours));
const whole = (value: number | undefined) => (value === undefined ? '—' : String(Math.round(value)));

export function MatchAnalysis({
  matchId,
  names,
  you,
  endedAt,
  startAt,
}: {
  matchId: string;
  /** Launcher names by Steam id, from the scoreboard above. */
  names: Record<string, string>;
  /** The viewer's Steam id when they played this map. */
  you: string | null;
  /** When the match ended (unix seconds): the free 2D replay window (19 Nov 2026). */
  endedAt?: number;
  /** 22 Dec 2026, the Sunday session's Watch: open the replay at this moment of a round. */
  startAt?: { round: number; seconds: number };
}) {
  const t = useT();
  const [result, setResult] = useState<MatchAnalysisResult | null>(null);
  const [tab, setTab] = useState<Tab>('overview');
  const [picked, setPicked] = useState<string | null>(null);
  // Who the picked player is measured against: '' is the community average.
  const [against, setAgainst] = useState('');
  // The 2D replay is big, so it is only fetched when first wanted, then kept.
  const [replay, setReplay] = useState<ReplayResult | 'loading' | null>(null);
  const [perks, setPerks] = useState<Perks | null>(null);
  const [jump, setJump] = useState<{ round: number; seconds: number; to?: number; key: number } | null>(null);

  useEffect(() => {
    let cancelled = false;
    let timer = 0;
    let asked = 0;
    setResult(null);
    // A match that has only just ended has no analysis yet ("pending"). The
    // page used to say so and leave it there until the player went away and
    // came back. It now asks again by itself: every 8 seconds for the first
    // two minutes, then every 30 seconds, for 15 minutes in all (7 Oct 2026).
    const ask = () => {
      asked += 1;
      bridge
        .invoke('matches/analysis', { matchId })
        .then((answer) => {
          if (cancelled) return;
          setResult(answer);
          if (!answer.ok && answer.state === 'pending' && asked < 41) {
            timer = window.setTimeout(ask, asked < 15 ? 8000 : 30000);
          }
        })
        .catch(() => {
          if (cancelled) return;
          // One failed ask while the analysis is still on its way must not end
          // the waiting: keep the "being worked out" note and ask again.
          if (asked > 1 && asked < 41) {
            timer = window.setTimeout(ask, asked < 15 ? 8000 : 30000);
          } else {
            setResult({ ok: false, state: 'none' });
          }
        });
    };
    ask();
    return () => {
      cancelled = true;
      window.clearTimeout(timer);
    };
  }, [matchId]);

  // Which match the replay has been asked for, so it is asked for once.
  const askedReplay = useRef<string | null>(null);
  useEffect(() => {
    askedReplay.current = null;
    setReplay(null);
    setJump(null);
  }, [matchId]);
  useEffect(() => {
    let cancelled = false;
    bridge
      .invoke('profile/perks')
      .then((answer) => {
        if (!cancelled) setPerks(answer);
      })
      .catch(() => {
        if (!cancelled) setPerks({ staff: false, supporter: false, role: 'player' });
      });
    return () => {
      cancelled = true;
    };
  }, []);
  // 19 Nov 2026, free and paid limits: players without a membership watch the
  // replay of recent matches only. The replay is not even asked for when locked.
  const replayIsLocked = replayLocked(perks, endedAt);
  const hasReplay = result?.ok === true && result.hasReplay === true;
  const coachShown = useRef<string | null>(null);
  // The Sunday session's Watch opens the replay at the round instead (when
  // there is a replay this player may watch); the coach tab does not jump then.
  const startedAt = useRef<string | null>(null);
  useEffect(() => {
    if (!startAt || !result?.ok || perks === null || startedAt.current === matchId) return;
    startedAt.current = matchId;
    coachShown.current = matchId;
    if (!hasReplay || replayIsLocked) return;
    setJump({ round: startAt.round, seconds: startAt.seconds, key: Date.now() });
    setTab('replay');
  }, [startAt, result, perks, hasReplay, replayIsLocked, matchId]);
  useEffect(() => {
    if (startAt || !result?.ok || !you || coachShown.current === matchId) return undefined;
    coachShown.current = matchId;
    if (typeof document !== 'undefined' && document.documentElement.dataset.coach === 'no') return undefined;
    let cancelled = false;
    bridge
      .invoke('profile/coach', { matchId })
      .then((answer) => {
        if (cancelled || answer.access !== 'open') return;
        const coach = answer.coach as Coach | null | undefined;
        if (!coach?.ok || (coach.points?.length ?? 0) === 0) return;
        if (typeof document !== 'undefined' && document.documentElement.dataset.coach === 'no') return;
        setTab((current) => (current === 'overview' ? 'coach' : current));
      })
      .catch(() => {
        // No coach answer: stay where the player is.
      });
    return () => {
      cancelled = true;
    };
  }, [result, you, matchId, startAt]);
  useEffect(() => {
    if (tab !== 'replay' || !hasReplay || replayIsLocked || askedReplay.current === matchId) return;
    askedReplay.current = matchId;
    setReplay('loading');
    bridge
      .invoke('matches/replay', { matchId })
      .then((answer) => {
        if (askedReplay.current === matchId) setReplay(answer);
      })
      .catch(() => {
        if (askedReplay.current === matchId) setReplay({ ok: false });
      });
  }, [tab, hasReplay, replayIsLocked, matchId]);

  const body = result?.ok ? result.analysis ?? null : null;
  const players = useMemo(() => (body ? body.players.filter((p) => !p.bot) : []), [body]);
  // Kept the same from one draw to the next, so the heat map and the replay
  // do not redo their work when something unrelated on the page changes.
  const nameOf = useCallback(
    (steamId: string | undefined) => {
      if (!steamId) return '—';
      return names[steamId] ?? body?.players.find((p) => p.steamId === steamId)?.name ?? steamId;
    },
    [names, body],
  );

  if (!result) {
    return <p className="row__meta manalysis__note">{t('an.loading')}</p>;
  }
  if (!body) {
    return result.state === 'pending' ? <p className="row__meta manalysis__note">{t('an.pending')}</p> : null;
  }

  const yourTeam = you ? players.find((p) => p.steamId === you)?.team ?? null : null;
  const firstTeam = yourTeam ?? 0;
  const selected =
    players.find((p) => p.steamId === picked) ??
    players.find((p) => p.steamId === you) ??
    [...players].sort((a, b) => (b.metrics.rating ?? 0) - (a.metrics.rating ?? 0))[0];
  const community = communityAverages(result.community);
  const deciles = result.community?.deciles;
  const rival = against ? players.find((p) => p.steamId === against && p.steamId !== selected?.steamId) : undefined;
  const compare = rival ? rival.metrics : community;
  const compareLabel = rival ? nameOf(rival.steamId) : t('an.community');
  const spread = rival ? undefined : deciles;
  const watch = (round: number, seconds: number, to?: number) => {
    setJump({ round, seconds, to, key: Date.now() });
    setTab('replay');
  };
  const teamTitle = (team: number): string =>
    yourTeam === null
      ? t(team === 0 ? 'an.team.one' : 'an.team.two')
      : t(team === yourTeam ? 'an.team.yours' : 'an.team.opponents');

  return (
    <div className="manalysis">
      <div className="manalysis__head">
        <p className="overline manalysis__title">{t('an.title')}</p>
        <div className="manalysis__tabs" role="tablist">
          {TABS.map((entry) => (
            <button
              key={entry.id}
              type="button"
              role="tab"
              aria-selected={tab === entry.id}
              className={`manalysis__tab${tab === entry.id ? ' manalysis__tab--on' : ''}`}
              onClick={() => setTab(entry.id)}
            >
              {t(entry.label)}
            </button>
          ))}
        </div>
      </div>
      {body.partial && <p className="row__meta row__meta--wrap">{t('an.partial')}</p>}

      {tab === 'overview' && (
        <>
          {[firstTeam, 1 - firstTeam].map((team) => (
            <Overview
              key={team}
              title={`${teamTitle(team)} · ${body.teams[team]?.score ?? 0}`}
              players={players.filter((p) => p.team === team)}
              nameOf={nameOf}
              you={you}
              selected={selected?.steamId ?? null}
              onPick={(steamId) => setPicked(steamId)}
            />
          ))}
          <GradeKey />
          <p className="row__meta row__meta--wrap">{t('an.overviewHint')}</p>
        </>
      )}

      {tab !== 'overview' && selected && (
        <PlayerPicker players={players} selected={selected.steamId} nameOf={nameOf} firstTeam={firstTeam} onPick={setPicked} />
      )}

      {(tab === 'aim' || tab === 'utility' || tab === 'duels') && selected && (
        <>
          <div className="manalysis__against">
            <span className="row__meta">{t('an.against')}</span>
            <Select
              value={rival ? rival.steamId : ''}
              onChange={setAgainst}
              aria-label={t('an.against')}
              options={[
                { value: '', label: t('an.community') },
                ...players.filter((p) => p.steamId !== selected.steamId).map((p) => ({ value: p.steamId, label: nameOf(p.steamId) })),
              ]}
            />
          </div>
          {tab === 'aim' && <AimView player={selected} compare={compare} compareLabel={compareLabel} deciles={spread} />}
          {tab === 'utility' && <UtilityView player={selected} compare={compare} compareLabel={compareLabel} deciles={spread} />}
          {tab === 'duels' && (
            <DuelsView player={selected} compare={compare} compareLabel={compareLabel} deciles={spread} body={body} players={players} nameOf={nameOf} />
          )}
        </>
      )}

      {tab === 'rounds' && selected && (
        <RoundsView body={body} player={selected} firstTeam={firstTeam} nameOf={nameOf} onWatch={hasReplay ? watch : undefined} />
      )}
      {tab === 'heat' && selected && <HeatmapView body={body} player={selected} nameOf={nameOf} />}
      {tab === 'grenades' && selected && <GrenadesView body={body} player={selected} onWatch={watch} />}
      {tab === 'replay' &&
        (hasReplay && replayIsLocked ? (
          <MembersLock
            title={t('lock.replay.title')}
            text={
              (perks?.limits?.replayHours ?? 0) > 0
                ? fillHours(t('lock.replay.text'), perks?.limits?.replayHours ?? 24)
                : t('lock.replay.textNone')
            }
          />
        ) : !hasReplay ? (
          <p className="row__meta row__meta--wrap">{t('an.replay.none')}</p>
        ) : replay === null || replay === 'loading' ? (
          <p className="row__meta">{t('an.replay.loading')}</p>
        ) : replay.ok && replay.replay ? (
          <ReplayView body={body} replay={replay.replay} selected={selected?.steamId ?? null} firstTeam={firstTeam} nameOf={nameOf} jump={jump} />
        ) : (
          <p className="row__meta row__meta--wrap">{t('an.replay.none')}</p>
        ))}
      {tab === 'coach' && selected && (
        // 22 Dec 2026: the signed-in player's own coach, from the host, which
        // decides whether they may see it (Supporter and above).
        <OwnCoachView
          matchId={matchId}
          mine={you !== null && selected.steamId === you}
          hasReplay={hasReplay}
          map={result.analysis?.map ?? ''}
          onWatch={(round, seconds) => watch(round, seconds)}
        />
      )}
      {tab === 'review' && selected && (
        <ReviewView
          player={selected}
          perks={perks}
          hasReplay={hasReplay}
          nameOf={nameOf}
          onWatch={watch}
          yours={you !== null && selected.steamId === you}
        />
      )}

      <details className="manalysis__how">
        <summary>{t('an.howTitle')}</summary>
        <p>{t('an.how.rating')}</p>
        <p>{t('an.how.swing')}</p>
        <p>{t('an.how.aim')}</p>
        <p>{t('an.how.utility')}</p>
        <p>{t('an.how.trades')}</p>
        <p>{t('an.how.duels')}</p>
      </details>
    </div>
  );
}

/**
 * Everyone's headline figures, one table per team.
 *
 * 8 Oct 2026: the multi-kills and clutches columns moved to the Duels tab.
 * With them the table was 1010 pixels wide and sat in a box that scrolled
 * sideways, so in a normal window the opening duels, multi-kills and
 * clutches were off the right edge with nothing to say they were there.
 */
function Overview({
  title,
  players,
  nameOf,
  you,
  selected,
  onPick,
}: {
  title: string;
  players: AnalysisPlayer[];
  nameOf: (steamId: string | undefined) => string;
  you: string | null;
  selected: string | null;
  onPick: (steamId: string) => void;
}) {
  const t = useT();
  const rows = [...players].sort((a, b) => (b.metrics.rating ?? 0) - (a.metrics.rating ?? 0));
  return (
    <div className="manalysis__block">
      <p className="overline">{title}</p>
      <div className="mdetail__scroll">
        <table className="stat-table manalysis__table manalysis__table--board">
          <thead>
            <tr>
              <th className="overline">{t('match.col.player')}</th>
              {OVERALL_METRICS.slice(0, 5).map((metric) => (
                <th key={metric.key} className="overline stat-table__num">
                  {t(metric.label)}
                </th>
              ))}
              <th className="overline stat-table__num" title={t('an.d.opening')}>
                {t('an.col.opening')}
              </th>
              {/* 2 Nov 2026: trades beside the opening duels, as on Leetify. */}
              <th className="overline stat-table__num" title={t('et.tradeKillsHint')}>
                {t('et.tradeKills')}
              </th>
              <th className="overline stat-table__num" title={t('et.tradedHint')}>
                {t('et.traded')}
              </th>
            </tr>
          </thead>
          <tbody>
            {rows.map((player) => {
              const m = player.metrics;
              return (
                <tr
                  key={player.steamId}
                  className={`manalysis__row${player.steamId === you ? ' mdetail__row--you' : ''}${
                    player.steamId === selected ? ' manalysis__row--on' : ''
                  }`}
                  onClick={() => onPick(player.steamId)}
                >
                  <td>{nameOf(player.steamId)}</td>
                  {OVERALL_METRICS.slice(0, 5).map((metric) => (
                    <td key={metric.key} className={`stat-table__num${gradeClass(grade(metric, m[metric.key]))}`}>
                      {formatMetric(metric, m[metric.key])}
                    </td>
                  ))}
                  <td className={`stat-table__num${gradeClass(gradePair(m.openingKills, m.openingDeaths))}`}>
                    {whole(m.openingKills)}–{whole(m.openingDeaths)}
                  </td>
                  <td className="stat-table__num">{m.tradeChances ? `${whole(m.tradeKills)}/${whole(m.tradeChances)}` : '—'}</td>
                  <td className="stat-table__num">
                    {m.tradeableDeaths ? `${whole(m.tradedDeaths)}/${whole(m.tradeableDeaths)}` : '—'}
                  </td>
                </tr>
              );
            })}
          </tbody>
        </table>
      </div>
    </div>
  );
}

function PlayerPicker({
  players,
  selected,
  nameOf,
  firstTeam,
  onPick,
}: {
  players: AnalysisPlayer[];
  selected: string;
  nameOf: (steamId: string | undefined) => string;
  firstTeam: number;
  onPick: (steamId: string) => void;
}) {
  const ordered = [...players].sort(
    (a, b) => (a.team === firstTeam ? 0 : 1) - (b.team === firstTeam ? 0 : 1) || (b.metrics.rating ?? 0) - (a.metrics.rating ?? 0),
  );
  return (
    <div className="manalysis__picker">
      {ordered.map((player) => (
        <button
          key={player.steamId}
          type="button"
          className={`manalysis__chip${player.steamId === selected ? ' manalysis__chip--on' : ''}${
            player.team === firstTeam ? '' : ' manalysis__chip--other'
          }`}
          onClick={() => onPick(player.steamId)}
        >
          {nameOf(player.steamId)}
        </button>
      ))}
    </div>
  );
}

/**
 * One figure next to the community average: the value, the average, and a
 * bar from the centre line that grows right (green) when the player is ahead
 * and left (red) when behind. Full width is 50% better or worse.
 */
export function MetricRows({
  metrics,
  values,
  compare,
  compareLabel,
  deciles,
}: {
  metrics: MetricDef[];
  values: Metrics;
  compare: Metrics;
  /** What the comparison is: the community average unless said otherwise. */
  compareLabel?: string;
  /** The community's spread, for "better than 70%". */
  deciles?: Deciles;
}) {
  const t = useT();
  return (
    <div className="mrows">
      {metrics.map((metric) => {
        const value = values[metric.key];
        const lead = standing(metric, value, compare[metric.key]);
        const width = lead === null ? 0 : Math.min(Math.abs(lead) / 0.5, 1) * 50;
        return (
          <div className="mrows__row" key={metric.key}>
            <span className="mrows__label">{t(metric.label)}</span>
            <span className={`mrows__value${gradeClass(grade(metric, value, deciles, compare[metric.key]))}`}>
              {formatMetric(metric, value)}
            </span>
            <span className="mrows__bar" aria-hidden="true">
              {lead !== null && (
                <span
                  className={`mrows__fill ${
                    PLAIN_FIGURES.has(metric.key) ? 'mrows__fill--plain' : lead >= 0 ? 'mrows__fill--up' : 'mrows__fill--down'
                  }`}
                  style={lead >= 0 ? { left: '50%', width: `${width}%` } : { right: '50%', width: `${width}%` }}
                />
              )}
            </span>
            <span className="mrows__avg">
              {compareLabel ?? t('an.community')} {formatMetric(metric, compare[metric.key])}
              {(() => {
                const share = beats(metric, value, deciles);
                return share === null ? null : (
                  <span
                    className={`mrows__beats${
                      PLAIN_FIGURES.has(metric.key) ? '' : share >= 65 ? ' grade--good' : share <= 35 ? ' grade--bad' : ' grade--ok'
                    }`}
                  >
                    {t('an.beats').replace('{n}', String(share))}
                  </span>
                );
              })()}
            </span>
          </div>
        );
      })}
    </div>
  );
}

function Facts({ items }: { items: Array<[string, string]> }) {
  return (
    <dl className="stat-grid manalysis__facts">
      {items.map(([label, value]) => (
        <div className="stat-grid__cell" key={label}>
          <dt className="overline">{label}</dt>
          <dd>{value}</dd>
        </div>
      ))}
    </dl>
  );
}

interface CompareProps {
  player: AnalysisPlayer;
  compare: Metrics;
  compareLabel: string;
  deciles?: Deciles;
}

/** Where the player's bullets landed, as a share of all their hits. */
function HitAreas({ metrics }: { metrics: Metrics }) {
  const t = useT();
  const areas: Array<[MessageKey, number]> = [
    ['an.hit.head', metrics.hitHead ?? 0],
    ['an.hit.chest', metrics.hitChest ?? 0],
    ['an.hit.stomach', metrics.hitStomach ?? 0],
    ['an.hit.arms', metrics.hitArms ?? 0],
    ['an.hit.legs', metrics.hitLegs ?? 0],
  ];
  const total = areas.reduce((sum, [, n]) => sum + n, 0);
  if (total === 0) return null;
  return (
    <div className="manalysis__block">
      <p className="overline">{t('an.hit.title')}</p>
      <div className="ahits">
        {areas.map(([label, n]) => (
          <div className="ahits__row" key={label}>
            <span className="ahits__label">{t(label)}</span>
            <span className="ahits__bar" aria-hidden="true">
              <span style={{ width: `${(n / total) * 100}%` }} />
            </span>
            <span className="ahits__n">{Math.round((n / total) * 100)}%</span>
          </div>
        ))}
      </div>
    </div>
  );
}

// The aim tab.
function AimView({ player, compare, compareLabel, deciles }: CompareProps) {
  const t = useT();
  const weapons = player.weapons.filter((w) => w.shots > 0 || w.kills > 0).slice(0, 8);
  return (
    <>
      <MetricRows metrics={AIM_METRICS} values={player.metrics} compare={compare} compareLabel={compareLabel} deciles={deciles} />
      <HitAreas metrics={player.metrics} />
      {weapons.length > 0 && (
        <div className="mdetail__scroll">
          <table className="stat-table manalysis__table">
            <thead>
              <tr>
                <th className="overline">{t('an.col.weapon')}</th>
                <th className="overline stat-table__num">{t('an.col.kills')}</th>
                <th className="overline stat-table__num">HS</th>
                <th className="overline stat-table__num">{t('an.col.shots')}</th>
                <th className="overline stat-table__num">{t('an.col.hit')}</th>
                <th className="overline stat-table__num">{t('an.col.damage')}</th>
              </tr>
            </thead>
            <tbody>
              {weapons.map((weapon) => (
                <tr key={weapon.weapon}>
                  <td>{weapon.weapon}</td>
                  <td className="stat-table__num">{weapon.kills}</td>
                  <td className="stat-table__num">{weapon.headshots}</td>
                  <td className="stat-table__num">{weapon.shots || '—'}</td>
                  <td className="stat-table__num">
                    {weapon.shots > 0 ? `${Math.round((weapon.hits * 100) / weapon.shots)}%` : '—'}
                  </td>
                  <td className="stat-table__num">{weapon.damage}</td>
                </tr>
              ))}
            </tbody>
          </table>
        </div>
      )}
    </>
  );
}

// The grenades tab.
function UtilityView({ player, compare, compareLabel, deciles }: CompareProps) {
  const t = useT();
  const m = player.metrics;
  return (
    <>
      <MetricRows metrics={UTILITY_METRICS} values={m} compare={compare} compareLabel={compareLabel} deciles={deciles} />
      <Facts
        items={[
          [t('an.u.flashes'), whole(m.flashesThrown)],
          [t('an.u.enemiesFlashed'), whole(m.enemiesFlashed)],
          [t('an.u.teamFlashed'), whole(m.teamFlashed)],
          [t('an.u.flashAssists'), whole(m.flashAssists)],
          [t('an.u.flashKills'), whole(m.flashKills)],
          [t('an.u.he'), `${whole(m.heThrown)} · ${whole(m.heDamage)} ${t('match.damageShort')}`],
          [t('an.u.fire'), `${whole(m.firesThrown)} · ${whole(m.fireDamage)} ${t('match.damageShort')}`],
          [t('an.u.smokes'), whole(m.smokesThrown)],
        ]}
      />
    </>
  );
}

function DuelsView({
  player,
  compare,
  compareLabel,
  deciles,
  body,
  players,
  nameOf,
}: CompareProps & { body: MatchAnalysisBody; players: AnalysisPlayer[]; nameOf: (steamId: string | undefined) => string }) {
  const t = useT();
  const m = player.metrics;
  // Head to head: this player against each opponent, kills each way.
  const versus = players
    .filter((other) => other.team !== player.team)
    .map((other) => {
      let kills = 0;
      let deaths = 0;
      for (const round of body.rounds) {
        for (const kill of round.kills) {
          if (kill.teamKill) continue;
          if (kill.killer === player.steamId && kill.victim === other.steamId) kills++;
          if (kill.killer === other.steamId && kill.victim === player.steamId) deaths++;
        }
      }
      return { id: other.steamId, kills, deaths };
    })
    .sort((a, b) => b.kills - b.deaths - (a.kills - a.deaths));
  const mostDuels = Math.max(1, ...versus.map((row) => row.kills + row.deaths));
  // Rounds with 2, 3, 4 and 5 kills: "2×3K" is two rounds of three kills.
  const multi = [
    m.k2 ? `${m.k2}×2K` : '',
    m.k3 ? `${m.k3}×3K` : '',
    m.k4 ? `${m.k4}×4K` : '',
    m.k5 ? `${m.k5}×5K` : '',
  ].filter(Boolean);
  const sideRow = (label: string, side: Metrics) => (
    <tr>
      <td>{label}</td>
      <td className="stat-table__num">{whole(side.rounds)}</td>
      <td className="stat-table__num">
        {whole(side.kills)}–{whole(side.deaths)}
      </td>
      <td className={`stat-table__num${gradeClass(grade(OVERALL_METRICS[1]!, side.adr))}`}>
        {formatMetric(OVERALL_METRICS[1]!, side.adr)}
      </td>
      <td className={`stat-table__num${gradeClass(grade(OVERALL_METRICS[2]!, side.kast))}`}>
        {formatMetric(OVERALL_METRICS[2]!, side.kast)}
      </td>
      <td className={`stat-table__num${gradeClass(grade(OVERALL_METRICS[0]!, side.rating))}`}>
        {formatMetric(OVERALL_METRICS[0]!, side.rating)}
      </td>
    </tr>
  );
  return (
    <>
      <MetricRows metrics={DUEL_METRICS} values={m} compare={compare} compareLabel={compareLabel} deciles={deciles} />
      {/* 2 Nov 2026: entries and trades for each side, the Leetify way. */}
      <EntriesTradesMatch whole={m} t={player.t} ct={player.ct} compare={compare} compareLabel={compareLabel} />
      <div className="manalysis__block">
        <p className="overline">{t('an.d.versus')}</p>
        <div className="aversus">
          {versus.map((row) => (
            <div className="aversus__row" key={row.id}>
              <span className="aversus__name">{nameOf(row.id)}</span>
              <span className="aversus__bar" aria-hidden="true">
                <span className="aversus__won" style={{ width: `${(row.kills / mostDuels) * 100}%` }} />
                <span className="aversus__lost" style={{ width: `${(row.deaths / mostDuels) * 100}%` }} />
              </span>
              <span className="aversus__score">
                <span className={row.kills > row.deaths ? 'mdetail__up' : ''}>{row.kills}</span>
                {' – '}
                <span className={row.deaths > row.kills ? 'mdetail__down' : ''}>{row.deaths}</span>
              </span>
            </div>
          ))}
        </div>
      </div>
      {/* 8 Oct 2026: one tile per figure. "Wallbang · through smoke · no
          scope" over "0 · 3 · 0" left the reader to match them up; and the
          multi-kills and clutches moved here from the Overview table. */}
      <Facts
        items={[
          [t('an.d.opening'), `${whole(m.openingKills)}–${whole(m.openingDeaths)}`],
          [t('an.d.tradeKills'), `${whole(m.tradeKills)} / ${whole(m.tradeChances)}`],
          [t('an.d.tradedDeaths'), `${whole(m.tradedDeaths)} / ${whole(m.tradeableDeaths)}`],
          [t('an.d.clutchesWon'), m.clutches ? `${whole(m.clutchesWon)} / ${whole(m.clutches)}` : '—'],
          [t('an.d.multi'), multi.length > 0 ? multi.join(' · ') : '—'],
          [t('an.d.wallbangs'), whole(m.wallbangKills)],
          [t('an.d.smokeKills'), whole(m.smokeKills)],
          [t('an.d.noScopes'), whole(m.noScopeKills)],
        ]}
      />
      {player.clutches.length > 0 && (
        <p className="row__meta row__meta--wrap manalysis__clutches">
          {t('an.col.clutches')}:{' '}
          {player.clutches.map((clutch, index) => (
            <span key={clutch.round} className={clutch.won ? 'mdetail__up' : ''}>
              {index > 0 && ' · '}
              {t('an.d.clutch')
                .replace('{round}', String(clutch.round))
                .replace('{n}', String(clutch.against))
                .replace('{result}', t(clutch.won ? 'an.d.won' : 'an.d.lost'))}
            </span>
          ))}
        </p>
      )}
      <div className="mdetail__scroll">
        <table className="stat-table manalysis__table">
          <thead>
            <tr>
              <th className="overline">{t('an.d.side')}</th>
              <th className="overline stat-table__num">{t('an.tab.rounds')}</th>
              <th className="overline stat-table__num" title={t('st.col.kd')}>
                K–D
              </th>
              <th className="overline stat-table__num">ADR</th>
              <th className="overline stat-table__num">KAST</th>
              <th className="overline stat-table__num">{t('an.m.rating')}</th>
            </tr>
          </thead>
          <tbody>
            {sideRow('T', player.t)}
            {sideRow('CT', player.ct)}
          </tbody>
        </table>
      </div>
    </>
  );
}

const REASON: Record<AnalysisRound['reason'], MessageKey> = {
  kills: 'an.r.kills',
  bomb: 'an.r.bomb',
  defuse: 'an.r.defuse',
  time: 'an.r.time',
  surrender: 'an.r.surrender',
  other: 'an.r.other',
};
const BUY: Record<AnalysisRound['tBuy'], MessageKey> = {
  pistol: 'an.b.pistol',
  eco: 'an.b.eco',
  force: 'an.b.force',
  full: 'an.b.full',
};

function RoundsView({
  body,
  player,
  firstTeam,
  nameOf,
  onWatch,
}: {
  body: MatchAnalysisBody;
  player: AnalysisPlayer;
  firstTeam: number;
  nameOf: (steamId: string | undefined) => string;
  /** Opens the 2D replay at a moment of a round; absent when there is none. */
  onWatch?: (round: number, seconds: number) => void;
}) {
  const t = useT();
  const [open, setOpen] = useState<number | null>(null);
  const round = body.rounds.find((r) => r.n === open) ?? null;
  // The tallest bar is the biggest swing either way, never less than 20
  // points, so a quiet map does not look like a dramatic one.
  const peak = Math.max(0.2, ...body.rounds.map((r) => Math.abs(r.players[player.steamId]?.swing ?? 0)));
  return (
    <div className="manalysis__block">
      <p className="overline">{t('an.rounds.swing').replace('{name}', nameOf(player.steamId))}</p>
      {/* One row for every round, however many there were (8 Oct 2026): the
          last few used to wrap onto a line of their own. The column in front
          says what the numbers under the bars are. */}
      <div
        className="mrounds"
        role="list"
        style={{ gridTemplateColumns: `auto repeat(${body.rounds.length}, minmax(0, 1fr))` }}
      >
        <div className="mrounds__legend" aria-hidden="true">
          <span className="mrounds__plot" />
          <span className="mrounds__dot" />
          <span className="mrounds__n">{t('an.rounds.roundShort')}</span>
          <span className="mrounds__kills">{t('an.col.kills')}</span>
        </div>
        {body.rounds.map((r) => {
          const mine = r.players[player.steamId];
          const swing = mine?.swing ?? 0;
          const height = Math.round((Math.abs(swing) / peak) * 28);
          const won = r.winTeam === firstTeam;
          return (
            <button
              key={r.n}
              type="button"
              role="listitem"
              className={`mrounds__round${open === r.n ? ' mrounds__round--on' : ''}`}
              title={`${t('an.rounds.round').replace('{n}', String(r.n))} · ${t(REASON[r.reason] ?? 'an.r.other')}`}
              onClick={() => setOpen(open === r.n ? null : r.n)}
            >
              <span className="mrounds__plot" aria-hidden="true">
                <span
                  className={`mrounds__bar ${swing >= 0 ? 'mrounds__bar--up' : 'mrounds__bar--down'}`}
                  style={{ height: `${height}px` }}
                />
              </span>
              <span className={`mrounds__dot ${won ? 'mrounds__dot--won' : 'mrounds__dot--lost'}`} aria-hidden="true" />
              <span className="mrounds__n">{r.n}</span>
              <span className="mrounds__kills">{mine ? mine.k : ''}</span>
            </button>
          );
        })}
      </div>
      {!round && <p className="row__meta row__meta--wrap">{t('an.rounds.pick')}</p>}
      {round && (
        <div className="mrounds__detail">
          <p className="row__meta row__meta--wrap">
            {t('an.rounds.round').replace('{n}', String(round.n))} · {round.winner} · {t(REASON[round.reason] ?? 'an.r.other')}
            {round.site ? ` (${round.site})` : ''} · {clock(round.seconds)} · T {t(BUY[round.tBuy])} ${round.tEquip} · CT{' '}
            {t(BUY[round.ctBuy])} ${round.ctEquip}
            {onWatch && (
              <button type="button" className="awatch awatch--inline" onClick={() => onWatch(round.n, 0)}>
                {t('an.watch')}
              </button>
            )}
          </p>
          {round.kills.length === 0 && <p className="row__meta">{t('an.rounds.noKills')}</p>}
          <ul className="mrounds__feed">
            {round.kills.map((kill, index) => {
              const tags = [
                kill.opening && t('an.k.opening'),
                kill.trade && t('an.k.trade'),
                kill.hs && t('an.k.hs'),
                kill.wallbang && t('an.k.wallbang'),
                kill.smoke && t('an.k.smoke'),
                kill.noscope && t('an.k.noscope'),
                kill.flashAssist && t('an.k.flash'),
                kill.teamKill && t('an.k.team'),
              ].filter(Boolean);
              return (
                <li key={index} className={kill.killer === player.steamId ? 'mrounds__kill--mine' : kill.victim === player.steamId ? 'mrounds__kill--died' : ''}>
                  <span className="mrounds__time">{clock(kill.t)}</span>
                  <span className={kill.killerSide === 'T' ? 'mrounds__t' : 'mrounds__ct'}>{nameOf(kill.killer)}</span>
                  <span className="mrounds__weapon">{kill.weapon}</span>
                  <span className={kill.killerSide === 'T' ? 'mrounds__ct' : 'mrounds__t'}>{nameOf(kill.victim)}</span>
                  {tags.length > 0 && <span className="row__meta">{tags.join(' · ')}</span>}
                  {onWatch && (
                    <button type="button" className="awatch awatch--inline" onClick={() => onWatch(round.n, Math.max(0, kill.t - 5))}>
                      {t('an.watch')}
                    </button>
                  )}
                </li>
              );
            })}
          </ul>
        </div>
      )}
    </div>
  );
}
