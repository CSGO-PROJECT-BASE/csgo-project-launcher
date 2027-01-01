import type { ReactNode } from 'react';

import { Button } from './Button';
import { Icon } from './Icon';
import { CountUp } from './CountUp';
import { useSecondTick } from '../useSecondTick';
import { useCount, useT } from '../i18n/i18n';
import type { ModeProgress } from '../rankProgress';
import { tierClass } from '../rankTier';
import './QueueCards.css';

/*
 * The matchmaking card's queue picker and searching banner (15 Nov 2026,
 * "Option A" from the redesign canvas).
 *
 * Every queue gets its own card with its own searching count, so a player can
 * see at a glance how many are looking for Competitive, Wingman and 
 * League separately -- the old page had one total and a small Wingman line
 * underneath. The player picks a card, then presses FIND MATCH (Play.tsx owns
 * the button and the search). While a search runs, the cards make way for one
 * lit banner saying which queue this is, with the clock and Cancel, and the
 * other queues shrink to a quiet row underneath.
 *
 * These pieces decide nothing: every number comes from the host's snapshot
 * and every press goes back to Play.tsx.
 */

export type QueueMode = 'competitive' | 'wingman' | 'league';

/** Players searching per queue; league counts whole teams. */
export interface QueueCounts {
  competitive: number;
  wingman: number;
  teams: number;
}

/** Queue time as m:ss, the same shape mm_queue_elapsed_text produces. */
function elapsedText(sinceSeconds: number, nowSeconds: number): string {
  const total = Math.max(0, nowSeconds - sinceSeconds);
  const seconds = total % 60;
  return `${Math.floor(total / 60)}:${seconds < 10 ? '0' : ''}${seconds}`;
}

/** The player's own queue time, counting up on the host's clock. Only these characters redraw each second. */
function QueueClock({ startedAt, offset }: { startedAt: number | null; offset: number }) {
  const now = useSecondTick(true) + offset;
  return <>{elapsedText(startedAt ?? now, now)}</>;
}

function SignalIcon() {
  return (
    <svg className="qconn__icon" aria-hidden="true" width="16" height="16" viewBox="0 0 24 24" fill="none"
      stroke="currentColor" strokeWidth="2.5" strokeLinecap="round" strokeLinejoin="round">
      <path d="M6 20v-4" />
      <path d="M12 20v-9" />
      <path d="M18 20V6" />
    </svg>
  );
}

export function BellIcon() {
  return (
    <svg aria-hidden="true" width="16" height="16" viewBox="0 0 24 24" fill="none" stroke="currentColor"
      strokeWidth="2" strokeLinecap="round" strokeLinejoin="round">
      <path d="M6 8a6 6 0 0 1 12 0c0 7 3 9 3 9H3s3-2 3-9" />
      <path d="M10.3 21a1.94 1.94 0 0 0 3.4 0" />
    </svg>
  );
}

/** The mode's name and its "five vs five" line, in the player's language. */
function useModeWords() {
  const t = useT();
  return {
    name: (mode: QueueMode) =>
      // 'league' is the team queue, offered only for a Major match now (24 Dec 2026).
      mode === 'league' ? t('qc.majorMatch') : mode === 'wingman' ? t('qc.wingman') : t('qc.competitive'),
    format: (mode: QueueMode) =>
      mode === 'league' ? t('qc.teamVsTeam') : mode === 'wingman' ? t('qc.twoVsTwo') : t('qc.fiveVsFive'),
  };
}

/** "2 players searching" / "1 team searching": the number and its words, kept apart for the big figure. */
function useCountWords() {
  const t = useT();
  return (mode: QueueMode, n: number) =>
    mode === 'league'
      ? t(n === 1 ? 'qc.teamSearchingOne' : 'qc.teamSearchingMany')
      : t(n === 1 ? 'play.searchingOne' : 'play.searchingMany');
}

function countFor(mode: QueueMode, counts: QueueCounts): number {
  return Math.max(0, mode === 'league' ? counts.teams : mode === 'wingman' ? counts.wingman : counts.competitive);
}

/**
 * The player's rank inside a queue card (24 Dec 2026, the owner: "It should be in
 * each search card"). The 5v5 rank in Competitive, the Wingman rank in
 * Wingman, shown whether the card is picked or not. Placements show as ten
 * steps; Star has a full bar and no next rank. Nothing at all when the host
 * sent no numbers, so a card never shows a guess.
 */
// The bar and the steps are hidden from screen readers: the note under them says it all.
function CardRank({ progress }: { progress: ModeProgress | null | undefined }) {
  const t = useT();
  const count = useCount();
  if (!progress) return null;
  if (progress.kind === 'placement') {
    const { played, required } = progress.placement;
    const text = t('rank.bar.placements').replace('{x}', String(played)).replace('{y}', String(required));
    return (
      <span className="qrank qrank--placement">
        <span className="qrank__row">
          <span className="qrank__tier qrank__tier--none">{t('lfg.placements')}</span>
          <span className="qrank__steps" aria-hidden="true">
            {Array.from({ length: required }, (_, index) => (
              <span key={index} className={index < played ? 'qrank__step qrank__step--done' : 'qrank__step'} />
            ))}
          </span>
        </span>
        <span className="qrank__note">{text}</span>
      </span>
    );
  }
  const p = progress.progress;
  const toNext = p.pointsToNext ?? 0;
  const note = p.top
    ? t('am.topRank')
    : count('rank.bar.toNext', toNext).replace('{n}', String(toNext)).replace('{rank}', p.next ?? '');
  const width = `${(Math.min(1, Math.max(0, p.fraction)) * 100).toFixed(1)}%`;
  return (
    <span className={`qrank rank-tier--${tierClass(p.tier)}${p.top ? ' qrank--top' : ''}`}>
      <span className="qrank__row">
        <span className="qrank__tier">{p.tier}</span>
        <span className="qrank__track" aria-hidden="true">
          <span className="qrank__fill" style={{ width }} />
        </span>
        {p.next !== null && <span className={`qrank__next rank-tier--${tierClass(p.next)}`}>{p.next}</span>}
      </span>
      <span className="qrank__note">
        {note}
        {p.oneWin && <span className="qrank__win">{t('rank.bar.oneWin')}</span>}
      </span>
    </span>
  );
}

interface QueuePickerProps {
  counts: QueueCounts;
  selected: QueueMode;
  onSelect: (mode: QueueMode) => void;
  /** Nobody can change the queue right now (party member, ready check, lobby, a press in flight). */
  disabled: boolean;
  wingmanShown: boolean;
  leagueShown: boolean;
  /** League may be picked: five of the player's own team, as a party, leader at the controls. */
  leagueAllowed: boolean;
  /** Why it cannot, in the host's own words; shown on the card. */
  leagueReasons: string[];
  /** Typical wait per mode, already in words; null leaves the line out. */
  waitText: { competitive: string | null; wingman: string | null };
  /** The player's rank per queue, shown inside its card; missing or null shows none. */
  ranks?: { competitive?: ModeProgress | null; wingman?: ModeProgress | null };
}

/** One card per queue. A card that cannot be picked says why on its face. */
export function QueuePicker({
  counts,
  selected,
  onSelect,
  disabled,
  wingmanShown,
  leagueShown,
  leagueAllowed,
  leagueReasons,
  waitText,
  ranks,
}: QueuePickerProps) {
  const t = useT();
  const words = useModeWords();
  const countWords = useCountWords();
  const modes: QueueMode[] = ['competitive'];
  if (wingmanShown) modes.push('wingman');
  if (leagueShown) modes.push('league');

  // Room for the extra "One win could get you there" line only when a card has it, so both cards stay level.
  const oneWinShown = (['competitive', 'wingman'] as const).some((m) => {
    const r = ranks?.[m];
    return r?.kind === 'rated' && r.progress.oneWin && (m === 'competitive' || wingmanShown);
  });
  return (
    <div className="qpick">
      <span className="overline">{t('qc.chooseQueue')}</span>
      <div className={`qpick__grid${oneWinShown ? ' qpick__grid--win' : ''}`} role="radiogroup" aria-label={t('ply.modeGroup')}>
        {modes.map((mode) => {
          const locked = mode === 'league' && !leagueAllowed;
          // A Major pick that is locked for now stays shown as picked (24 Dec
          // 2026): FIND MATCH refuses and says why, rather than quietly
          // searching another queue.
          const isSelected = selected === mode;
          const n = countFor(mode, counts);
          const foot =
            mode === 'league'
              ? locked
                ? leagueReasons.join(' ')
                : null
              : waitText[mode]
                ? `${t('play.typicalWait')}: ${waitText[mode]}`
                : null;
          return (
            <button
              key={mode}
              type="button"
              role="radio"
              aria-checked={isSelected}
              disabled={disabled || locked}
              className={`qcard${isSelected ? ' qcard--selected' : ''}${locked ? ' qcard--locked' : ''}`}
              onClick={() => onSelect(mode)}
            >
              <span className="qcard__head">
                <span className="qcard__top">
                  <span className="qcard__name">{words.name(mode)}</span>
                  {locked ? (
                    <span className="qcard__lock">
                      <Icon name="lock" size={14} />
                    </span>
                  ) : (
                    <span className="qcard__mark" aria-hidden="true" />
                  )}
                </span>
                <span className="qcard__sub">{words.format(mode)}</span>
              </span>
              <span className="qcard__rule" aria-hidden="true" />
              <span className="qcard__body">
                <span className="qcard__count">
                  <span className="qcard__n">
                    <CountUp text={String(n)} duration={600} />
                  </span>
                  <span className="qcard__unit">{countWords(mode, n)}</span>
                </span>
                {foot && <span className="qcard__foot">{foot}</span>}
              </span>
              {mode !== 'league' && <CardRank progress={ranks?.[mode]} />}
            </button>
          );
        })}
      </div>
    </div>
  );
}

interface SearchBannerProps {
  mode: QueueMode;
  /** The team's name in a Major match search; replaces the "team vs team" line. */
  teamName?: string;
  count: number;
  waitText: string | null;
  startedAt: number | null;
  clockOffset: number;
  cancelLabel: string;
  cancelDisabled: boolean;
  onCancel: () => void;
}

/** The one lit box while a search runs: which queue, how many are in it, how long, and the way out. */
export function SearchBanner({
  mode,
  teamName,
  count,
  waitText,
  startedAt,
  clockOffset,
  cancelLabel,
  cancelDisabled,
  onCancel,
}: SearchBannerProps) {
  const t = useT();
  const words = useModeWords();
  const countWords = useCountWords();
  const n = Math.max(0, count);
  return (
    <div className="qbanner" role="status" aria-live="polite">
      <div className="qbanner__main">
        <span className="qbanner__kicker">
          <span className="queue__mode-dot" aria-hidden="true" />
          <span className="overline qbanner__kicker-text">{t('ply.searchingIn')}</span>
        </span>
        <span className="qbanner__names">
          <span className="qbanner__name">{words.name(mode)}</span>
          <span className="qbanner__sub">{mode === 'league' && teamName ? teamName : words.format(mode)}</span>
        </span>
        <span className="qbanner__facts">
          <span>
            <CountUp text={String(n)} duration={600} /> {countWords(mode, n)}
          </span>
          {waitText && mode !== 'league' && (
            <span>
              {t('play.typicalWait')}: {waitText}
            </span>
          )}
        </span>
      </div>
      <div className="qbanner__clock">
        <span className="qbanner__time">
          <QueueClock startedAt={startedAt} offset={clockOffset} />
        </span>
        <span className="overline qbanner__kicker-text">{t('qc.timeSearching')}</span>
      </div>
      <Button className="qbanner__cancel" disabled={cancelDisabled} onClick={onCancel}>
        {cancelLabel}
      </Button>
    </div>
  );
}

interface OtherQueuesProps {
  current: QueueMode;
  counts: QueueCounts;
  wingmanShown: boolean;
  leagueShown: boolean;
  leagueAllowed: boolean;
}

/** While searching: the queues this search is not in, quiet, with their counts. */
export function OtherQueues({ current, counts, wingmanShown, leagueShown, leagueAllowed }: OtherQueuesProps) {
  const t = useT();
  const words = useModeWords();
  const countWords = useCountWords();
  const modes: QueueMode[] = [];
  if (current !== 'competitive') modes.push('competitive');
  if (wingmanShown && current !== 'wingman') modes.push('wingman');
  if (leagueShown && current !== 'league') modes.push('league');
  if (modes.length === 0) return null;
  return (
    <div className="qother">
      <span className="overline">{t('qc.otherQueues')}</span>
      <div className="qother__grid">
        {modes.map((mode) => {
          const n = countFor(mode, counts);
          return (
            <div key={mode} className="qother__row">
              <span className="qother__names">
                <span className="qother__name">
                  {words.name(mode)}
                  {mode === 'league' && !leagueAllowed && (
                    <span className="qcard__lock">
                      <Icon name="lock" size={14} />
                    </span>
                  )}
                </span>
                <span className="qother__sub">{words.format(mode)}</span>
              </span>
              <span className="qother__count">
                <span className="qother__n">
                  <CountUp text={String(n)} duration={600} />
                </span>
                <span className="qother__unit">{countWords(mode, n)}</span>
              </span>
            </div>
          );
        })}
      </div>
    </div>
  );
}

interface ConnectionLineProps {
  ping: { known: boolean; bestMs: number; lossPercent: number } | null;
}

/** "Your connection to the servers: 38 ms, no packet loss  Good", with the verdict in its colour. */
export function ConnectionLine({ ping }: ConnectionLineProps) {
  const t = useT();
  if (!ping || !ping.known) return null;
  if (ping.bestMs < 0) {
    return (
      <span className="qconn qconn--poor">
        <SignalIcon />
        <span>{t('play.ping.none')}</span>
      </span>
    );
  }
  const level =
    ping.bestMs < 60 && ping.lossPercent === 0 ? 'good' : ping.bestMs < 110 && ping.lossPercent < 10 ? 'fair' : 'poor';
  const quality = t(level === 'good' ? 'play.ping.good' : level === 'fair' ? 'play.ping.fair' : 'play.ping.poor');
  const loss =
    ping.lossPercent > 0 ? t('play.ping.loss').replace('{n}', String(ping.lossPercent)) : t('play.ping.noLoss');
  return (
    <span className={`qconn qconn--${level}`} title={t('conn.ping.what')}>
      <SignalIcon />
      <span>
        {t('play.ping.label')}: {ping.bestMs} ms, {loss}
      </span>
      <span className="qconn__verdict">{quality.charAt(0).toLocaleUpperCase() + quality.slice(1)}</span>
    </span>
  );
}

interface CommunityStripProps {
  online: number;
  searching: number;
  ingame: number;
  matches: number;
  serversBusy: number;
  serversTotal: number;
  /** Shown at the end of the strip (the connection line while searching). */
  children?: ReactNode;
}

/** The whole community's figures, under a rule at the foot of the card. Older hosts send -1 for the ones they lack. */
export function CommunityStrip({
  online,
  searching,
  ingame,
  matches,
  serversBusy,
  serversTotal,
  children,
}: CommunityStripProps) {
  const t = useT();
  const ingameSafe = Math.max(0, ingame);
  const onlineShown = online >= 0 ? Math.max(online, Math.max(0, searching) + ingameSafe) : null;
  return (
    <div className="qcommunity">
      <div className="qcommunity__stats" role="group" aria-label={t('ply.population')}>
        <span className="overline">{t('qc.community')}</span>
        <span className="qcommunity__stat" title={onlineShown === null ? t('play.onlineUnknown') : undefined}>
          <span className="qcommunity__value">{onlineShown ?? '–'}</span>
          <span className="qcommunity__label">{t('play.online')}</span>
        </span>
        <span className="qcommunity__stat">
          <span className="qcommunity__value">{ingameSafe}</span>
          <span className="qcommunity__label">{t('qc.inMatch')}</span>
        </span>
        {matches >= 0 && (
          <span className="qcommunity__stat">
            <span className="qcommunity__value">{matches}</span>
            <span className="qcommunity__label">{t(matches === 1 ? 'qc.matchRunningOne' : 'play.matchesRunning')}</span>
          </span>
        )}
        {serversTotal > 0 && (
          <span className="qcommunity__stat">
            <span className="qcommunity__value">
              {t('qc.ofTotal')
                .replace('{n}', String(Math.min(Math.max(0, serversBusy), serversTotal)))
                .replace('{total}', String(serversTotal))}
            </span>
            <span className="qcommunity__label">{t('play.serversInUse')}</span>
          </span>
        )}
      </div>
      {children}
    </div>
  );
}
