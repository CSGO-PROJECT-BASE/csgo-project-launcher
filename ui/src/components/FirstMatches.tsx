import { useEffect, useState } from 'react';

import { Button } from './Button';
import { bridge } from '../bridge/bridge';
import type { MatchDrop, RecentMatch, SignupStep } from '../bridge/types';
import type { MessageKey } from '../i18n/catalog';
import { useT } from '../i18n/i18n';
import { warmupDrill, warmupPickMap } from '../warmupCode';
// UNFINISHED (the free coach line below needs it): import { placeName } from './AnalysisCoach';
import { pickGoodLine, pickNextStep } from '../firstMatchLines';
import './FirstMatches.css';

/**
 * The screen after a new player's first 5 matches (22 Dec 2026, game-designer
 * "Design 1 - The screen after the first matches").
 *
 * 143 of 367 new players had a bad loss first, and fewer of them came back.
 * Today's screen leads with "Loss", the score and K/D. This one leads with one
 * true good thing from the player's own match row, keeps the score small, says
 * nothing about rating, gives one next step, and Play again really starts the
 * search (the Play page runs its own Find Match, with all its checks).
 *
 * Every big line is taken from the match row itself, so it always matches the
 * scoreboard. Never "great game", never a comparison with other players.
 * "See score and stats" opens today's full screen.
 */

/** Who sees it: their first 5 scored matches ever, not League or Cup. */
export const FIRST_MATCHES = 5;

/*
 * UNFINISHED: FIRST_MATCH_COACH, one free line from the coach under a new
 * player's match. Every piece of it in this file is commented out. What is
 * missing: the coach's lines were not checked well enough on every map to be
 * shown to somebody brand new. The host already picks the line
 * (first_coach_line), so to finish it take the comment marks off the pieces
 * marked UNFINISHED here, and check what the lines say first.
 */

/** Play again hands this to the Play page, which starts the search itself. */
export const PLAY_AGAIN_KEY = 'cs.play.again';
/** How long the Play page still acts on it. */
export const PLAY_AGAIN_SECONDS = 30;

const DISCORD_INVITE = 'https://discord.gg/your-invite';

/** Counted once per install by the host, with no names (stats_install_step). */
export function firstMatchStep(step: SignupStep): void {
  void bridge.invoke('auth/signup-step', { step }).catch(() => undefined);
}

function fill(text: string, values: Record<string, string | number>): string {
  return text.replace(/\{(\w+)\}/g, (all, name: string) => (name in values ? String(values[name]) : all));
}

/** The one true good thing, the first line that fits (firstMatchLines.ts). */
export function goodLine(t: (key: MessageKey) => string, match: RecentMatch, n: number): string {
  const picked = pickGoodLine(match, n);
  return fill(t(picked.key), picked.values);
}

/** Under 0.8 kills a death: the easy bots. Otherwise: bring a friend. */
export function nextStep(match: RecentMatch): 'bots' | 'friend' {
  return pickNextStep(match);
}

interface Props {
  match: RecentMatch;
  /** Which of their first 5 this is (1 to 5). */
  n: number;
  drops: MatchDrop[] | null;
  dropsWaiting: boolean;
  /** In a party and not its leader: Play again goes back to the party. */
  partyMember: boolean;
  onPlayAgain: () => void;
  onBackToParty: () => void;
  onFriend: () => void;
  onFullView: () => void;
  onClose: () => void;
}

// UNFINISHED: part of the one free coach line, see FIRST_MATCH_COACH above.
// /** One good point from the host's coach (23 Dec 2026), as the coach screen has it. */
// interface GoodPoint {
//   what?: string;
//   tip?: string;
//   side?: string;
//   place?: string;
//   moment?: { round?: number };
//   vals?: Record<string, number>;
// }
//
// function goodPointText(t: (key: MessageKey) => string, p: GoodPoint): string {
//   const values: Record<string, string> = {
//     round: String(p.moment?.round ?? ''),
//     side: p.side ?? '',
//     where: p.place ? fill(t('coach.at'), { place: placeName(p.place) }) : '',
//   };
//   for (const [key, value] of Object.entries(p.vals ?? {})) values[key] = String(value);
//   const said = fill(t(`coach.moment.${p.what}` as MessageKey), values);
//   // A key this launcher does not know comes back as the key itself: say nothing then.
//   if (!said || said.startsWith('coach.')) return '';
//   const tip = p.tip ? t(`coach.tip.${p.tip}` as MessageKey) : '';
//   return tip && !tip.startsWith('coach.') ? `${said} ${tip}` : said;
// }

// The simpler screen after a new player's first matches.
export function FirstMatchesCard(props: Props) {
  const { match, n, drops, dropsWaiting, partyMember } = props;
  const t = useT();
  const [botsNote, setBotsNote] = useState('');
  const [botsBusy, setBotsBusy] = useState(false);
  // UNFINISHED: part of the one free coach line, see FIRST_MATCH_COACH above.
//   const [coach, setCoach] = useState<{ what: 'clutch' | 'multi'; round: number; n: number } | null>(null);
//   // Good points (23 Dec 2026): the host's first good point, said whole.
//   const [goodPoint, setGoodPoint] = useState<GoodPoint | null>(null);
//   const good = goodPoint ? goodPointText(t, goodPoint) : '';
  const left = match.disconnected;
  const step = nextStep(match);

  useEffect(() => {
    firstMatchStep(`fm_shown_${Math.min(Math.max(n, 1), FIRST_MATCHES)}` as SignupStep);
  }, [n]);

  // UNFINISHED: asks the host for the one free coach line, see FIRST_MATCH_COACH above.
//   // The one coach line, only from the host and only when switched on.
//   useEffect(() => {
//     if (!FIRST_MATCH_COACH || left) return undefined;
//     let cancelled = false;
//     bridge
//       .invoke('profile/coach', { matchId: match.matchId, first: true })
//       .then((answer) => {
//         const line = answer.line as { what?: string; round?: number; n?: number; point?: GoodPoint } | undefined;
//         if (!cancelled && line?.what === 'good' && line.point?.what) {
//           setGoodPoint(line.point);
//           return;
//         }
//         if (cancelled || !line || (line.what !== 'clutch' && line.what !== 'multi')) return;
//         if (!line.round || !line.n) return;
//         setCoach({ what: line.what, round: line.round, n: line.n });
//       })
//       .catch(() => undefined);
//     return () => {
//       cancelled = true;
//     };
//   }, [match.matchId, left]);

  // Starts a short game against easy bots.
  const startBots = () => {
    firstMatchStep('fm_bots');
    setBotsBusy(true);
    setBotsNote('');
    bridge
      .invoke('warmup/read')
      .then((result) => {
        const where = warmupPickMap('dm', match.map, result.maps);
        if (!where) {
          setBotsNote(t('coach.none'));
          return undefined;
        }
        // One easy Bot Deathmatch for 5 minutes. Slow bots, nothing counts.
        const drill = warmupDrill('dm', where, { goal: 'time', seconds: 300, difficulty: 1 });
        const routine = {
          id: `first-${Date.now().toString(36)}`,
          name: t('fm.next.botsName').slice(0, 40),
          finish: 'menu' as const,
          drills: [drill],
        };
        return bridge.invoke('warmup/start', { routine }).then((started) => {
          setBotsNote(started.message);
          if (started.started) props.onClose();
        });
      })
      .catch((reason: unknown) => setBotsNote(reason instanceof Error ? reason.message : String(reason)))
      .finally(() => setBotsBusy(false));
  };

  const head = fill(t(n === 1 ? 'fm.head.first' : 'fm.head.n'), {
    n,
    map: match.mapLabel || match.map,
    us: match.roundsWon,
    them: match.roundsLost,
  });

  return (
    <div className="dialog-overlay dialog-overlay--top" role="dialog" aria-modal="true" aria-labelledby="firstmatch-title">
      <div className="dialog firstmatch">
        <button
          type="button"
          className="firstmatch__close"
          aria-label={t('am.close')}
          onClick={() => {
            firstMatchStep('fm_close');
            props.onClose();
          }}
        >
          ×
        </button>
        <p className="firstmatch__head">{head}</p>
        {left ? (
          <>
            <h2 id="firstmatch-title" className="firstmatch__big">
              {t('fm.left')}
            </h2>
            <div className="firstmatch__actions">
              <Button
                variant="primary"
                onClick={() => {
                  firstMatchStep('fm_support');
                  void bridge.invoke('shell/open-external', { url: DISCORD_INVITE }).catch(() => undefined);
                }}
              >
                {t('fm.leftButton')}
              </Button>
              <span className="firstmatch__spacer" />
              <button
                type="button"
                className="firstmatch__link"
                onClick={() => {
                  firstMatchStep('fm_full_stats');
                  props.onFullView();
                }}
              >
                {t('fm.fullStats')}
              </button>
            </div>
          </>
        ) : (
          <>
            <h2 id="firstmatch-title" className="firstmatch__big">
              {goodLine(t, match, n)}
            </h2>
            <p className="firstmatch__done">
              {n === 1 ? t('fm.done.first') : fill(t('fm.done.n'), { n })}
            </p>

            {/* UNFINISHED: shows the one free coach line, see FIRST_MATCH_COACH above.
            {good && (
              <div className="firstmatch__coach">
                <span className="overline">{t('fm.coach.label')}</span>
                <span>{good}</span>
                <span className="firstmatch__more">{t('fm.coach.more')}</span>
              </div>
            )}
            {!good && coach && (
              <div className="firstmatch__coach">
                <span className="overline">{t('fm.coach.label')}</span>
                <span>
                  {fill(t(coach.what === 'clutch' ? 'fm.coach.clutch' : 'fm.coach.multi'), { r: coach.round, n: coach.n })}
                </span>
                <span className="firstmatch__more">{t('fm.coach.more')}</span>
              </div>
            )} */}

            <div className="firstmatch__tiles">
              <div className="firstmatch__tile">
                <strong>
                  {drops && drops.length > 0
                    ? drops.length === 1
                      ? drops[0]!.name
                      : fill(t('fm.drops.n'), { n: drops.length })
                    : dropsWaiting
                      ? t('am.dropsWaiting')
                      : t('am.dropsNone')}
                </strong>
                <span>{t('am.drops')}</span>
              </div>
            </div>

            <div className="firstmatch__next">
              <strong>{t(step === 'bots' ? 'fm.next.bots' : 'fm.next.friend')}</strong>
              <span>{t(step === 'bots' ? 'fm.next.botsWhy' : 'fm.next.friendWhy')}</span>
            </div>

            <div className="firstmatch__actions">
              <Button
                variant="primary"
                onClick={() => {
                  firstMatchStep(partyMember ? 'fm_back_to_party' : 'fm_play_again');
                  if (partyMember) props.onBackToParty();
                  else props.onPlayAgain();
                }}
              >
                {partyMember ? t('fm.backToParty') : t('am.playAgain')}
              </Button>
              {step === 'bots' ? (
                <Button disabled={botsBusy} onClick={startBots}>
                  {t('fm.next.botsButton')}
                </Button>
              ) : (
                <Button
                  onClick={() => {
                    firstMatchStep('fm_friend');
                    props.onFriend();
                  }}
                >
                  {t('fm.next.friendButton')}
                </Button>
              )}
              <span className="firstmatch__spacer" />
              <button
                type="button"
                className="firstmatch__link"
                onClick={() => {
                  firstMatchStep('fm_full_stats');
                  props.onFullView();
                }}
              >
                {t('fm.fullStats')}
              </button>
            </div>
            {botsNote && <p className="firstmatch__note">{botsNote}</p>}
          </>
        )}
      </div>
    </div>
  );
}
