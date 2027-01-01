// The party, in the side column.

import { useCallback, useState } from 'react';

import { Panel } from './Panel';
import { PlayerLink } from './PlayerLink';
import { Avatar } from './Avatar';
import { Button } from './Button';
import { PartyInviteDialog } from './PartyInviteDialog';
import { RoleChip } from './RoleChip';
import { bridge } from '../bridge/bridge';
import { useParty } from '../bridge/useBridge';
import { usePlayerRank } from '../ranks';
import { tierClass } from '../rankTier';
import type { BridgeStatus, PartyMember, PartyView } from '../bridge/types';
import { useT } from '../i18n/i18n';
import './PartyCard.css';

interface PartyCardProps {
  status: BridgeStatus;
}

/**
 * Ported from the Party card in GraphicalClient::draw_right_rail.
 *
 * Server-authoritative throughout: the coordinator owns the roster, decides
 * who may invite or kick, and answers every intent with the new snapshot. This
 * card sends intents and renders answers.
 *
 * It lives in the shell rail rather than on a page because that is where it is
 * in the classic client, and because a party is state you want visible while
 * you are looking at your friends list or your inventory, not only while you
 * are looking at Play.
 */

/**
 * One member: their face, their name, their rank, and Kick if you lead.
 *
 * Split out of the map above because it needs a hook. usePlayerRank subscribes
 * this row to the shared rank cache, and a hook cannot be called inside a
 * `.map()` callback that lives in another component's body.
 *
 * The rank comes from the cache rather than from party/state, because the
 * coordinator's party snapshot is (steamId, persona) pairs and nothing more --
 * it has never known about Elo. See ranks.ts.
 */
function PartyRow({
  member,
  canKick,
  busy,
  onKick,
}: {
  member: PartyMember;
  canKick: boolean;
  busy: boolean;
  onKick: () => void;
}) {
  const t = useT();
  const rank = usePlayerRank(member.steamId);

  return (
    <li className="party__row">
      {/* The real Steam avatar, from the app-wide cache, falling back to the
          monogram this row used to draw unconditionally. Avatar already does
          that fallback, so the letter is still what a player with no public
          avatar gets -- it is just no longer what EVERY player gets. */}
      <Avatar steamId={member.steamId} persona={member.persona} size="md" />
      <span className="party__text">
        <span className="party__name">
          <PlayerLink steamId={member.steamId} persona={member.persona} />
          {member.you && <span className="party__you"> {t('match.you')}</span>}
        </span>
        <span className="party__meta">
          {/* Rank first, role second: which of the five is the leader matters
              once, when you are deciding who to ask; what rank they are
              matters every time you look at the card.

              Absent while the cache is still asking, and absent FOREVER for a
              player in placements -- the skill service withholds the rating on
              purpose, and inventing a tier here would leak exactly what it is
              withholding. */}
          {rank && (
            <span
              className={`party__rank rank-tier--${tierClass(rank.rankTier)}`}
              title={t('ply.party.skillRating').replace('{n}', String(rank.skillRating))}
            >
              {rank.rankTier}
            </span>
          )}
          {/* Sentence case, not capitals (8 Oct 2026): "MEMBER" in spaced
              capitals did not fit beside the Kick button and dropped onto a
              line of its own. */}
          {/* 18 Nov 2026: beside the role chip and the Kick button there was no
              room left, and "Member" was squeezed down to dots. The word says
              nothing the chip does not, so a member who has a role chip shows
              rank and chip only. The leader is always named. */}
          {(member.leader || !member.role) && (
            <span className={`party__role${member.leader ? ' party__role--leader' : ''}`}>
              {member.leader ? t('ply.party.leader') : t('ply.party.member')}
            </span>
          )}
          {/* How they usually play (2 Nov 2026). */}
          <RoleChip role={member.role} />
        </span>
      </span>
      {/* Only the leader may remove someone, and never themselves. */}
      {canKick && (
        <Button variant="danger" disabled={busy} onClick={onKick}>
          {t('ply.party.kick')}
        </Button>
      )}
    </li>
  );
}
// Your party.
export function PartyCard({ status }: PartyCardProps) {
  const t = useT();
  const { party, error, apply } = useParty(status);
  const [busy, setBusy] = useState(false);
  const [notice, setNotice] = useState<string | null>(null);
  // The Invite window (search anyone, invite your team, invite friends).
  const [inviting, setInviting] = useState(false);
  const closeInvite = useCallback(() => setInviting(false), []);

  const act = useCallback(
    (run: () => Promise<PartyView>) => {
      setBusy(true);
      setNotice(null);
      run()
        .then(apply)
        .catch((reason: unknown) => {
          setNotice(reason instanceof Error ? reason.message : String(reason));
        })
        .finally(() => setBusy(false));
    },
    [apply],
  );

  if (status !== 'ready') return null;

  const members = party?.members ?? [];
  const invites = party?.invites ?? [];
  const inParty = party?.inParty === true;
  const leaderName = members.find((member) => member.leader)?.persona ?? t('ply.theLeader');
  // Who may invite: every member (29 Dec 2026), and anyone on their own (the
  // host makes a party around them on the first invite). An older host takes
  // it from the leader only, and then a member is not offered the button.
  const canInvite = !inParty || party?.canInvite === true;
  const partyFull = members.length >= 5;
  // Invites this party sent that nobody has answered yet.
  const waitingOn = party?.sent ?? [];

  return (
    <Panel
      title={t('ply.party.title')}
      actions={
        <span className={`party__count${inParty ? ' party__count--active' : ''}`}>
          {inParty ? `${members.length}/5` : t('ply.party.solo')}
        </span>
      }
    >
      {/* Whether the party is in the queue, for everyone in it. The queue
          itself is drawn on the Play page, but this card is on every page,
          and a member who cannot start the search is the one who most needs
          to be told the leader has. */}
      {inParty && (
        <p className={`party__status${party?.searching ? ' party__status--searching' : ''}`}>
          {party?.searching
            ? party.isLeader
              ? t('ply.party.searching')
              : t('ply.party.searchingBy').replace('{name}', leaderName)
            : party?.isLeader
              ? t('ply.party.idleLeader')
              : t('ply.party.idleMember').replace('{name}', leaderName)}
        </p>
      )}
      {inParty ? (
        <ul className="party__list">
          {members.map((member) => (
            <PartyRow
              key={member.steamId}
              member={member}
              canKick={party?.isLeader === true && !member.you}
              busy={busy}
              onKick={() => act(() => bridge.invoke('party/kick', { steamId: member.steamId }))}
            />
          ))}
        </ul>
      ) : (
        <div className="empty-state party__solo">
          <p className="empty-state__detail">{t('ply.party.soloDetail')}</p>
          <p className="overline empty-state__title">{t('ply.party.soloHint')}</p>
        </div>
      )}

      {inParty && waitingOn.length > 0 && (
        <p className="party__waiting">
          {t('ply.party.waitingOn').replace(
            '{names}',
            waitingOn.map((sent) => sent.persona || sent.steamId).join(', '),
          )}
        </p>
      )}

      {invites.length > 0 && (
        <div className="party__invites">
          <p className="party__invites-title">{t('ply.party.invites')}</p>
          {invites.map((invite) => (
            <div className="party__invite" key={invite.partyId}>
              <span className="party__name">
                {invite.from ? t('ply.party.invitedBy').replace('{name}', invite.from) : t('ply.party.invitedAnon')}
              </span>
              <div className="party__invite-actions">
                <Button
                  variant="primary"
                  disabled={busy}
                  onClick={() =>
                    act(() => bridge.invoke('party/accept', { partyId: invite.partyId }))
                  }
                >
                  {t('ply.accept.button')}
                </Button>
                <Button
                  variant="danger"
                  disabled={busy}
                  onClick={() =>
                    act(() => bridge.invoke('party/decline', { partyId: invite.partyId }))
                  }
                >
                  {t('ply.party.decline')}
                </Button>
              </div>
            </div>
          ))}
        </div>
      )}

      {/* Invite sits above Leave / Create. Anyone can be invited from the
          window it opens -- friends or not -- and your whole team with one
          press for League. */}
      <div className="party__actions">
        {canInvite && (
          <Button
            variant="primary"
            disabled={busy || partyFull}
            title={partyFull ? t('ply.invite.full') : undefined}
            onClick={() => setInviting(true)}
          >
            {t('ply.party.invite')}
          </Button>
        )}
        <Button
          variant={inParty ? 'danger' : 'secondary'}
          disabled={busy}
          onClick={() => act(() => bridge.invoke(inParty ? 'party/leave' : 'party/create'))}
        >
          {inParty ? t('ply.party.leave') : t('ply.party.create')}
        </Button>
      </div>

      {(notice || error) && <p className="notice notice--warning">{notice ?? error}</p>}

      {inviting && (
        <PartyInviteDialog status={status} party={party} onParty={apply} onClose={closeInvite} />
      )}
    </Panel>
  );
}
