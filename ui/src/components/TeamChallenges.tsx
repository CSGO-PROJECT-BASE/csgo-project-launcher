// NOT USED: teams challenging each other to a match. The host answers that this has
// ended (team_service.cpp), because the league took its place.

import { Fragment } from 'react';
import type { ReactNode } from 'react';

import { Button } from './Button';
import { Panel } from './Panel';
import { formatRemaining } from './TeamSeasonBanner';
import { bridge } from '../bridge/bridge';
import { useTeamNav } from '../pages/teamNav';
import type { TeamChallenge } from '../bridge/types';
import { useT } from '../i18n/i18n';

/** A translated sentence with {slot} markers, each replaced by a node (a team link). */
function fillSlots(text: string, slots: Record<string, ReactNode>): ReactNode {
  return text.split(/(\{\w+\})/).map((part, index) => {
    const name = /^\{(\w+)\}$/.exec(part)?.[1];
    return <Fragment key={index}>{name && name in slots ? slots[name] : part}</Fragment>;
  });
}

/**
 * Direct challenges on your own team page: the ones other teams sent you,
 * the ones you sent, and the one that was accepted and is waiting for both
 * fives to press League. Managers answer; everybody sees.
 *
 * An accepted challenge pairs the two teams the moment both are in the
 * team queue, skipping the points window -- a scored BO1 against the team
 * you picked. It expires if either side has not queued within twenty
 * minutes, so a team cannot be held to a fight it no longer wants.
 */
export function TeamChallenges({
  challenges,
  manager,
  busy,
  now,
  run,
}: {
  challenges: { incoming: TeamChallenge[]; outgoing: TeamChallenge[]; accepted: TeamChallenge | null };
  manager: boolean;
  busy: boolean;
  now: number;
  run: (work: () => Promise<{ message: string }>) => Promise<boolean>;
}) {
  const t = useT();
  const { openTeam } = useTeamNav();
  const { incoming, outgoing, accepted } = challenges;
  if (incoming.length === 0 && outgoing.length === 0 && !accepted) return null;

  // Answers a challenge from another team.
  const respond = (challengeId: string, accept: boolean) =>
    void run(() => bridge.invoke('team/challenge-respond', { challengeId, accept }));

  return (
    <Panel
      title={t('tm.chal.title')}
      subtitle={t('tm.chal.subtitle')}
    >
      <ul className="rows">
        {accepted && (
          <li className="row">
            <div className="row__text">
              <span className="row__name">
                {fillSlots(t('tm.chal.accepted'), {
                  a: (
                    <button type="button" className="player-link" onClick={() => openTeam(accepted.toTeamId)}>
                      [{accepted.toTag}] {accepted.toName}
                    </button>
                  ),
                  b: (
                    <button type="button" className="player-link" onClick={() => openTeam(accepted.fromTeamId)}>
                      [{accepted.fromTag}] {accepted.fromName}
                    </button>
                  ),
                })}
              </span>
              <span className="row__meta">
                {t('tm.chal.acceptedMeta').replace('{time}', formatRemaining(Math.max(0, accepted.expiresAt - now), t))}
              </span>
            </div>
            {manager && (
              <div className="row__actions">
                <Button variant="danger" disabled={busy} onClick={() => respond(accepted.challengeId, false)}>
                  {t('tm.chal.callOff')}
                </Button>
              </div>
            )}
          </li>
        )}
        {incoming.map((challenge) => (
          <li key={challenge.challengeId} className="row">
            <div className="row__text">
              <span className="row__name">
                {fillSlots(t('tm.chal.incoming'), {
                  team: (
                    <button type="button" className="player-link" onClick={() => openTeam(challenge.fromTeamId)}>
                      [{challenge.fromTag}] {challenge.fromName}
                    </button>
                  ),
                })}
              </span>
              <span className="row__meta">{t('tm.chal.expires').replace('{time}', formatRemaining(Math.max(0, challenge.expiresAt - now), t))}</span>
            </div>
            {manager && (
              <div className="row__actions">
                <Button variant="primary" disabled={busy} onClick={() => respond(challenge.challengeId, true)}>
                  {t('common.accept')}
                </Button>
                <Button variant="danger" disabled={busy} onClick={() => respond(challenge.challengeId, false)}>
                  {t('common.decline')}
                </Button>
              </div>
            )}
          </li>
        ))}
        {outgoing.map((challenge) => (
          <li key={challenge.challengeId} className="row">
            <div className="row__text">
              <span className="row__name">
                {fillSlots(t('tm.chal.sentTo'), {
                  team: (
                    <button type="button" className="player-link" onClick={() => openTeam(challenge.toTeamId)}>
                      [{challenge.toTag}] {challenge.toName}
                    </button>
                  ),
                })}
              </span>
              <span className="row__meta">{t('tm.chal.waiting').replace('{time}', formatRemaining(Math.max(0, challenge.expiresAt - now), t))}</span>
            </div>
            {manager && (
              <div className="row__actions">
                <Button disabled={busy} onClick={() => respond(challenge.challengeId, false)}>
                  {t('tm.withdraw')}
                </Button>
              </div>
            )}
          </li>
        ))}
      </ul>
    </Panel>
  );
}
