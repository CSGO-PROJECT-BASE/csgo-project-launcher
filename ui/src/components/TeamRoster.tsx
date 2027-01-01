// The list of a team's players, with what the captain may change.

import { Avatar } from './Avatar';
import { Button } from './Button';
import { ConfirmButton } from './ConfirmButton';
import { PlayerLink } from './PlayerLink';
import { usePlayerRank } from '../ranks';
import { tierClass } from '../rankTier';
import type { TeamMember, TeamRole } from '../bridge/types';
import { useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import './TeamRoster.css';

const ROLE_KEYS: Record<TeamRole, MessageKey> = {
  owner: 'tm.role.owner',
  manager: 'tm.role.manager',
  member: 'tm.role.member',
};

export interface RosterActions {
  onKick?: (member: TeamMember) => void;
  onPromote?: (member: TeamMember) => void;
  onDemote?: (member: TeamMember) => void;
  onTransfer?: (member: TeamMember) => void;
}

interface TeamRosterProps {
  members: TeamMember[];
  /** The viewer's role on this team, or null for an outsider. */
  viewerRole: TeamRole | null;
  viewerSteamId: string;
  maxMembers: number;
  maxManagers: number;
  busy: boolean;
  /** True while a Major has the roster frozen (no kicks, no joins). */
  locked?: boolean;
  actions?: RosterActions;
}

function formatJoined(seconds: number): string {
  if (!seconds) return '';
  return new Date(seconds * 1000).toLocaleDateString(undefined, { day: 'numeric', month: 'short', year: 'numeric' });
}

function onlineNow(member: TeamMember, now: number): boolean {
  // The presence heartbeat touches last_seen_at on every service request;
  // two minutes without one is "away" as far as a roster is concerned.
  return now - member.lastSeenAt < 120;
}

/**
 * The roster: every member with their role, when they joined, their rank,
 * and -- for the owner or a manager -- the controls the rules allow. The
 * host enforces the same rules; these buttons only appear where the call
 * would succeed, so a refusal is the exception rather than the interface.
 */
export function TeamRoster({
  members, viewerRole, viewerSteamId, maxMembers, maxManagers, busy, locked = false, actions,
}: TeamRosterProps) {
  const t = useT();
  const now = Math.floor(Date.now() / 1000);
  const managers = members.filter((member) => member.role === 'manager').length;
  const isOwner = viewerRole === 'owner';
  const isManager = viewerRole === 'owner' || viewerRole === 'manager';
  return (
    <>
      <ul className="rows roster">
        {members.map((member) => (
          <RosterRow
            key={member.steamId}
            member={member}
            you={member.steamId === viewerSteamId}
            online={onlineNow(member, now)}
            joined={formatJoined(member.joinedAt)}
            busy={busy}
            canKick={
              !locked && actions?.onKick !== undefined && member.steamId !== viewerSteamId &&
              member.role !== 'owner' && (isOwner || (isManager && member.role === 'member'))
            }
            canPromote={isOwner && actions?.onPromote !== undefined && member.role === 'member' && managers < maxManagers}
            canDemote={isOwner && actions?.onDemote !== undefined && member.role === 'manager'}
            canTransfer={isOwner && actions?.onTransfer !== undefined && member.steamId !== viewerSteamId}
            actions={actions}
          />
        ))}
      </ul>
      <p className="row__meta roster__count">
        {t('tm.roster.count').replace('{n}', String(members.length)).replace('{max}', String(maxMembers))}
        {members.length > 5 ? ` · ${t('tm.roster.subs').replace('{n}', String(members.length - 5))}` : ''}
        {managers > 0 ? ` · ${t('tm.roster.managers').replace('{n}', String(managers))}` : ''}
      </p>
    </>
  );
}

function RosterRow({
  member, you, online, joined, busy, canKick, canPromote, canDemote, canTransfer, actions,
}: {
  member: TeamMember;
  you: boolean;
  online: boolean;
  joined: string;
  busy: boolean;
  canKick: boolean;
  canPromote: boolean;
  canDemote: boolean;
  canTransfer: boolean;
  actions?: RosterActions;
}) {
  const t = useT();
  const rank = usePlayerRank(member.steamId);
  return (
    <li className="row roster__row">
      <Avatar steamId={member.steamId} persona={member.name} size="md" />
      <div className="row__text">
        <span className="row__name">
          <PlayerLink steamId={member.steamId} persona={member.name} />
          {you && <span className="roster__you"> {t('match.you')}</span>}
          <span className={`overline roster__role roster__role--${member.role}`}>{ROLE_KEYS[member.role] ? t(ROLE_KEYS[member.role]) : member.role}</span>
        </span>
        <span className="row__meta">
          <span className={`roster__dot roster__dot--${online ? 'on' : 'off'}`} aria-hidden="true" />
          {online ? t('presence.online') : t('presence.away')}
          {joined && ` · ${t('tm.roster.joined').replace('{date}', joined)}`}
          {rank && !member.placing && (
            <>
              {' · '}
              {/* "Rank C", not a bare letter after a dot (8 Oct 2026). */}
              <span className={`rank-tier--${tierClass(rank.rankTier)}`} title={t('tm.players.skillRating').replace('{n}', String(rank.skillRating))}>
                {t('tm.roster.rank').replace('{rank}', rank.rankTier)}
              </span>
            </>
          )}
          {member.placing && ` · ${t('tm.players.placing')}`}
        </span>
      </div>
      {(canKick || canPromote || canDemote || canTransfer) && (
        <div className="row__actions">
          {canPromote && (
            <Button disabled={busy} onClick={() => actions?.onPromote?.(member)}>
              {t('tm.roster.promote')}
            </Button>
          )}
          {canDemote && (
            <Button disabled={busy} onClick={() => actions?.onDemote?.(member)}>
              {t('tm.roster.demote')}
            </Button>
          )}
          {canTransfer && (
            <ConfirmButton armedLabel={t('tm.roster.transferConfirm')} disabled={busy} onConfirm={() => actions?.onTransfer?.(member)}>
              {t('tm.roster.transfer')}
            </ConfirmButton>
          )}
          {canKick && (
            <ConfirmButton variant="danger" armedLabel={t('tm.roster.kickConfirm').replace('{name}', member.name)} disabled={busy} onConfirm={() => actions?.onKick?.(member)}>
              {t('tm.roster.kick')}
            </ConfirmButton>
          )}
        </div>
      )}
    </li>
  );
}
