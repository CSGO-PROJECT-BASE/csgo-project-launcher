import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import { createPortal } from 'react-dom';

import { Avatar } from './Avatar';
import { Button } from './Button';
import { Presence } from './Presence';
import { bridge } from '../bridge/bridge';
import { useFriends, useTeamFeatures, useTeamHome } from '../bridge/useBridge';
import type { BridgeStatus, PartyView, PlayerMatch } from '../bridge/types';
import { useT } from '../i18n/i18n';
import { useMajorMatchRead } from '../useMajorMatchRead';
import './PartyInviteDialog.css';

/**
 * The Invite window, opened from the Party card.
 *
 * Three ways to fill the party, top to bottom:
 *
 *   1. A search over EVERY registered player, by username or Steam id -- the
 *      same friends/search the Friends page uses to add people. You do not
 *      have to be friends with somebody to invite them; the host has never
 *      checked that, only the old buttons lived on friends' rows.
 *   2. Your team, for League (the 5v5 team mode): one button
 *      invites every teammate who is not already in the party or invited,
 *      and each teammate also has their own Invite button for picking. Only
 *      drawn while the host's team-mode gate is open for this account.
 *   3. Your friends, online first, while the search box is empty.
 *
 * The host re-checks everything on every invite (five at most,
 * not already in a party), so a refusal comes back as the host's own sentence
 * and is shown as it is.
 */

const PARTY_MAX = 5;
const SEARCH_DELAY_MS = 300;

interface PartyInviteDialogProps {
  status: BridgeStatus;
  party: PartyView | null;
  /** Adopts the party snapshot each invite answers with. */
  onParty: (next: PartyView) => void;
  onClose: () => void;
}

type RowState = 'invite' | 'invited' | 'inParty' | 'busy';

// The window for inviting players to your party.
export function PartyInviteDialog({ status, party, onParty, onClose }: PartyInviteDialogProps) {
  const t = useT();
  const tRef = useRef(t);
  tRef.current = t;

  const { roster } = useFriends(status);
  const { teamMode } = useTeamFeatures(status);
  const { home: teamHome } = useTeamHome(status, teamMode === true);
  // Names the Major only while the team's Major match is open (24 Dec 2026,
  // review round 2): that is when the five are being gathered, before the
  // Major card can even be picked. Otherwise the normal 5v5 team rule.
  const majorMatchOpen = useMajorMatchRead(status, teamMode === true).open === true;

  const [query, setQuery] = useState('');
  const [results, setResults] = useState<PlayerMatch[] | null>(null);
  const [searching, setSearching] = useState(false);
  const [searchError, setSearchError] = useState<string | null>(null);
  const [busyIds, setBusyIds] = useState<Set<string>>(() => new Set());
  // Invites sent from this window, so a row says "Invited" the moment the
  // host agrees rather than on the next party poll.
  const [invitedHere, setInvitedHere] = useState<Set<string>>(() => new Set());
  const [notice, setNotice] = useState<{ text: string; tone: 'ok' | 'warning' } | null>(null);
  const [teamBusy, setTeamBusy] = useState(false);

  const inputRef = useRef<HTMLInputElement>(null);
  useEffect(() => {
    inputRef.current?.focus();
  }, []);

  // Escape closes, like every other window in the launcher.
  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === 'Escape') onClose();
    };
    document.addEventListener('keydown', onKeyDown);
    return () => document.removeEventListener('keydown', onKeyDown);
  }, [onClose]);

  const members = party?.inParty ? party.members : [];
  const memberIds = useMemo(() => new Set(members.map((member) => member.steamId)), [members]);
  const sentIds = useMemo(
    () => new Set([...(party?.sent ?? []).map((sent) => sent.steamId), ...invitedHere]),
    [party?.sent, invitedHere],
  );
  // Solo still counts as one place taken: the host makes the party around you
  // on the first invite.
  const taken = Math.max(1, members.length);
  const full = taken >= PARTY_MAX;
  const selfId =
    roster?.steamId ?? members.find((member) => member.you)?.steamId ?? '';
  const friendIds = useMemo(
    () => new Set((roster?.friends ?? []).map((friend) => friend.steamId)),
    [roster?.friends],
  );

  // ---- search ------------------------------------------------------------
  // Debounced, and only from two characters up: one letter matches half the
  // player base and says nothing. A pasted Steam id is long enough anyway.
  const trimmed = query.trim();
  useEffect(() => {
    if (trimmed.length < 2) {
      setResults(null);
      setSearching(false);
      setSearchError(null);
      return;
    }
    let cancelled = false;
    setSearching(true);
    const timer = window.setTimeout(() => {
      bridge
        .invoke('friends/search', { query: trimmed })
        .then((answer) => {
          if (cancelled) return;
          setResults(answer.players);
          setSearchError(null);
        })
        .catch((reason: unknown) => {
          if (cancelled) return;
          setResults([]);
          setSearchError(reason instanceof Error ? reason.message : String(reason));
        })
        .finally(() => {
          if (!cancelled) setSearching(false);
        });
    }, SEARCH_DELAY_MS);
    return () => {
      cancelled = true;
      window.clearTimeout(timer);
    };
  }, [trimmed]);

  // ---- inviting ----------------------------------------------------------
  const rowState = (steamId: string): RowState => {
    if (busyIds.has(steamId)) return 'busy';
    if (memberIds.has(steamId)) return 'inParty';
    if (sentIds.has(steamId)) return 'invited';
    return 'invite';
  };

  const setBusy = (steamId: string, on: boolean) =>
    setBusyIds((previous) => {
      const next = new Set(previous);
      if (on) next.add(steamId);
      else next.delete(steamId);
      return next;
    });

  /** One invite. Resolves true when the host accepted it. */
  const sendInvite = useCallback(
    async (steamId: string): Promise<{ ok: true } | { ok: false; message: string }> => {
      try {
        const next = await bridge.invoke('party/invite', { steamId });
        onParty(next);
        setInvitedHere((previous) => new Set(previous).add(steamId));
        return { ok: true };
      } catch (reason: unknown) {
        return { ok: false, message: reason instanceof Error ? reason.message : String(reason) };
      }
    },
    [onParty],
  );

  const inviteOne = useCallback(
    (steamId: string, name: string) => {
      setBusy(steamId, true);
      setNotice(null);
      sendInvite(steamId)
        .then((answer) => {
          setNotice(
            answer.ok
              ? { text: tRef.current('ply.invite.sent').replace('{name}', name || steamId), tone: 'ok' }
              : { text: answer.message, tone: 'warning' },
          );
        })
        .finally(() => setBusy(steamId, false));
    },
    [sendInvite],
  );

  // ---- team (League) ------------------------------------------
  const team = teamMode && teamHome?.team ? teamHome.team : null;
  const teammates = useMemo(
    () => (team && teamHome ? teamHome.members.filter((member) => member.steamId !== selfId) : []),
    [team, teamHome, selfId],
  );
  const teamToInvite = teammates.filter(
    (member) => !memberIds.has(member.steamId) && !sentIds.has(member.steamId),
  );
  const freePlaces = PARTY_MAX - taken;
  // People in the party who are not on your team: League will not
  // take them, and the Play page refuses with the same sentence.
  const outsiders = team
    ? members.filter(
        (member) => !member.you && !teamHome?.members.some((mate) => mate.steamId === member.steamId),
      )
    : [];

  // Invites the whole team, one after the other.
  const inviteTeam = useCallback(async () => {
    setTeamBusy(true);
    setNotice(null);
    let sent = 0;
    const problems: string[] = [];
    // One at a time: each answer is the new party, and the host is the one
    // counting places. Sending them together would race that count.
    for (const mate of teamToInvite) {
      setBusy(mate.steamId, true);
      const answer = await sendInvite(mate.steamId);
      setBusy(mate.steamId, false);
      if (answer.ok) sent += 1;
      else problems.push(`${mate.name || mate.steamId}: ${answer.message}`);
    }
    setTeamBusy(false);
    const done =
      sent === 0
        ? ''
        : tRef.current(sent === 1 ? 'ply.invite.team.sentOne' : 'ply.invite.team.sentOther').replace(
            '{n}',
            String(sent),
          );
    setNotice({
      text: [done, ...problems].filter(Boolean).join(' '),
      tone: problems.length > 0 ? 'warning' : 'ok',
    });
  }, [teamToInvite, sendInvite]);

  // ---- friends, online first --------------------------------------------
  const friends = useMemo(() => {
    const list = [...(roster?.friends ?? [])];
    list.sort((a, b) => Number(b.online) - Number(a.online) || a.persona.localeCompare(b.persona));
    return list;
  }, [roster?.friends]);

  const inviteButton = (steamId: string, name: string) => {
    const state = rowState(steamId);
    if (state === 'inParty') return <span className="invite__tag">{t('ply.invite.inParty')}</span>;
    if (state === 'invited') return <span className="invite__tag invite__tag--sent">{t('ply.invite.invited')}</span>;
    return (
      <Button
        variant="primary"
        disabled={state === 'busy' || full || teamBusy}
        title={full ? t('ply.invite.full') : undefined}
        onClick={() => inviteOne(steamId, name)}
      >
        {t('ply.invite.button')}
      </Button>
    );
  };

  const showingSearch = trimmed.length >= 2;
  const shownResults = (results ?? []).filter((player) => player.steamId !== selfId);

  return createPortal(
    <div
      className="invite-modal"
      role="dialog"
      aria-modal="true"
      aria-label={t('ply.invite.title')}
      onMouseDown={(event) => {
        // A press on the dimmed backdrop closes; a press inside the card does not.
        if (event.target === event.currentTarget) onClose();
      }}
    >
      <div className="invite-modal__card">
        <header className="invite__head">
          <div>
            <h3 className="invite__title">{t('ply.invite.title')}</h3>
            <p className="invite__places">
              {t('ply.invite.places').replace('{n}', String(taken)).replace('{max}', String(PARTY_MAX))}
            </p>
          </div>
          <button type="button" className="invite__close" aria-label={t('ply.invite.close')} onClick={onClose}>
            <svg viewBox="0 0 16 16" width="16" height="16" aria-hidden="true">
              <path d="M3.5 3.5l9 9M12.5 3.5l-9 9" stroke="currentColor" strokeWidth="1.6" strokeLinecap="round" />
            </svg>
          </button>
        </header>

        <input
          ref={inputRef}
          className="field invite__search"
          type="search"
          value={query}
          placeholder={t('ply.invite.searchPlaceholder')}
          onChange={(event) => setQuery(event.target.value)}
          spellCheck={false}
          autoComplete="off"
        />

        {full && <p className="notice notice--warning invite__notice">{t('ply.invite.full')}</p>}

        <div className="invite__body">
          {showingSearch ? (
            <section className="invite__section">
              <p className="overline invite__section-title">{t('ply.invite.results')}</p>
              {searching && results === null ? (
                <p className="invite__empty">{t('ply.invite.searching')}</p>
              ) : searchError ? (
                <p className="invite__empty">{searchError}</p>
              ) : shownResults.length === 0 ? (
                <p className="invite__empty">{t('ply.invite.noResults')}</p>
              ) : (
                <ul className="invite__list">
                  {shownResults.map((player) => (
                    <li className="invite__row" key={player.steamId}>
                      <Avatar steamId={player.steamId} persona={player.persona} size="sm" />
                      <span className="invite__who">
                        <span className="invite__name">{player.persona || player.steamId}</span>
                        {friendIds.has(player.steamId) && (
                          <span className="invite__meta">{t('ply.invite.friendTag')}</span>
                        )}
                      </span>
                      {inviteButton(player.steamId, player.persona)}
                    </li>
                  ))}
                </ul>
              )}
            </section>
          ) : (
            <>
              {team && (
                <section className="invite__section invite__section--team">
                  <div className="invite__team-head">
                    <div className="invite__team-text">
                      <p className="overline invite__section-title">{t(majorMatchOpen ? 'ply.invite.team.title' : 'ply.invite.team.title5v5')}</p>
                      <p className="invite__team-name">{team.name}</p>
                    </div>
                    <Button
                      variant="primary"
                      disabled={teamBusy || full || teamToInvite.length === 0}
                      onClick={() => {
                        void inviteTeam();
                      }}
                    >
                      {t('ply.invite.team.button')}
                    </Button>
                  </div>
                  <p className="invite__team-detail">
                    {t(majorMatchOpen ? 'ply.invite.team.detail' : 'ply.invite.team.detail5v5').replace('{team}', team.name)}
                  </p>
                  {teammates.length > 0 && teamToInvite.length === 0 && (
                    <p className="invite__team-detail">{t('ply.invite.team.allDone')}</p>
                  )}
                  {teamToInvite.length > freePlaces && freePlaces > 0 && (
                    <p className="invite__team-detail">
                      {t('ply.invite.team.extra').replace('{n}', String(freePlaces))}
                    </p>
                  )}
                  {outsiders.length > 0 && (
                    <p className="invite__team-detail invite__team-detail--warning">
                      {t(outsiders.length === 1 ? 'ply.league.outsider.one' : 'ply.league.outsider.other')
                        .replace('{team}', team.name)
                        .replace('{names}', outsiders.map((member) => member.persona || member.steamId).join(', '))}
                    </p>
                  )}
                  {teammates.length === 0 ? (
                    <p className="invite__empty">{t('ply.invite.team.alone')}</p>
                  ) : (
                    <ul className="invite__list">
                      {teammates.map((mate) => (
                        <li className="invite__row" key={mate.steamId}>
                          <Avatar steamId={mate.steamId} persona={mate.name} size="sm" />
                          <span className="invite__who">
                            <span className="invite__name">{mate.name || mate.steamId}</span>
                          </span>
                          {inviteButton(mate.steamId, mate.name)}
                        </li>
                      ))}
                    </ul>
                  )}
                </section>
              )}

              <section className="invite__section">
                <p className="overline invite__section-title">{t('ply.invite.friends')}</p>
                {friends.length === 0 ? (
                  <p className="invite__empty">{t('ply.invite.noFriends')}</p>
                ) : (
                  <ul className="invite__list">
                    {friends.map((friend) => (
                      <li className="invite__row" key={friend.steamId}>
                        <Avatar steamId={friend.steamId} persona={friend.persona} size="sm" />
                        <span className="invite__who">
                          <span className="invite__name">{friend.persona || friend.steamId}</span>
                          <Presence label={friend.presence} />
                        </span>
                        {inviteButton(friend.steamId, friend.persona)}
                      </li>
                    ))}
                  </ul>
                )}
              </section>
            </>
          )}
        </div>

        {notice && (
          <p className={`notice invite__notice ${notice.tone === 'ok' ? 'notice--positive' : 'notice--warning'}`}>
            {notice.text}
          </p>
        )}
      </div>
    </div>,
    document.body,
  );
}
