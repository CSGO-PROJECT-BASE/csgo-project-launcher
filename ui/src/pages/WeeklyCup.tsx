import { useCallback, useEffect, useMemo, useState } from 'react';

import { Panel } from '../components/Panel';
import { Button } from '../components/Button';
import { bridge } from '../bridge/bridge';
import { useBridgeEvent } from '../bridge/useBridge';
import { mapImageUrl } from '../assets';
import { MapBand } from '../components/MapBand';
import { formatMoney } from '../money';
import { CupSupporterPrizes } from '../components/CupSupporterPrizes';
import type { BridgeStatus, CupMatch, CupState, CupTeam } from '../bridge/types';
import { useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import './WeeklyCup.css';

/**
 * The Weekly Cup (25 Oct 2026): the Play page's Weekly Cup tab.
 *
 * Every Tuesday at 18:00 UK time (an admin setting). A player signs up solo, or a party leader
 * signs the whole party up; check-in is the half hour before; at 17:55 the
 * host makes teams of five (parties kept together, solo players and small
 * parties filling the gaps, subs for whoever does not fit) and draws the
 * bracket. Matches come up in the launcher as a normal ready check. The whole
 * night is on one map, drawn at random when the week's cup is made (never last
 * week's), so it shows here all week; the final is a best of three on that
 * same map. The top three teams share the prize pool.
 *
 * Everything shown is the host's: this page reads cup/state, re-reads on
 * cup.update and once a minute, and the buttons send one command each.
 */

const ART = new Set([
  'ancient', 'anubis', 'cache', 'cobblestone', 'dust2', 'inferno', 'lake', 'mirage', 'nuke', 'overpass',
  'shortdust', 'shortnuke', 'train', 'vertigo',
]);

function mapArt(map: string): string {
  const key = map.toLowerCase().replace(/^de_/, '').replace(/\s+/g, '');
  return ART.has(key) ? `${key}.jpg` : '';
}

/** "6 expensive" or "1 expensive + 2 medium": one place's prize cases (25 Oct 2026). */
function casesText(cup: CupState, place: number, t: ReturnType<typeof useT>): string {
  const expensive = cup.casesExpensive?.[place - 1] ?? 0;
  const medium = cup.casesMedium?.[place - 1] ?? 0;
  const parts: string[] = [];
  if (expensive > 0) parts.push(t('cup.casesExpensive').replace('{n}', String(expensive)));
  if (medium > 0) parts.push(t('cup.casesMedium').replace('{n}', String(medium)));
  return parts.join(' + ');
}

/** A place's prize Stars for each player, 0 when none (24 Nov 2026). */
function starsOf(cup: CupState, place: number): number {
  return cup.stars?.[place - 1] ?? 0;
}

/** The match's map once: the final's three games are all on the week's map, so "Nuke", not "Nuke · Nuke · Nuke". */
function mapsText(match: CupMatch): string {
  return Array.from(new Set(match.maps)).join(' · ');
}

/** "Sat 31 Oct, 18:00" in the player's own time. */
function whenText(seconds: number): string {
  return new Date(seconds * 1000).toLocaleString(undefined, {
    weekday: 'short',
    day: 'numeric',
    month: 'short',
    hour: '2-digit',
    minute: '2-digit',
  });
}

function clockText(seconds: number): string {
  return new Date(seconds * 1000).toLocaleTimeString(undefined, { hour: '2-digit', minute: '2-digit' });
}

function untilText(seconds: number, t: (key: MessageKey) => string): string {
  const left = Math.max(0, seconds);
  const days = Math.floor(left / 86400);
  const hours = Math.floor((left % 86400) / 3600);
  const minutes = Math.floor((left % 3600) / 60);
  if (days > 0) return `${days}${t('time.daysShort')} ${hours}${t('time.hoursShort')}`;
  if (hours > 0) return `${hours}${t('time.hoursShort')} ${minutes}${t('time.minutesShort')}`;
  return `${Math.max(1, minutes)}${t('time.minutesShort')}`;
}

function roundLabel(match: CupMatch, rounds: number, t: (key: MessageKey) => string): string {
  if (match.third) return t('cup.thirdPlace');
  if (match.round === rounds) return t('cup.final');
  if (match.round === rounds - 1) return t('cup.semi');
  if (match.round === rounds - 2) return t('cup.quarter');
  return t('cup.round').replace('{n}', String(match.round));
}

const STATUS_KEYS: Record<CupMatch['status'], MessageKey> = {
  waiting: 'cup.st.waiting',
  starting: 'cup.st.starting',
  live: 'cup.st.live',
  done: 'cup.st.done',
  stuck: 'cup.st.stuck',
};

/** Which cup a page part talks to (24 Dec 2026): the Weekly Cup (5v5) or the Wednesday 2v2 cup. */
type CupKind = '5v5' | '2v2';
const CUP_COMMANDS = {
  '5v5': { state: 'cup/state', signup: 'cup/signup', leave: 'cup/leave', checkin: 'cup/checkin', action: 'admin/cup-action', event: 'cup.update' },
  '2v2': { state: 'cup2/state', signup: 'cup2/signup', leave: 'cup2/leave', checkin: 'cup2/checkin', action: 'admin/cup2-action', event: 'cup2.update' },
} as const;

/**
 * The Cup tab (24 Dec 2026): a choice between the two cups when the host has
 * the 2v2 one switched on (or for an admin, so it can be tried), then that cup.
 */
export function WeeklyCup({ status }: { status: BridgeStatus }) {
  const t = useT();
  const [kind, setKind] = useState<CupKind>(() => (localStorage.getItem('cs.cupKind') === '2v2' ? '2v2' : '5v5'));
  const [twoShown, setTwoShown] = useState(false);
  const readTwo = useCallback(() => {
    bridge
      .invoke('cup2/state')
      .then((result) => setTwoShown(result.enabled || result.isAdmin))
      .catch(() => setTwoShown(false));  // an older host has no 2v2 cup
  }, []);
  useEffect(() => {
    if (status === 'ready') readTwo();
  }, [status, readTwo]);
  useBridgeEvent('cup2.update', readTwo);
  const pick = (next: CupKind) => {
    setKind(next);
    localStorage.setItem('cs.cupKind', next);
  };
  const shown: CupKind = twoShown ? kind : '5v5';
  return (
    <>
      {twoShown && (
        <div className="tabs" role="radiogroup" aria-label={t('cup.kind')}>
          {(['5v5', '2v2'] as const).map((one) => (
            <button
              key={one}
              type="button"
              role="radio"
              aria-checked={shown === one}
              className={`tab${shown === one ? ' tab--current' : ''}`}
              onClick={() => pick(one)}
            >
              {t(one === '2v2' ? 'cup2.title' : 'cup.title')}
            </button>
          ))}
        </div>
      )}
      <OneCup key={shown} status={status} kind={shown} />
    </>
  );
}

// One cup.
function OneCup({ status, kind }: { status: BridgeStatus; kind: CupKind }) {
  const t = useT();
  const commands = CUP_COMMANDS[kind];
  const titleKey = kind === '2v2' ? 'cup2.title' : 'cup.title';
  const [cup, setCup] = useState<CupState | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [notice, setNotice] = useState<{ text: string; ok: boolean } | null>(null);
  const [busy, setBusy] = useState(false);
  const [, setTick] = useState(0);

  const read = useCallback(() => {
    bridge
      .invoke(commands.state)
      .then((result) => {
        setCup(result);
        setError(null);
      })
      .catch((reason: unknown) => setError(reason instanceof Error ? reason.message : String(reason)));
  }, [commands]);

  useEffect(() => {
    if (status !== 'ready') return;
    read();
    const timer = window.setInterval(() => {
      setTick((value) => value + 1);
      if (document.visibilityState !== 'hidden') read();
    }, 30000);
    return () => window.clearInterval(timer);
  }, [status, read]);
  useBridgeEvent(commands.event, read);

  const run = useCallback(
    (which: 'signup' | 'leave' | 'checkin') => {
      const command = commands[which];
      setBusy(true);
      setNotice(null);
      bridge
        .invoke(command)
        .then((result) => setNotice({ text: result.message, ok: true }))
        .catch((reason: unknown) => setNotice({ text: reason instanceof Error ? reason.message : String(reason), ok: false }))
        .finally(() => {
          setBusy(false);
          read();
        });
    },
    [read, commands],
  );

  const teamsByNo = useMemo(() => {
    const map = new Map<number, CupTeam>();
    for (const team of cup?.teams ?? []) map.set(team.teamNo, team);
    return map;
  }, [cup]);

  if (!cup) {
    return (
      <Panel title={t(titleKey)}>
        <p className={error ? 'notice notice--warning' : 'empty-state__detail'}>{error ?? t('common.loading')}</p>
      </Panel>
    );
  }

  const now = Math.floor(Date.now() / 1000);
  const weekday = new Date(cup.startsAt * 1000).toLocaleDateString(undefined, { weekday: 'long' });
  const prize = formatMoney(cup.prizeCents, cup.money);
  const entry = cup.entry;
  // Only a party's leader signs it up; a solo player signs themselves up.
  const isLeaderOrSolo = cup.party.length <= 1 || cup.party[0]?.id === cup.you;
  const partySize = Math.max(1, cup.party.length);
  // 15 Dec 2026: party members who joined after the sign-up.
  // The leader adds them with one button; no Leave and sign up again, which
  // used to lose the party's place in line and everyone's check-ins.
  const signedUpIds = new Set(entry?.members.map((member) => member.id) ?? []);
  const newInParty =
    entry && cup.party.length > 1 && cup.party[0]?.id === cup.you
      ? cup.party.filter((member) => !signedUpIds.has(member.id))
      : [];
  const myTeam = cup.myTeam ? teamsByNo.get(cup.myTeam) : undefined;
  const myNext = cup.matches
    .filter((match) => match.status !== 'done' && !match.bye && (match.teamA === cup.myTeam || match.teamB === cup.myTeam))
    .sort((a, b) => a.round - b.round)[0];
  const mainRounds = Array.from({ length: cup.rounds }, (_, index) => index + 1);
  const third = cup.matches.find((match) => match.third);

  return (
    <>
      <Panel
        title={t(titleKey)}
        subtitle={t(kind === '2v2' ? 'cup2.subtitle' : 'cup.subtitle').replace('{day}', weekday).replace('{time}', clockText(cup.startsAt))}
        className="cs-band"
      >
        <MapBand src={cup.weekMap && mapArt(cup.weekMap) ? mapImageUrl(mapArt(cup.weekMap)) : ''} />
        {!cup.enabled && <p className="notice notice--neutral">{t('cup.off')}</p>}
        <div className="cup-hero">
          <div className="cup-hero__prize">
            <span className="cup-hero__kicker">{t('cup.prizePool')}</span>
            <span className="cup-hero__amount">{prize}</span>
            <span className="cup-hero__split">
              {t('cup.split')
                .replace('{p1}', String(cup.split[0] ?? 0))
                .replace('{p2}', String(cup.split[1] ?? 0))
                .replace('{p3}', String(cup.split[2] ?? 0))}
            </span>
            {[1, 2, 3].some((place) => casesText(cup, place, t)) && (
              <span className="cup-hero__split">
                {t('cup.casesLine')
                  .replace('{c1}', casesText(cup, 1, t) || '0')
                  .replace('{c2}', casesText(cup, 2, t) || '0')
                  .replace('{c3}', casesText(cup, 3, t) || '0')}
              </span>
            )}
            {[1, 2, 3].some((place) => starsOf(cup, place) > 0) && (
              <span className="cup-hero__split">
                {t('cup.starsLine')
                  .replace('{s1}', starsOf(cup, 1).toLocaleString())
                  .replace('{s2}', starsOf(cup, 2).toLocaleString())
                  .replace('{s3}', starsOf(cup, 3).toLocaleString())}
              </span>
            )}
          </div>
          <div className="cup-hero__facts">
            <p className="cup-hero__when">
              <strong>{whenText(cup.startsAt)}</strong>
              {cup.status === 'signup' || cup.status === 'checkin'
                ? ` · ${t('cup.startsIn').replace('{time}', untilText(cup.startsAt - now, t))}`
                : ''}
            </p>
            {cup.weekMap && (
              <p className="cup-hero__map">
                {mapArt(cup.weekMap) && (
                  <img
                    className="cup-hero__mapart"
                    src={mapImageUrl(mapArt(cup.weekMap))}
                    alt=""
                    aria-hidden="true"
                    draggable={false}
                    onError={(event) => {
                      event.currentTarget.style.display = 'none';
                    }}
                  />
                )}
                <strong>{t('cup.weekMap').replace('{map}', cup.weekMap)}</strong>
              </p>
            )}
            <p className="row__meta row__meta--wrap">{t('cup.format')}</p>
            <p className="row__meta row__meta--wrap">{t(kind === '2v2' ? 'cup2.teams' : 'cup.teams')}</p>
          </div>
        </div>
        {notice && <p className={`notice${notice.ok ? '' : ' notice--warning'}`}>{notice.text}</p>}
        {error && <p className="notice notice--warning">{error}</p>}
      </Panel>

      {(cup.status === 'signup' || cup.status === 'checkin') && (
        <Panel
          title={cup.status === 'checkin' ? t('cup.checkinTitle') : t('cup.signupTitle')}
          subtitle={
            cup.status === 'checkin'
              ? t('cup.checkinOpen').replace('{time}', clockText(cup.checkinClosesAt))
              : t('cup.checkinWindow').replace('{from}', clockText(cup.checkinOpensAt)).replace('{to}', clockText(cup.checkinClosesAt))
          }
          actions={
            <span className="row__meta">
              {cup.status === 'checkin'
                ? t('cup.checkedInCount').replace('{n}', String(cup.checkedInCount))
                : t('cup.signedUpCount').replace('{n}', String(cup.signedUp))}
            </span>
          }
        >
          <CupSupporterPrizes cup={cup} />
          {entry ? (
            <div className="cup-entry">
              <p className="cup-entry__title">{entry.members.length > 1 ? t('cup.partyIn') : t('cup.youAreIn')}</p>
              <ul className="cup-entry__members">
                {entry.members.map((member) => (
                  <li key={member.id} className={member.checkedIn ? 'cup-entry__member--in' : ''}>
                    <span className="cup-entry__dot" aria-hidden="true" />
                    {member.name}
                    {member.you ? ` (${t('cup.you')})` : ''}
                    {cup.status === 'checkin' && (
                      <span className="row__meta"> · {member.checkedIn ? t('cup.checkedIn') : t('cup.notCheckedIn')}</span>
                    )}
                  </li>
                ))}
              </ul>
              <div className="cup-entry__buttons">
                {cup.status === 'checkin' && !entry.checkedIn && (
                  <Button variant="primary" className="btn--hero" disabled={busy} onClick={() => run('checkin')}>
                    {t('cup.checkin')}
                  </Button>
                )}
                {cup.status === 'checkin' && entry.checkedIn && <span className="cup-entry__ok">{t('cup.checkedIn')}</span>}
                {newInParty.length > 0 && (
                  <Button variant="secondary" disabled={busy || !cup.enabled} onClick={() => run('signup')}>
                    {t('cup.updateParty').replace('{names}', newInParty.map((member) => member.name).join(', '))}
                  </Button>
                )}
                <Button variant="danger" disabled={busy} onClick={() => run('leave')}>
                  {t('cup.leave')}
                </Button>
              </div>
              {newInParty.length > 0 && <p className="row__meta">{t('cup.partyChangedHint')}</p>}
            </div>
          ) : (
            <div className="cup-entry">
              {cup.party.length > 1 && (
                <p className="row__meta">{cup.party.map((member) => member.name).join(', ')}</p>
              )}
              <div className="cup-entry__buttons">
                <Button variant="primary" disabled={busy || !cup.enabled || !isLeaderOrSolo} onClick={() => run('signup')}>
                  {partySize > 1 ? t('cup.signUpParty').replace('{n}', String(partySize)) : t('cup.signUp')}
                </Button>
              </div>
              {!isLeaderOrSolo && <p className="row__meta">{t('cup.leaderOnly')}</p>}
              <p className="row__meta">{t('cup.signupHint')}</p>
            </div>
          )}
        </Panel>
      )}

      {cup.status === 'cancelled' && (
        <Panel title={t('cup.cancelled')}>
          <p className="row__meta">{cup.note}</p>
        </Panel>
      )}

      {(cup.status === 'running' || cup.status === 'finished') && (
        <Panel title={cup.status === 'finished' ? t('cup.finished') : t('cup.running')}>
          {cup.status === 'finished' && (
            <ol className="cup-podium">
              {[1, 2, 3].map((place) => {
                const team = cup.teams.find((candidate) => candidate.place === place);
                if (!team) return null;
                const share = Math.floor((cup.prizeCents * (cup.split[place - 1] ?? 0)) / 100);
                return (
                  <li key={place} className={`cup-podium__place cup-podium__place--${place}`}>
                    <span className="cup-podium__rank">{t(`cup.place${place}` as MessageKey)}</span>
                    <span className="cup-podium__team">{team.name}</span>
                    <span className="row__meta">{formatMoney(share, cup.money)}</span>
                    {casesText(cup, place, t) && (
                      <span className="row__meta">{t('cup.casesEach').replace('{cases}', casesText(cup, place, t))}</span>
                    )}
                    {starsOf(cup, place) > 0 && (
                      <span className="row__meta">{t('cup.starsEach').replace('{n}', starsOf(cup, place).toLocaleString())}</span>
                    )}
                  </li>
                );
              })}
            </ol>
          )}
          {cup.status === 'running' &&
            (myTeam ? (
              <div className="cup-mine">
                <p className="cup-mine__team">
                  {t('cup.yourTeam')}: <strong>{myTeam.name}</strong> · {t('cup.seed').replace('{n}', String(myTeam.teamNo))}
                </p>
                <p className="row__meta">{myTeam.players.map((player) => player.name).join(', ')}</p>
                {myNext ? (
                  <p className="cup-mine__next">
                    {t('cup.nextMatch')}: {roundLabel(myNext, cup.rounds, t)} ·{' '}
                    {(() => {
                      const other = teamsByNo.get(myNext.teamA === cup.myTeam ? myNext.teamB : myNext.teamA);
                      return other ? t('cup.vs').replace('{team}', other.name) : t('cup.waitingOpponent');
                    })()}
                    {myNext.maps.length > 0 ? ` · ${mapsText(myNext)}` : ''}
                    {' · '}
                    <span className={`cup-status cup-status--${myNext.status}`}>{t(STATUS_KEYS[myNext.status])}</span>
                  </p>
                ) : (
                  myTeam.out && <p className="row__meta">{t('cup.out')}</p>
                )}
              </div>
            ) : cup.youAreSub ? (
              <p className="notice notice--neutral">{t('cup.youAreSub')}</p>
            ) : (
              <p className="row__meta">{t('cup.notPlaying')}</p>
            ))}
        </Panel>
      )}

      {cup.matches.length > 0 && (
        <Panel title={t('cup.bracket')} subtitle={cup.subs.length > 0 ? t('cup.subs').replace('{n}', String(cup.subs.length)) : undefined}>
          <div className="cup-bracket" style={{ gridTemplateColumns: `repeat(${cup.rounds}, minmax(180px, 1fr))` }}>
            {mainRounds.map((round) => (
              <div key={round} className="cup-bracket__round">
                <h3 className="overline cup-bracket__head">
                  {roundLabel({ round, third: false } as CupMatch, cup.rounds, t)}
                  <span className="cup-bracket__bo">{t('cup.bo').replace('{n}', round === cup.rounds ? '3' : '1')}</span>
                </h3>
                <div className="cup-bracket__matches">
                  {cup.matches
                    .filter((match) => match.round === round && !match.third)
                    .sort((a, b) => a.slot - b.slot)
                    .map((match) => (
                      <MatchCard
                        key={match.matchNo}
                        match={match}
                        teams={teamsByNo}
                        myTeam={cup.myTeam}
                      />
                    ))}
                  {round === cup.rounds && third && (
                    <>
                      <h3 className="overline cup-bracket__head cup-bracket__head--third">{t('cup.thirdPlace')}</h3>
                      <MatchCard match={third} teams={teamsByNo} myTeam={cup.myTeam} />
                    </>
                  )}
                </div>
              </div>
            ))}
          </div>
        </Panel>
      )}

      {cup.history.length > 0 && (
        <Panel title={t('cup.history')}>
          <ul className="rows">
            {cup.history.map((item) => (
              <li key={item.startsAt} className="row">
                <div className="row__text">
                  <span className="row__name">{whenText(item.startsAt)}</span>
                  <span className="row__meta">
                    {item.map ? `${item.map} · ` : ''}
                    {item.winner ? `${t('cup.place1')}: ${item.winner}` : ''}
                    {item.second ? ` · ${t('cup.place2')}: ${item.second}` : ''}
                    {item.third ? ` · ${t('cup.place3')}: ${item.third}` : ''}
                  </span>
                </div>
              </li>
            ))}
          </ul>
        </Panel>
      )}

    </>
  );
}

function MatchCard({
  match,
  teams,
  myTeam,
}: {
  match: CupMatch;
  teams: Map<number, CupTeam>;
  myTeam: number;
}) {
  const t = useT();
  const a = teams.get(match.teamA);
  const b = teams.get(match.teamB);
  const art = match.maps[0] ? mapArt(match.maps[0]) : '';
  const mine = myTeam !== 0 && (match.teamA === myTeam || match.teamB === myTeam);
  const side = (team: CupTeam | undefined, teamNo: number, score: number) => (
    <div
      className={`cup-match__side${match.status === 'done' && match.winner === teamNo ? ' cup-match__side--won' : ''}${
        match.status === 'done' && teamNo !== 0 && match.winner !== teamNo ? ' cup-match__side--lost' : ''
      }`}
    >
      <span className="cup-match__seed">{team ? team.teamNo : ''}</span>
      <span className="cup-match__name">{team ? team.name : match.bye && match.round === 1 ? t('cup.bye') : t('cup.tbd')}</span>
      {match.status === 'done' && !match.bye && <span className="cup-match__score">{score}</span>}
    </div>
  );
  return (
    <div className={`cup-match cup-match--${match.status}${mine ? ' cup-match--mine' : ''}`}>
      {art && (
        <img
          className="cup-match__art"
          src={mapImageUrl(art)}
          alt=""
          aria-hidden="true"
          draggable={false}
          onError={(event) => {
            event.currentTarget.style.display = 'none';
          }}
        />
      )}
      <div className="cup-match__body">
        {side(a, match.teamA, match.scoreA)}
        {side(b, match.teamB, match.scoreB)}
        <div className="cup-match__foot">
          <span className="cup-match__maps">{mapsText(match)}</span>
          {!match.bye && match.teamA !== 0 && match.teamB !== 0 && (
            <span className={`cup-status cup-status--${match.status}`}>{t(STATUS_KEYS[match.status])}</span>
          )}
        </div>
        {match.note && match.status !== 'done' && <p className="cup-match__note">{match.note}</p>}
      </div>
    </div>
  );
}

