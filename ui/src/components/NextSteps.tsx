import { Panel } from './Panel';
import { useMissions } from '../bridge/useBridge';
import type { BridgeStatus, MissionSummary } from '../bridge/types';
import type { MessageKey } from '../i18n/catalog';
import { useT } from '../i18n/i18n';
import './NextSteps.css';

/**
 * The Next Steps card in the right rail.
 *
 * For a new player (fewer than five finished matches) it is "Your first
 * week": play 1, 3 and 5 matches, each with the reward the matching PLAY
 * mission pays, ticked off as they happen. The missions already existed on
 * the Missions page; this puts the first three where a new player looks.
 *
 * Everyone else gets the three short static steps it always showed.
 */
const STEPS: { title: MessageKey; detail: MessageKey }[] = [
  { title: 'steps.addFriends', detail: 'steps.addFriendsDetail' },
  { title: 'steps.party', detail: 'steps.partyDetail' },
  { title: 'steps.findMatch', detail: 'steps.findMatchDetail' },
];

const FIRST_WEEK_TARGETS = [1, 3, 5];

// The first steps for a new player.
export function NextSteps({ status }: { status: BridgeStatus }) {
  const t = useT();
  const { board } = useMissions(status);
  const played = board?.signedIn ? (board.played ?? -1) : -1;

  if (played >= 0 && played < 5 && board) {
    const lifetimePlay = board.missions.filter(
      (mission: MissionSummary) => mission.track === 'play' && (mission.period ?? 'lifetime') === 'lifetime',
    );
    return (
      <Panel title={t('steps.firstWeek')} subtitle={t('steps.firstWeekNote')}>
        <ol className="steps">
          {FIRST_WEEK_TARGETS.map((target, index) => {
            const mission = lifetimePlay.find((m) => m.target === target);
            const done = played >= target;
            return (
              <li className="steps__item" key={target}>
                <span className={done ? 'steps__marker steps__marker--done' : 'steps__marker'} aria-hidden="true">
                  {done ? '✓' : index + 1}
                </span>
                <span className="steps__text">
                  <span className="steps__title">
                    {target === 1 ? t('steps.playFirst') : t('steps.playN').replace('{n}', String(target))}
                  </span>
                  <span className="steps__detail">
                    {done ? t('steps.done') : `${Math.min(played, target)} / ${target}`}
                    {mission?.reward ? ` · ${mission.reward}` : ''}
                  </span>
                </span>
              </li>
            );
          })}
        </ol>
      </Panel>
    );
  }

  return (
    <Panel title={t('steps.title')}>
      <ol className="steps">
        {STEPS.map((step, index) => (
          <li className="steps__item" key={step.title}>
            {/* Deliberately NOT `.overline`: that class's tracking and
                line-height are what stopped these centring in their circles.
                See .steps__marker in NextSteps.css. */}
            <span className="steps__marker" aria-hidden="true">
              {index + 1}
            </span>
            <span className="steps__text">
              <span className="steps__title">{t(step.title)}</span>
              <span className="steps__detail">{t(step.detail)}</span>
            </span>
          </li>
        ))}
      </ol>
    </Panel>
  );
}
