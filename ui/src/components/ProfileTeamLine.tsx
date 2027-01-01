// The team line on a profile.

import { useEffect, useState } from 'react';

import { TeamLogo } from './TeamLogo';
import { bridge } from '../bridge/bridge';
import { useBridgeEvent, useTeamFeatures } from '../bridge/useBridge';
import { useTeamNav } from '../pages/teamNav';
import type { BridgeStatus, TeamOfView, TeamRole } from '../bridge/types';
import type { MessageKey } from '../i18n/catalog';
import { useT } from '../i18n/i18n';
import './ProfileTeamLine.css';

const ROLE_LABELS: Record<TeamRole, MessageKey> = {
  owner: 'prf.team.role.owner',
  manager: 'prf.team.role.manager',
  member: 'prf.team.role.member',
};

interface ProfileTeamLineProps {
  status: BridgeStatus;
  steamId: string;
}

/**
 * The team a profile's player is on, as a line under the identity block.
 * Rendered only while the host's gate is open for the VIEWER (nothing in
 * the DOM otherwise), and only when the player is on a team.
 */
export function ProfileTeamLine({ status, steamId }: ProfileTeamLineProps) {
  const t = useT();
  const { teamMode } = useTeamFeatures(status);
  const { openTeam } = useTeamNav();
  const [view, setView] = useState<TeamOfView | null>(null);
  const [nonce, setNonce] = useState(0);
  useBridgeEvent('team.update', () => setNonce((value) => value + 1));

  useEffect(() => {
    if (status !== 'ready' || !teamMode) {
      setView(null);
      return;
    }
    let cancelled = false;
    bridge
      .invoke('team/of', { steamId })
      .then((result) => {
        if (!cancelled) setView(result);
      })
      .catch(() => {
        if (!cancelled) setView(null);
      });
    return () => {
      cancelled = true;
    };
  }, [status, teamMode, steamId, nonce]);

  if (!teamMode || !view?.team) return null;
  const team = view.team;
  return (
    <button type="button" className="profile-team" onClick={() => openTeam(team.teamId)} title={t('prf.team.open').replace('{name}', team.name)}>
      <TeamLogo logo={team.logo64} name={team.name} tag={team.tag} size="sm" />
      <span className="profile-team__text">
        <span className="overline profile-team__label">{t('prf.team.label')}</span>
        <span className="profile-team__name">
          {team.name} <span className="profile-team__tag">[{team.tag}]</span>
          {view.role && (
            <span className="profile-team__role"> · {ROLE_LABELS[view.role] ? t(ROLE_LABELS[view.role]) : view.role}</span>
          )}
        </span>
      </span>
    </button>
  );
}
