// The Team page, yours or another's.

import { NeedsDiscordNote } from '../components/NeedsDiscordNote';
import { useCallback, useRef, useState } from 'react';
import type { ChangeEvent } from 'react';

import { Button } from '../components/Button';
import { ConfirmButton } from '../components/ConfirmButton';
import { LftToggle } from '../components/LftToggle';
import { Panel } from '../components/Panel';
import { TeamDirectory } from '../components/TeamDirectory';
import { TeamInviteBox } from '../components/TeamInviteBox';
import { TeamLogo } from '../components/TeamLogo';
import { TeamRoster } from '../components/TeamRoster';
import { TeamAvailabilityTab } from '../components/TeamAvailabilityTab';
import { LeagueMatchList } from '../components/LeagueMatchList';
import { TeamMatchList, TeamMatchRow } from '../components/TeamMatchList';
import { TeamStatsTab } from '../components/TeamStatsTab';
import { TeamSeasonBanner, formatRemaining } from '../components/TeamSeasonBanner';
import { Avatar } from '../components/Avatar';
import { PlayerLink } from '../components/PlayerLink';
import { bridge } from '../bridge/bridge';
import { useClientStatus, useTeamHome, useTeamView } from '../bridge/useBridge';
import { formatMoney } from '../money';
import type { MoneyFormat } from '../money';
import type { BridgeStatus, TeamHome, TeamMember, TeamRole, TeamView } from '../bridge/types';
import { useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import { useTeamNav } from './teamNav';
import './Team.css';

interface TeamProps {
  status: BridgeStatus;
  /** Empty = the signed-in player's own team (or the create/join flow). */
  teamId: string;
}

type Tone = 'positive' | 'warning' | 'neutral';
interface Notice {
  text: string;
  tone: Tone;
}

const USD: MoneyFormat = { code: 'USD', symbol: '$', rateFromUsd: 1, decimals: 2 };

function useNotice(): [Notice | null, (text: string, tone: Tone) => void] {
  const [notice, setNotice] = useState<Notice | null>(null);
  const notify = useCallback((text: string, tone: Tone) => setNotice({ text, tone }), []);
  return [notice, notify];
}

/** Runs one bridge call, reports its message or its failure. */
function useAction(notify: (text: string, tone: Tone) => void) {
  const [busy, setBusy] = useState(false);
  const run = useCallback(
    async (work: () => Promise<{ message: string }>) => {
      setBusy(true);
      try {
        const result = await work();
        notify(result.message, 'positive');
        return true;
      } catch (reason) {
        notify(reason instanceof Error ? reason.message : String(reason), 'warning');
        return false;
      } finally {
        setBusy(false);
      }
    },
    [notify],
  );
  return { busy, run };
}

type TeamTab = 'overview' | 'stats' | 'matches' | 'availability';
const TAB_LABELS: Record<TeamTab, MessageKey> = {
  overview: 'tm.tab.overview',
  stats: 'tm.stats.title',
  matches: 'tm.ml.title',
  availability: 'tm.avail.title',
};

/** "You are the owner." -- the viewer's own role, as a sentence. */
const YOU_ARE_KEYS: Record<TeamRole, MessageKey> = {
  owner: 'tm.team.youAre.owner',
  manager: 'tm.team.youAre.manager',
  member: 'tm.team.youAre.member',
};

/** "you are the owner" -- the same, as a clause after "Founded ...". */
const YOU_ARE_INLINE_KEYS: Record<TeamRole, MessageKey> = {
  owner: 'tm.team.youAreInline.owner',
  manager: 'tm.team.youAreInline.manager',
  member: 'tm.team.youAreInline.member',
};

/** The Overview / Stats / Matches / Availability strip, shared by both shapes of the page. */
function TeamTabs({ tab, onChange }: { tab: TeamTab; onChange: (tab: TeamTab) => void }) {
  const t = useT();
  return (
    <nav className="tabs" aria-label={t('tm.col.team')}>
      {(Object.keys(TAB_LABELS) as TeamTab[]).map((id) => (
        <button
          key={id}
          type="button"
          className={`tab${tab === id ? ' tab--current' : ''}`}
          aria-current={tab === id ? 'page' : undefined}
          onClick={() => onChange(id)}
        >
          {t(TAB_LABELS[id])}
        </button>
      ))}
    </nav>
  );
}

/**
 * The Team page.
 *
 * Three shapes, one route: your own team (roster, requests, invites, the
 * owner's tools), no team (create, answer invites, the directory, the LFT
 * tick), or somebody else's team (their roster and a Request to join). Which
 * one is decided by the host's team/home answer, never by anything cached
 * on the page, and every button's enabled state mirrors a rule the host
 * enforces regardless.
 */
export function Team({ status, teamId }: TeamProps) {
  if (teamId) {
    return <OtherTeam status={status} teamId={teamId} />;
  }
  return <OwnTeam status={status} />;
}

// ---------------------------------------------------------------------------
// Own team / no team
// ---------------------------------------------------------------------------

// Your own team.
function OwnTeam({ status }: { status: BridgeStatus }) {
  const t = useT();
  const { home, error, refresh } = useTeamHome(status);
  const { client } = useClientStatus(status);
  const [notice, notify] = useNotice();
  const [tab, setTab] = useState<TeamTab>('overview');
  const mySteamId = client?.steamId64 ? String(client.steamId64) : '';

  if (!home) {
    return (
      <>
        <TeamSeasonBanner status={status} />
        <Panel title={t('tm.team.yours')}>
          <p className="row__meta">{error ?? t('tm.team.loadingYours')}</p>
        </Panel>
      </>
    );
  }

  return (
    <>
      <TeamSeasonBanner status={status} />
      <NeedsDiscordNote status={status} what="league" />
      {home.team && <TeamTabs tab={tab} onChange={setTab} />}
      {notice && <p className={`notice notice--${notice.tone} team__notice`}>{notice.text}</p>}
      {home.team ? (
        tab === 'stats' ? (
          <TeamStatsTab teamId={home.team.teamId} />
        ) : tab === 'matches' ? (
          <>
            {/* The new league's matches, with points or why one did not count (24 Dec 2026). */}
            <LeagueMatchList teamId={home.team.teamId} />
            <TeamMatchList teamId={home.team.teamId} />
          </>
        ) : tab === 'availability' ? (
          <TeamAvailabilityTab
            teamId={home.team.teamId}
            editable={home.role === 'owner' || home.role === 'manager'}
            nudge={(home.standing?.rank ?? 0) > 0 && (home.standing?.rank ?? 0) <= 8}
            onNotice={notify}
          />
        ) : (
          <MyTeam home={home} mySteamId={mySteamId} notify={notify} refresh={refresh} />
        )
      ) : (
        <NoTeam home={home} notify={notify} />
      )}
    </>
  );
}

function MyTeam({
  home, mySteamId, notify, refresh,
}: {
  home: TeamHome;
  mySteamId: string;
  notify: (text: string, tone: Tone) => void;
  refresh: () => void;
}) {
  const t = useT();
  const team = home.team!;
  const role = home.role;
  const isOwner = role === 'owner';
  const isManager = role === 'owner' || role === 'manager';
  const money = home.money ?? USD;
  const { busy, run } = useAction(notify);
  const [renaming, setRenaming] = useState(false);
  const [nameDraft, setNameDraft] = useState(team.name);
  const [tagDraft, setTagDraft] = useState(team.tag);
  const [disbanding, setDisbanding] = useState(false);
  const [disbandWord, setDisbandWord] = useState('');
  const [confirmLeave, setConfirmLeave] = useState(false);
  const fileInput = useRef<HTMLInputElement>(null);
  const { openTeam } = useTeamNav();

  // Reads the picture the owner chose as a logo.
  const onLogoPicked = (event: ChangeEvent<HTMLInputElement>) => {
    const file = event.target.files?.[0];
    event.target.value = '';
    if (!file) return;
    if (file.size > home.config.logoMaxBytes) {
      notify(
        t('tm.team.logoTooBig')
          .replace('{size}', String(Math.round(file.size / 1024)))
          .replace('{limit}', String(Math.round(home.config.logoMaxBytes / 1024))),
        'warning',
      );
      return;
    }
    const reader = new FileReader();
    reader.onload = () => {
      const data = typeof reader.result === 'string' ? reader.result : '';
      void run(() => bridge.invoke('team/logo-set', { image: data }));
    };
    reader.onerror = () => notify(t('tm.team.fileUnreadable'), 'warning');
    reader.readAsDataURL(file);
  };

  const renameCooldownLeft = team.renamedAt > 0
    ? team.renamedAt + home.config.renameCooldownDays * 86400 - home.now
    : 0;

  const rosterActions = {
    onKick: (member: TeamMember) => void run(() => bridge.invoke('team/kick', { steamId: member.steamId })),
    onPromote: (member: TeamMember) => void run(() => bridge.invoke('team/role', { steamId: member.steamId, role: 'manager' })),
    onDemote: (member: TeamMember) => void run(() => bridge.invoke('team/role', { steamId: member.steamId, role: 'member' })),
    onTransfer: (member: TeamMember) => void run(() => bridge.invoke('team/transfer', { steamId: member.steamId })),
  };

  return (
    <>
      <Panel
        title={team.name}
        subtitle={`[${team.tag}] · ${t('tm.dir.members').replace('{n}', String(team.memberCount)).replace('{max}', String(home.config.maxMembers))} · ${t('tm.team.foundedLower').replace('{date}', new Date(team.createdAt * 1000).toLocaleDateString(undefined, { day: 'numeric', month: 'short', year: 'numeric' }))}`}
        actions={
          <Button onClick={refresh} disabled={busy}>
            {t('tm.refresh')}
          </Button>
        }
      >
        <div className="team-head">
          <TeamLogo logo={home.logo256 ?? ''} name={team.name} tag={team.tag} size="lg" />
          <div className="team-head__text">
            <p className="team-head__name">
              {team.name} <span className="team-head__tag">[{team.tag}]</span>
            </p>
            <p className="row__meta">
              {role && YOU_ARE_KEYS[role] ? t(YOU_ARE_KEYS[role]) : ''}
              {home.rosterLocked && ` ${home.rosterLockReason || t('tm.team.lockedDefault')}`}
            </p>
            {home.standing && (
              <p className="row__meta team-head__standing">
                {(home.standing.rank > 0 ? t('tm.team.standingRanked') : t('tm.team.standingUnranked'))
                  .replace('{season}', home.standing.seasonName)
                  .replace('{rank}', String(home.standing.rank))
                  .replace('{points}', String(home.standing.points))
                  .replace('{played}', String(home.standing.matchesPlayed))
                  .replace('{min}', String(home.standing.minMatches))
                  .replace('{w}', String(home.standing.wins))
                  .replace('{l}', String(home.standing.losses))}
              </p>
            )}
            {isOwner && (
              <div className="team-head__tools">
                <input ref={fileInput} type="file" accept="image/png,image/jpeg" hidden onChange={onLogoPicked} />
                <Button disabled={busy} onClick={() => fileInput.current?.click()}>
                  {team.hasLogo ? t('tm.team.changeLogo') : t('tm.team.uploadLogo')}
                </Button>
                {team.hasLogo && (
                  <Button disabled={busy} onClick={() => void run(() => bridge.invoke('team/logo-clear'))}>
                    {t('tm.team.removeLogo')}
                  </Button>
                )}
                <Button
                  disabled={busy || renameCooldownLeft > 0}
                  title={
                    renameCooldownLeft > 0
                      ? t('tm.team.nextRename').replace('{time}', formatRemaining(renameCooldownLeft, t))
                      : t('tm.team.costs').replace('{price}', formatMoney(home.config.renameFeeCents, money))
                  }
                  onClick={() => {
                    setNameDraft(team.name);
                    setTagDraft(team.tag);
                    setRenaming((value) => !value);
                  }}
                >
                  {t('tm.team.rename')}
                </Button>
                <Button variant="danger" disabled={busy || home.rosterLocked} onClick={() => setDisbanding((value) => !value)}>
                  {t('tm.team.disband')}
                </Button>
              </div>
            )}
            {/* Said out loud as well as in the tooltip: a greyed-out Rename gave
                no reason, and a disabled button's tooltip is easy to miss (8 Oct 2026). */}
            {isOwner && renameCooldownLeft > 0 && (
              <p className="row__meta row__meta--wrap">
                {t('tm.team.nextRename').replace('{time}', formatRemaining(renameCooldownLeft, t))}
              </p>
            )}
            {home.canClaim && (
              <div className="team-head__tools">
                <Button
                  variant="primary"
                  disabled={busy}
                  onClick={() => void run(() => bridge.invoke('team/claim'))}
                >
                  {t('tm.team.claim')}
                </Button>
                <span className="row__meta">{t('tm.team.ownerAway').replace('{n}', String(home.config.ownerInactiveDays))}</span>
              </div>
            )}
          </div>
        </div>

        {renaming && (
          <div className="team__form">
            <input className="field team__field team__field--grow" value={nameDraft} maxLength={24} placeholder={t('tm.team.namePlaceholder')} onChange={(event) => setNameDraft(event.target.value)} />
            <input className="field team__field team__field--tag" value={tagDraft} maxLength={5} placeholder={t('tm.team.tagPlaceholder')} onChange={(event) => setTagDraft(event.target.value.toUpperCase())} />
            <Button
              variant="primary"
              disabled={busy || (nameDraft.trim() === team.name && tagDraft.trim() === team.tag)}
              onClick={() =>
                void run(() => bridge.invoke('team/rename', { name: nameDraft.trim(), tag: tagDraft.trim() })).then((ok) => {
                  if (ok) setRenaming(false);
                })
              }
            >
              {t('tm.team.renameFor').replace('{price}', formatMoney(home.config.renameFeeCents, money))}
            </Button>
            <Button disabled={busy} onClick={() => setRenaming(false)}>{t('common.cancel')}</Button>
            <span className="row__meta team__hint">{t('tm.team.renameHint').replace('{n}', String(home.config.renameCooldownDays))}</span>
          </div>
        )}

        {disbanding && (
          <div className="team__form team__form--danger">
            <span className="notice notice--warning team__hint">
              {t('tm.team.disbandWarning')}
            </span>
            <input className="field team__field team__field--grow" value={disbandWord} placeholder={team.name} onChange={(event) => setDisbandWord(event.target.value)} />
            <ConfirmButton
              variant="danger"
              armedLabel={t('tm.team.disbandConfirm')}
              disabled={busy || disbandWord.trim() !== team.name}
              onConfirm={() => {
                void run(() => bridge.invoke('team/disband', { confirm: disbandWord.trim() })).then((ok) => {
                  if (ok) setDisbanding(false);
                });
              }}
            >
              {t('tm.team.disbandName').replace('{name}', team.name)}
            </ConfirmButton>
            <Button disabled={busy} onClick={() => setDisbanding(false)}>{t('tm.team.keepIt')}</Button>
          </div>
        )}
      </Panel>

      {home.recentMatch && (
        <Panel title={t('tm.team.latest')}>
          <ul className="rows">
            <TeamMatchRow match={home.recentMatch} onOpen={openTeam} />
          </ul>
        </Panel>
      )}

      {/* Challenges and team matches at a set time were here until 24 Dec
          2026: they belonged to the old League's team queue, which the host
          closes once the new League starts. TeamChallenges.tsx and
          TeamScheduled.tsx are kept for now (lead: the owner decides whether
          they come back in the new League). */}

      <Panel title={t('tm.team.roster')} subtitle={t('tm.team.rosterSub')}>
        <TeamRoster
          members={home.members}
          viewerRole={role}
          viewerSteamId={mySteamId}
          maxMembers={home.config.maxMembers}
          maxManagers={home.config.maxManagers}
          busy={busy}
          locked={home.rosterLocked ?? false}
          actions={isManager ? rosterActions : undefined}
        />
        {!isOwner && (
          <div className="team__leave">
            {confirmLeave ? (
              <>
                <span className="notice notice--warning team__hint">
                  {t('tm.team.leaveWarning').replace('{name}', team.name)}
                </span>
                <Button variant="danger" disabled={busy} onClick={() => void run(() => bridge.invoke('team/leave'))}>
                  {t('tm.team.leaveConfirm')}
                </Button>
                <Button disabled={busy} onClick={() => setConfirmLeave(false)}>{t('tm.team.stay')}</Button>
              </>
            ) : (
              <Button variant="danger" disabled={busy || home.rosterLocked} onClick={() => setConfirmLeave(true)}>
                {t('tm.team.leave')}
              </Button>
            )}
          </div>
        )}
      </Panel>

      {isManager && (
        <Panel
          title={t('tm.team.requests')}
          subtitle={
            (home.requests?.length ?? 0) === 0
              ? t('tm.team.requestsNone')
              : t('tm.team.requestsWaiting').replace('{n}', String(home.requests?.length ?? 0))
          }
        >
          <ul className="rows">
            {(home.requests ?? []).map((request) => (
              <li key={request.requestId} className="row">
                <Avatar steamId={request.steamId} persona={request.name} size="md" />
                <div className="row__text">
                  <span className="row__name"><PlayerLink steamId={request.steamId} persona={request.name} /></span>
                  <span className="row__meta">
                    {t('tm.team.asked').replace(
                      '{date}',
                      new Date(request.createdAt * 1000).toLocaleString(undefined, { day: 'numeric', month: 'short', hour: '2-digit', minute: '2-digit' }),
                    )}
                  </span>
                </div>
                <div className="row__actions">
                  <Button
                    variant="primary"
                    disabled={busy || home.members.length >= home.config.maxMembers || home.rosterLocked}
                    onClick={() => void run(() => bridge.invoke('team/request-resolve', { requestId: request.requestId, accept: true }))}
                  >
                    {t('common.accept')}
                  </Button>
                  <Button variant="danger" disabled={busy} onClick={() => void run(() => bridge.invoke('team/request-resolve', { requestId: request.requestId, accept: false }))}>
                    {t('common.decline')}
                  </Button>
                </div>
              </li>
            ))}
          </ul>
        </Panel>
      )}

      {isManager && (
        <Panel title={t('tm.team.invitePlayers')} subtitle={t('tm.team.invitePlayersSub').replace('{n}', String(home.config.inviteExpiryDays))}>
          <TeamInviteBox
            invites={home.invites ?? []}
            full={home.members.length >= home.config.maxMembers}
            locked={home.rosterLocked ?? false}
            onNotice={notify}
          />
        </Panel>
      )}
    </>
  );
}

// The page of somebody without a team.
function NoTeam({ home, notify }: { home: TeamHome; notify: (text: string, tone: Tone) => void }) {
  const t = useT();
  const money = home.money ?? USD;
  const { busy, run } = useAction(notify);
  const [name, setName] = useState('');
  const [tag, setTag] = useState('');
  const cooldownLeft = home.cooldownUntil > home.now ? home.cooldownUntil - home.now : 0;
  const blockedReason = cooldownLeft > 0
    ? t('tm.team.cooldown').replace('{time}', formatRemaining(cooldownLeft, t))
    : undefined;

  return (
    <>
      {(home.myInvites?.length ?? 0) > 0 && (
        <Panel title={t('tm.team.invites')} subtitle={t('tm.team.invitesSub')}>
          <ul className="rows">
            {(home.myInvites ?? []).map((invite) => (
              <li key={invite.inviteId} className="row">
                <div className="row__text">
                  <span className="row__name">{invite.teamName} <span className="team-head__tag">[{invite.teamTag}]</span></span>
                  <span className="row__meta">
                    {t('tm.team.inviteFrom')
                      .replace('{name}', invite.invitedByName || t('tm.inv.aManager'))
                      .replace('{time}', formatRemaining(invite.expiresAt - home.now, t))}
                  </span>
                </div>
                <div className="row__actions">
                  <Button variant="primary" disabled={busy || cooldownLeft > 0} title={blockedReason} onClick={() => void run(() => bridge.invoke('team/invite-resolve', { inviteId: invite.inviteId, accept: true }))}>
                    {t('common.join')}
                  </Button>
                  <Button variant="danger" disabled={busy} onClick={() => void run(() => bridge.invoke('team/invite-resolve', { inviteId: invite.inviteId, accept: false }))}>
                    {t('common.decline')}
                  </Button>
                </div>
              </li>
            ))}
          </ul>
        </Panel>
      )}

      <Panel
        title={t('tm.team.create')}
        subtitle={t('tm.team.createSub')
          .replace('{fee}', formatMoney(home.create.feeCents, money))
          .replace('{n}', String(home.create.minGames))}
      >
        <div className="team__form">
          <input className="field team__field team__field--grow" value={name} maxLength={24} placeholder={t('tm.team.createNamePlaceholder')} disabled={!home.create.allowed || busy} onChange={(event) => setName(event.target.value)} />
          <input className="field team__field team__field--tag" value={tag} maxLength={5} placeholder={t('tm.team.tagPlaceholder')} disabled={!home.create.allowed || busy} onChange={(event) => setTag(event.target.value.toUpperCase())} />
          <ConfirmButton
            variant="primary"
            armedLabel={t('tm.team.createConfirm').replace('{fee}', formatMoney(home.create.feeCents, money))}
            disabled={!home.create.allowed || busy || name.trim().length < 3 || tag.trim().length < 3}
            onConfirm={() => void run(() => bridge.invoke('team/create', { name: name.trim(), tag: tag.trim() }))}
          >
            {t('tm.team.createFor').replace('{fee}', formatMoney(home.create.feeCents, money))}
          </ConfirmButton>
        </div>
        {home.create.reasons.length > 0 ? (
          <ul className="team__reasons">
            {home.create.reasons.map((reason) => (
              <li key={reason} className="notice notice--neutral">{reason}</li>
            ))}
          </ul>
        ) : (
          <p className="row__meta team__hint">
            {t('tm.team.createHint')
              .replace('{money}', formatMoney(home.walletCents, money))
              .replace('{n}', String(home.gamesPlayed))}
          </p>
        )}
      </Panel>

      <Panel title={t('tm.lft.title')}>
        <LftToggle enabled={home.lft.enabled} note={home.lft.note} onTeam={false} onNotice={notify} />
      </Panel>

      <Panel
        title={t('tm.team.teams')}
        subtitle={
          (home.myRequests?.length ?? 0) > 0
            ? t('tm.team.requestsOut')
                .replace('{n}', String(home.myRequests?.length ?? 0))
                .replace('{max}', String(home.config.maxPendingRequests))
            : t('tm.team.requestsHint').replace('{max}', String(home.config.maxPendingRequests))
        }
      >
        <TeamDirectory
          myRequests={home.myRequests ?? []}
          canRequest={cooldownLeft === 0 && (home.myRequests?.length ?? 0) < home.config.maxPendingRequests}
          blockedReason={blockedReason}
          onNotice={notify}
        />
      </Panel>
    </>
  );
}

// ---------------------------------------------------------------------------
// Somebody else's team
// ---------------------------------------------------------------------------

// Another team.
function OtherTeam({ status, teamId }: { status: BridgeStatus; teamId: string }) {
  const t = useT();
  const { view, error, refresh } = useTeamView(status, teamId);
  const { client } = useClientStatus(status);
  const [notice, notify] = useNotice();
  const [tab, setTab] = useState<TeamTab>('overview');
  const { busy, run } = useAction(notify);
  const mySteamId = client?.steamId64 ? String(client.steamId64) : '';

  if (!view) {
    return (
      <Panel title={t('tm.col.team')}>
        <p className="row__meta">{error ?? t('tm.team.loadingOther')}</p>
      </Panel>
    );
  }
  return (
    <>
      <TeamSeasonBanner status={status} />
      <NeedsDiscordNote status={status} what="league" />
      <TeamTabs tab={tab} onChange={setTab} />
      {notice && <p className={`notice notice--${notice.tone} team__notice`}>{notice.text}</p>}
      {tab === 'stats' ? (
        <TeamStatsTab teamId={teamId} />
      ) : tab === 'matches' ? (
        <>
          <LeagueMatchList teamId={teamId} />
          <TeamMatchList teamId={teamId} />
        </>
      ) : tab === 'availability' ? (
        <TeamAvailabilityTab teamId={teamId} editable={false} onNotice={notify} />
      ) : (
        <TeamViewPanels view={view} mySteamId={mySteamId} busy={busy} run={run} refresh={refresh} />
      )}
    </>
  );
}

function TeamViewPanels({
  view, mySteamId, busy, run, refresh,
}: {
  view: TeamView;
  mySteamId: string;
  busy: boolean;
  run: (work: () => Promise<{ message: string }>) => Promise<boolean>;
  refresh: () => void;
}) {
  const t = useT();
  const team = view.team;
  return (
    <>
      <Panel
        title={team.name}
        subtitle={`[${team.tag}] · ${t('tm.dir.members').replace('{n}', String(team.memberCount)).replace('{max}', String(view.maxMembers))}${team.disbandedAt ? ` · ${t('tm.team.disbandedLower')}` : ''}`}
        actions={<Button onClick={refresh} disabled={busy}>{t('tm.refresh')}</Button>}
      >
        <div className="team-head">
          <TeamLogo logo={view.logo256} name={team.name} tag={team.tag} size="lg" />
          <div className="team-head__text">
            <p className="team-head__name">
              {team.name} <span className="team-head__tag">[{team.tag}]</span>
              {team.disbandedAt > 0 && <span className="tag tag--banned team-head__badge">{t('tm.disbanded')}</span>}
            </p>
            <p className="row__meta">
              {t('tm.team.founded').replace(
                '{date}',
                new Date(team.createdAt * 1000).toLocaleDateString(undefined, { day: 'numeric', month: 'short', year: 'numeric' }),
              )}
              {view.viewer.role && YOU_ARE_INLINE_KEYS[view.viewer.role] ? ` · ${t(YOU_ARE_INLINE_KEYS[view.viewer.role])}` : ''}
            </p>
            {!view.viewer.role && !team.disbandedAt && (
              <div className="team-head__tools">
                {view.viewer.pendingRequestId ? (
                  <Button disabled={busy} onClick={() => void run(() => bridge.invoke('team/request-cancel', { requestId: view.viewer.pendingRequestId! }))}>
                    {t('tm.team.withdrawRequest')}
                  </Button>
                ) : (
                  <Button
                    variant="primary"
                    disabled={busy || !view.viewer.canRequest}
                    title={view.viewer.reasons.join(' ') || undefined}
                    onClick={() => void run(() => bridge.invoke('team/request-create', { teamId: team.teamId }))}
                  >
                    {t('tm.dir.request')}
                  </Button>
                )}
                {!view.viewer.canRequest && !view.viewer.pendingRequestId && view.viewer.reasons.length > 0 && (
                  <span className="row__meta">{view.viewer.reasons[0]}</span>
                )}
                {view.viewer.pendingRequestId && <span className="row__meta">{t('tm.team.requestWaiting')}</span>}
              </div>
            )}
          </div>
        </div>
      </Panel>
      <Panel title={t('tm.team.roster')}>
        <TeamRoster
          members={view.members}
          viewerRole={view.viewer.role}
          viewerSteamId={mySteamId}
          maxMembers={view.maxMembers}
          maxManagers={2}
          busy={busy}
        />
      </Panel>
    </>
  );
}
