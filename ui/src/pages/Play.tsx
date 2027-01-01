// The Play page: queues, party, tabs, recent matches.

import { useCallback, useEffect, useRef, useState } from 'react';

import { Panel } from '../components/Panel';
import { Button } from '../components/Button';
import { bridge } from '../bridge/bridge';
import { MatchRow } from '../components/MatchRow';
import {
  BellIcon,
  CommunityStrip,
  ConnectionLine,
  OtherQueues,
  QueuePicker,
  SearchBanner,
} from '../components/QueueCards';
import type { QueueCounts, QueueMode } from '../components/QueueCards';
import { LookingForGroup } from '../components/LookingForGroup';
import { BonusBar } from '../components/BonusBar';
import { useSecondTick } from '../useSecondTick';
import { READ_RETRY_MS, useEloProfile, useMatchmaking, useParty, useRecentMatches, useTeamFeatures, useTeamHome } from '../bridge/useBridge';
import { modeProgress } from '../rankProgress';
import type { BridgeStatus, MatchmakingState, TeamHome } from '../bridge/types';
import { majorPick } from '../majorPick';
import { useMajorMatchRead } from '../useMajorMatchRead';
import type { PageId } from '../components/Sidebar';
import { Rankings } from './Rankings';
import { Rewards } from './Rewards';
import { ServerList } from './ServerList';
import { Veto } from './Veto';
import { WhileYouWait } from '../components/WhileYouWait';
import { PLAY_AGAIN_KEY, PLAY_AGAIN_SECONDS, firstMatchStep } from '../components/FirstMatches';
import { TooManyItemsDialog, checkGameItemLimit, type GameItemLimit } from '../components/TooManyItemsDialog';
import { MapBand } from '../components/MapBand';
import { SmoothPlayersTip } from '../components/SmoothPlayersTip';
import { mapImageUrl } from '../assets';
import { WeeklyCup } from './WeeklyCup';
import { useProfileNav } from './profileNav';
import { errorText, explainLaunchError, offerLaunchHelp } from '../launchErrors';
import { useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import './Play.css';

interface PlayProps {
  status: BridgeStatus;
  /** Where "Open Settings" goes when the game path is missing. */
  onNavigate?: (page: PageId) => void;
}

/**
 * Ported from GraphicalClient::draw_lobby_body -- the Lobby tab.
 *
 * The matchmaking card is the primary action of the whole client, so it gets
 * the most room and the only accent-filled button on the page; everything else
 * is deliberately quieter so it reads first. That hierarchy is the GDI page's,
 * not a redesign.
 *
 * The coordinator owns every fact here. This page sends an intent and renders
 * the snapshot that comes back -- it never decides that a search started or
 * that a queue has ten players. The veto screen and Rankings are separate tabs,
 * rendered by Veto.tsx and Rankings.tsx.
 */

/*
 * The queue clock lives in components/QueueCards.tsx since 15 Nov 2026: the
 * searching banner draws it. Only those few characters redraw each second,
 * never the whole page (the 7 Oct 2026 rule).
 */

/** The words on the "still searching?" button, with the seconds left. */
function ConfirmLabel({ endsAt, offset }: { endsAt: number; offset: number }) {
  const t = useT();
  const now = useSecondTick(true) + offset;
  return (
    <>
      {endsAt > now
        ? t('ply.confirm.stillSeconds').replace('{n}', String(endsAt - now))
        : t('ply.confirm.still')}
    </>
  );
}

type PlayTab = 'lobby' | 'veto' | 'servers' | 'cup' | 'rankings' | 'rewards';

/**
 * The tab strip's own words, as catalog keys translated at render time.
 */
const TAB_LABELS: Record<PlayTab, MessageKey> = {
  lobby: 'nav.lobby',
  veto: 'ply.tab.veto',
  servers: 'ply.tab.servers',
  cup: 'cup.tab',
  rankings: 'ply.tab.rankings',
  rewards: 'ply.tab.rewards',
};

export function Play({ status, onNavigate }: PlayProps) {
  const t = useT();
  const { mm, error, apply } = useMatchmaking(status);
  const { history, error: historyError } = useRecentMatches(status);
  // The next rank bar beside FIND MATCH (23 Dec 2026), for the queue picked.
  const { elo } = useEloProfile(status);

  /*
   * The party, for who may press the button.
   *
   * A party queues as one group and only its leader can start the search
   * (the host refuses anyone else with "Only the party leader can start
   * matchmaking"). A member used to be shown the same FIND MATCH as
   * everybody else and learn that from the refusal -- and, when the leader
   * WAS searching, saw nothing here that said so unless their own snapshot
   * happened to be in the queue. So a member sees the leader's name and the
   * party's queue state instead of a button that cannot work.
   */
  const { party } = useParty(status);
  const inParty = party?.inParty === true;
  const partyMember = inParty && party?.isLeader !== true;
  const partyLeaderName =
    party?.members.find((member) => member.leader)?.persona ?? t('ply.theLeader');
  const partySearching = party?.searching === true;

  /*
   * Whether a game path is configured at all.
   *
   * Players were queueing with CSGO Project.exe unset, getting matched, and
   * only discovering the gap at CONNECT -- with nine other people waiting on
   * them. The launcher refuses `mm/search` in that state (matchmaking_commands.cpp,
   * kMatchmakingIntents), and that refusal is the rule; this is the page
   * saying so BEFORE the press, with a button that goes where the fix is.
   *
   * `null` until the launcher has answered: the button is not disabled on a
   * guess. Re-read on every mount, which is every visit to this page --
   * Settings is a different page, so a path saved there is seen on the way
   * back. Only emptiness is checked here; whether the file exists is the
   * launcher's call, made on the press.
   */
  const [gamePathSet, setGamePathSet] = useState<boolean | null>(null);
  useEffect(() => {
    if (status !== 'ready') return;
    let cancelled = false;
    bridge
      .invoke('settings/get')
      .then((settings) => {
        if (!cancelled) setGamePathSet(settings.executablePath.trim().length > 0);
      })
      .catch(() => {
        // Unknown is not "unset": the launcher still decides on the press.
        if (!cancelled) setGamePathSet(null);
      });
    return () => {
      cancelled = true;
    };
  }, [status]);

  /*
   * Whether the player has chosen a username, and who they are.
   *
   * The username is what the game server forces as the in-game name for the
   * whole match, so the launcher refuses `mm/search` (and creating or joining
   * a party) while the player is still going by their Steam persona -- see
   * kMatchmakingIntents in matchmaking_commands.cpp. Same shape as the game-path
   * check above: `null` until answered, re-read on every visit, and the
   * launcher's refusal on the press is still the rule.
   */
  const [usernameSet, setUsernameSet] = useState<boolean | null>(null);
  const [ownSteamId, setOwnSteamId] = useState('');
  useEffect(() => {
    if (status !== 'ready') return;
    let cancelled = false;
    const read = () => {
      bridge
        .invoke('auth/state')
        .then((auth) => {
          if (cancelled) return;
          setUsernameSet(auth.signedIn ? auth.usernameSet === true : null);
          setOwnSteamId(auth.steamId);
        })
        .catch(() => {
          if (!cancelled) setUsernameSet(null);
        });
    };
    read();
    // 10 Oct 2026: read again whenever the launcher says the sign-in or the
    // connection changed. It used to be read once per visit, so a name that
    // arrived from the community server a few seconds after the page opened
    // left "Set a username" showing for a player who already had one.
    const stopAuth = bridge.on('auth.changed', read);
    const stopStatus = bridge.on('client.status-changed', read);
    return () => {
      cancelled = true;
      stopAuth();
      stopStatus();
    };
  }, [status]);
  const { openProfile } = useProfileNav();

  const [tab, setTab] = useState<PlayTab>('lobby');
  // The GDI client switches to the veto tab itself the moment a lobby forms,
  // because that is the only screen that matters then. Same rule here -- and
  // only on the transition, so someone who deliberately went back to Lobby is
  // not yanked away again on the next poll.
  const lobbyLive = mm?.lobbyLive === true;
  const [wasLive, setWasLive] = useState(false);
  // The last lobby's obituary: the host's sentence, and whether it is bad
  // news. Held together in one piece of state so the two can never disagree
  // about which match they describe.
  const [ended, setEnded] = useState<{ reason: string; ok: boolean; code?: string; days?: number } | null>(null);
  useEffect(() => {
    if (lobbyLive && !wasLive) {
      setTab('veto');
      // A new lobby clears the last one's obituary. Otherwise the notice from
      // a match that was called off sits above the veto for the NEXT one.
      setEnded(null);
    }
    // The lobby went away under the veto screen.
    //
    // The host erases a cancelled lobby, so the phase simply drops back to
    // idle or searching and Veto.tsx falls through to its "waiting for match"
    // state. Correct, and not enough: somebody who was two bans into a veto is
    // left looking at an empty panel on a tab that no longer has anything on
    // it, with no idea whether their match was cancelled or their launcher
    // lost the connection. So the tab strip goes back to Lobby -- which is
    // where the queue they have been put back into actually is -- and the
    // reason is carried out with them.
    //
    // `lobbyLive` is exactly the right signal: it stays true through
    // veto, changing_map, complete AND failed, so it does not go false when a
    // match merely finishes badly. It goes false when the lobby is gone.
    if (!lobbyLive && wasLive) {
      setTab('lobby');
      setEnded({
        // Empty means the host gave no reason; the fallback wording is
        // chosen at render time, in the player's language.
        reason: mm?.lobbyEndedReason?.trim() || '',
        // A finished match is the ordinary end of a lobby, and by far the most
        // common one. Only the host knows which this was -- the launcher sees
        // the same "no lobby any more" either way.
        ok: mm?.lobbyEndedOk === true,
        // Their game crashed and it was let off: said in their language.
        code: mm?.lobbyEndedCode ?? '',
        days: mm?.lobbyEndedDays ?? 0,
      });
    }
    if (lobbyLive !== wasLive) setWasLive(lobbyLive);
  }, [lobbyLive, wasLive, mm?.lobbyEndedReason, mm?.lobbyEndedOk, mm?.lobbyEndedCode, mm?.lobbyEndedDays]);

  const [busy, setBusy] = useState(false);
  const [notice, setNotice] = useState<string | null>(null);
  // Over the game's item limit: the pop-up saying so, instead of a search.
  const [itemLimit, setItemLimit] = useState<GameItemLimit | null>(null);

  /*
   * The Major match card (24 Dec 2026; it was the League queue).
   * The old team-vs-team League is no longer a mode: the new League is
   * counted from normal 5v5. What is left of the team queue is the Major:
   * the card is drawn only while the player's team has a Major match open
   * (team/major-state), or while that search runs, and sends the same search
   * with team=1 as before (the "league" queue inside the code and team_match
   * on the servers keep their names, so versions still fit together).
   * The host checks the roster on the press (exactly five active members of
   * ONE team -- yours -- the leader among them); the reasons shown here are
   * the same ones it would refuse with, read from team/home and checked
   * against the party here so the button explains itself before the press.
   */
  // Which mode FIND MATCH searches for. Remembered on this PC only, so the
  // player's last choice is waiting for them next time; a storage failure
  // (private profile, blocked storage) simply falls back to competitive.
  const [playMode, setPlayModeState] = useState<'competitive' | 'wingman'>(() => {
    try {
      return window.localStorage.getItem('cs.playMode') === 'wingman' ? 'wingman' : 'competitive';
    } catch {
      return 'competitive';
    }
  });
  const setPlayMode = (next: 'competitive' | 'wingman') => {
    setPlayModeState(next);
    try {
      window.localStorage.setItem('cs.playMode', next);
    } catch {
      // Remembering the choice is a convenience, not a requirement.
    }
  };
  // Every read that decides the Major pick (24 Dec 2026, review rounds 1
  // and 2) tells a real "no" from "could not be read", keeps its last good
  // answer and is asked again every READ_RETRY_MS: team/features here,
  // team/home just below, team/major-state (useMajorMatchRead) and the party
  // (useParty). majorPick.ts turns "not known" into a refusal, never 5v5.
  const { features: teamFeatures, unreadable: teamFeaturesUnreadable } = useTeamFeatures(status);
  const teamModeRead: boolean | null =
    teamFeatures === null || (teamFeaturesUnreadable && teamFeatures.teamMode !== true) ? null : teamFeatures.teamMode === true;
  const teamMode = teamModeRead === true;
  const { home: teamHomeNow, error: teamHomeError, refresh: refreshTeamHome } = useTeamHome(status, teamModeRead !== false);
  const [teamHomeKept, setTeamHomeKept] = useState<TeamHome | null>(null);
  useEffect(() => {
    if (teamHomeNow) setTeamHomeKept(teamHomeNow);
  }, [teamHomeNow]);
  useEffect(() => {
    if (!teamHomeError) return;
    // Every READ_RETRY_MS while it keeps failing (the same error text twice
    // would not run this effect again).
    const retry = window.setInterval(refreshTeamHome, READ_RETRY_MS);
    return () => window.clearInterval(retry);
  }, [teamHomeError, refreshTeamHome]);
  const teamHome = teamHomeNow ?? (teamHomeError || teamModeRead === null ? teamHomeKept : null);
  const majorRead = useMajorMatchRead(status, teamModeRead !== false);
  const partySize = party?.members.length ?? (inParty ? 0 : 1);
  const teamQueueReasons: string[] = [];
  if (teamMode && teamHome) {
    if (!teamHome.team) teamQueueReasons.push(t('ply.league.noTeam'));
    else {
      for (const reason of teamHome.queue?.reasons ?? []) teamQueueReasons.push(reason);
      if (partySize !== 5)
        teamQueueReasons.push(
          t('ply.league.needFive').replace('{team}', teamHome.team.name).replace('{n}', String(partySize)),
        );
      else {
        // Every party member must be an active member of YOUR team: the
        // host refuses otherwise, and this names who before the press.
        const rosterIds = new Set(teamHome.members.map((member) => member.steamId));
        const outsiders = (party?.members ?? []).filter((member) => !rosterIds.has(member.steamId));
        if (outsiders.length > 0) {
          teamQueueReasons.push(
            t(outsiders.length === 1 ? 'ply.league.outsider.one' : 'ply.league.outsider.other')
              .replace('{team}', teamHome.team.name)
              .replace('{names}', outsiders.map((member) => member.persona || member.steamId).join(', ')),
          );
        }
      }
    }
  }

  /*
   * The queue the cards have picked (15 Nov 2026). The Major match card is
   * picked on its own like the other two, but only for this visit: whether
   * the party can play it changes as people join and leave, so it is not
   * remembered on the PC the way Competitive or Wingman is.
   * 24 Dec 2026 (review): a Major pick is never swapped for 5v5 on its own.
   * While it cannot be played (not read yet, a read failed, party not ready)
   * FIND MATCH refuses and says why; only a good read saying the match is
   * closed drops the pick, and then the page says so (majorPick.ts).
   */
  const [leaguePicked, setLeaguePicked] = useState(false);
  const [majorPickDropped, setMajorPickDropped] = useState(false);
  const major = majorPick({
    teamMode: teamModeRead,
    partyKnown: party !== null,
    hasTeam: teamHome ? teamHome.team != null : null,
    major: majorRead,
    teamSearchRunning: mm?.teamQueue === true,
    picked: leaguePicked,
    reasons: teamQueueReasons,
  });
  useEffect(() => {
    if (major.dropPick) {
      setLeaguePicked(false);
      setMajorPickDropped(true);
    }
  }, [major.dropPick]);
  const leagueShown = major.cardShown;
  const teamQueueAllowed = leagueShown && teamHome?.team != null && teamQueueReasons.length === 0 && majorRead.open === true;
  const pickedMode: QueueMode =
    leaguePicked && major.mode === 'league'
      ? 'league'
      : mm?.wingmanEnabled && playMode === 'wingman'
        ? 'wingman'
        : 'competitive';
  const majorBlockText =
    pickedMode !== 'league' || major.findBlock === null
      ? ''
      : major.findBlock === 'reasons'
        ? t('ply.major.cannotYet').replace('{reason}', teamQueueReasons[0] ?? '')
        : major.findBlock === 'closed'
          ? t('ply.major.closedPick')
          : t('ply.major.unknown');
  const pickQueue = (mode: QueueMode) => {
    setMajorPickDropped(false);
    if (mode === 'league') {
      setLeaguePicked(true);
      return;
    }
    setLeaguePicked(false);
    setPlayMode(mode);
  };

  const searching = mm?.searching === true;
  const confirmPending = mm?.confirmPending === true;
  // A full roster was found and everybody is being asked to accept. The prompt
  // itself is AcceptMatchPopup, mounted at shell level -- this page only has to
  // stop offering a search while one is up.
  const readyCheck = mm?.readyCheck === true;
  // The veto's turn deadline is server-owned and ticks down on screen, so the
  // clock has to run for a live lobby as well as for a queue.
  // On the host's clock (mm.clockOffset): every deadline and start time in the
  // snapshot is the host's, and a PC whose clock is set by hand can be minutes
  // out. The veto turn, the connect window, the "still searching?" prompt and
  // the queue time all count from this.
  // 7 Oct 2026: this clock now only runs on the Veto tab, which is the one
  // place the page itself needs it. The Lobby tab's two clocks are their own
  // small pieces (the queue clock in QueueCards.tsx and ConfirmLabel above).
  const now =
    useSecondTick(tab === 'veto' && (searching || confirmPending || readyCheck || mm?.lobbyLive === true)) +
    (mm?.clockOffset ?? 0);

  /*
   * When the queue was joined, FROM THE LAUNCHER.
   *
   * This page used to stamp it: a piece of component state set the first time
   * `searching` went true. Component state dies with the component, and this
   * page unmounts the moment somebody clicks Inventory -- so coming back
   * restarted a twenty-minute queue at 0:00. The timer was measuring how long
   * the player had been looking at the lobby.
   *
   * The launcher owns it now (mm.searchStartedAt): it holds the queue, so it
   * is the thing that knows when the queue began, and it keeps the value
   * across a relaunch as well as across a navigation. 0 means not searching,
   * which is the same thing `searching` says -- so the queue clock is only ever
   * asked for a real origin.
   */
  const searchStartedAt = mm?.searchStartedAt && mm.searchStartedAt > 0 ? mm.searchStartedAt : null;

  /*
   * The typical wait for the mode this player is looking at: the one they are
   * searching in, or the one picked above FIND MATCH. The host sends -1 when
   * fewer than three searches found a match in the last hour, and then the
   * line is left out rather than guessed.
   */
  /** Which queue a running search is in: the mode row shows only this one. */
  const searchingMode: 'competitive' | 'wingman' | 'league' = mm?.teamQueue
    ? 'league'
    : mm?.mode === 'wingman'
      ? 'wingman'
      : 'competitive';

  const waitMode: 'competitive' | 'wingman' = searching
    ? mm?.mode === 'wingman'
      ? 'wingman'
      : 'competitive'
    : pickedMode === 'wingman'
      ? 'wingman'
      : 'competitive';
  const waitWords = (seconds: number) =>
    seconds < 0
      ? null
      : seconds < 60
        ? t('play.underAMinute')
        : `${Math.round(seconds / 60)} ${t('play.minutesShort')}`;
  // Each card carries its own queue's typical wait (15 Nov 2026).
  const waitTextByMode = {
    competitive: waitWords(mm?.typicalWait ?? -1),
    wingman: waitWords(mm?.typicalWaitWingman ?? -1),
  };

  /*
   * Players searching per queue, for the cards. The host sends one total
   * (playersSearching, every group in the queue), the Wingman players, and
   * the League teams; Competitive is what is left once those are
   * taken out -- a league team is five players. Same sum the fill-up alert
   * uses in web_view_host_matchmaking_poll.cpp.
   */
  const wingmanCount = Math.max(0, mm?.wingmanSearching ?? 0);
  const teamCount = Math.max(0, mm?.teamsSearching ?? 0);
  const queueCounts: QueueCounts = {
    competitive: Math.max(0, (mm?.playersSearching ?? 0) - wingmanCount - 5 * teamCount),
    wingman: wingmanCount,
    teams: teamCount,
  };

  /*
   * "Tell me when it fills up". The launcher does the watching (so it works
   * with this page closed) and switches it off once it has fired; this only
   * turns it on or off and shows which. The local copy makes the press show
   * at once instead of on the next snapshot.
   */
  /*
   * Connection quality before searching: the launcher pings every game
   * server (three quick server queries each) when this page opens and every
   * two minutes while it stays open and nobody is in a match. Shown only once
   * there is an answer; the launcher keeps each answer for 30 seconds.
   */
  const [ping, setPing] = useState<{ known: boolean; bestMs: number; lossPercent: number } | null>(null);
  const inMatchNow = mm?.lobbyLive === true || mm?.readyCheck === true;
  // The server list arrives with the first snapshot; check again once it has.
  const haveServers = (mm?.serversTotal ?? 0) > 0;
  useEffect(() => {
    if (status !== 'ready' || inMatchNow || !haveServers) return;
    let cancelled = false;
    const check = () => {
      bridge
        .invoke('mm/ping')
        .then((result) => {
          if (cancelled) return;
          setPing(result);
        })
        .catch(() => undefined);
    };
    check();
    // Not while the page is hidden behind a game (10 Nov 2026 sweep): nobody
    // sees the answer, and pinging every server mid-game is wasted traffic.
    const timer = window.setInterval(() => {
      if (document.visibilityState !== 'hidden') check();
    }, 120000);
    return () => {
      cancelled = true;
      window.clearInterval(timer);
    };
  }, [status, inMatchNow, haveServers]);
  const [fillAlert, setFillAlert] = useState<'competitive' | 'wingman' | 'off'>('off');
  // Follows every fresh snapshot, not only a change of mm.fillAlert: the
  // launcher switches the alert off itself once it fires, and a snapshot
  // that said "off" before the button was pressed and "off" again after it
  // fired never changes that one field, which left the button stuck on
  // "Stop watching".
  useEffect(() => {
    if (mm) setFillAlert(mm.fillAlert ?? 'off');
  }, [mm]);
  const setFillAlertMode = (mode: 'competitive' | 'wingman' | 'off') => {
    setFillAlert(mode);
    bridge
      .invoke('mm/fill-alert', { mode })
      .then((result) => setFillAlert(result.fillAlert))
      .catch(() => setFillAlert('off'));
  };

  /*
   * When the connect window opened, FROM THE HOST.
   *
   * Same lesson as the queue clock above, learnt twice. This page used to
   * stamp the instant CONNECT appeared into component state -- so navigating
   * to Inventory and back, closing the game, or relaunching the launcher all
   * handed the player a fresh five minutes on a deadline the game server had
   * already been counting down. The lobby record on the host is what serves
   * the CONNECT button and it outlives every view of it, so it is what carries
   * the window's origin (mm.serverReadyAt). 0 means the veto has not resolved.
   */
  const serverReadyAt =
    mm?.serverReadyAt && mm.serverReadyAt > 0 ? mm.serverReadyAt : null;

  const autoSearch = useRef(false);
  // Sends the answer.
  const send = useCallback(
    (command: 'mm/search' | 'mm/search-team' | 'mm/search-wingman' | 'mm/cancel' | 'mm/confirm') => {
      const fromPlayAgain = autoSearch.current;
      autoSearch.current = false;
      const refused = () => {
        if (fromPlayAgain) firstMatchStep('fm_search_refused');
      };
      setBusy(true);
      setNotice(null);
      // Pressing anything on this card is the player saying they have read it.
      setEnded(null);
      // Too many items for the game to load (6 Dec 2026): a search is refused
      // with a pop-up saying why and what to do, before the host hears of it.
      // Only the searches; Cancel and the AFK check always go through.
      const isSearch = command === 'mm/search' || command === 'mm/search-team' || command === 'mm/search-wingman';
      (isSearch ? checkGameItemLimit() : Promise.resolve(null))
        .then(async (over) => {
          if (over) {
            setItemLimit(over);
            refused();
            return;
          }
          return bridge.invoke(command).then((next: MatchmakingState) => apply(next));
        })
        .catch((reason: unknown) => {
          refused();
          const text = errorText(reason);
          setNotice(explainLaunchError(text, t));
          if (isSearch) offerLaunchHelp(text);
        })
        .finally(() => setBusy(false));
    },
    [apply, t],
  );

  // 28 Dec 2026: a search nobody answered may have started all the same. The
  // moment the host says so, the "can't tell" line is no longer true.
  // Not a finished match that is still on the page: that says nothing about it.
  const inQueueOrMatch = searching || readyCheck || mm?.phase === 'veto' || mm?.phase === 'changing_map';
  useEffect(() => {
    if (inQueueOrMatch) setNotice((shown) => (shown === t('conn.searchUnsure') ? null : shown));
  }, [inQueueOrMatch, notice, t]);

  const launchProblem = mm?.launchProblem ?? '';
  const fixLaunchProblem = () => {
    if (launchProblem === 'too_many_items') {
      checkGameItemLimit()
        .then((over) => setItemLimit(over))
        .catch(() => undefined);
    } else {
      offerLaunchHelp('The game file CSGO Project.exe is missing');
    }
  };

  /*
   * Play again on the screen after a new player's first 5 matches (22 Dec
   * 2026): that screen leaves a note and opens this page, and this page
   * presses its own Find Match once everything it checks is known, so the
   * search goes through exactly the same checks. A refusal shows here, with
   * its reason, like any other. Only within PLAY_AGAIN_SECONDS of the press.
   */
  useEffect(() => {
    if (status !== 'ready' || mm === null || party === null || gamePathSet === null || usernameSet === null) return;
    let wanted: { mode?: string; at?: number } | null = null;
    try {
      const raw = window.sessionStorage.getItem(PLAY_AGAIN_KEY);
      if (raw) {
        window.sessionStorage.removeItem(PLAY_AGAIN_KEY);
        wanted = JSON.parse(raw) as { mode?: string; at?: number };
      }
    } catch {
      wanted = null;
    }
    if (!wanted || typeof wanted.at !== 'number' || Date.now() - wanted.at > PLAY_AGAIN_SECONDS * 1000) return;
    // Already searching, in a ready check or a lobby: nothing to start.
    if (searching || readyCheck || lobbyLive) return;
    // What would keep Find Match from being pressed: the page already says why.
    if (partyMember || gamePathSet === false || usernameSet === false) {
      firstMatchStep('fm_search_refused');
      return;
    }
    autoSearch.current = true;
    send(wanted.mode === 'wingman' ? 'mm/search-wingman' : 'mm/search');
  }, [status, mm, party, gamePathSet, usernameSet, searching, readyCheck, lobbyLive, partyMember, send]);

  if (status !== 'ready') {
    return (
      <Panel title={t('ply.matchmaking')}>
        <div className="empty-state">
          <p className="overline empty-state__title">{t('ply.notConnected.title')}</p>
          <p className="empty-state__detail">{t('ply.notConnected.detail')}</p>
        </div>
      </Panel>
    );
  }

  const rows = history?.matches ?? [];
  // A member's cancel pulls the whole party's group out of the queue (the host
  // has no half-party queue entry), so the button says what it does.
  const cancelLabel = mm?.teamQueue
    ? t('ply.btn.cancelLeague')
    : partyMember
      ? t('ply.btn.cancelParty')
      : t('ply.btn.cancel');
  const stats = history?.stats;
  const decided = stats ? stats.wins + stats.losses : 0;
  const endedReason = ended ? ended.reason || t('ply.ended.calledOff') : '';
  const requeueSoon = mm?.requeueSoon === true && !searching && !lobbyLive;
  // Nobody searches while they, or somebody in their party, is in an honour
  // duel (22 Dec 2026). The host refuses it too.
  const duelHold = !searching && !readyCheck && !lobbyLive ? mm?.duelHold || '' : '';

  const tabs = (
    <nav className="tabs" aria-label={t('nav.play')}>
      {(['lobby', 'veto', 'servers', 'cup', 'rankings', 'rewards'] as const).map((id) => (
        <button
          key={id}
          type="button"
          className={`tab${tab === id ? ' tab--current' : ''}`}
          aria-current={tab === id ? 'page' : undefined}
          onClick={() => setTab(id)}
        >
          {t(TAB_LABELS[id])}
          {/* A live lobby is worth a mark on the tab you are not looking at. */}
          {id === 'veto' && lobbyLive && tab !== 'veto' && (
            <span className="tab__dot" aria-label={t('ply.tab.live')} />
          )}
        </button>
      ))}
    </nav>
  );

  if (tab === 'veto') {
    return (
      <>
        {tabs}
        <Veto mm={mm} now={now} serverReadyAt={serverReadyAt} onChanged={apply} />
      </>
    );
  }

  if (tab === 'servers') {
    return (
      <>
        {tabs}
        <ServerList status={status} searching={searching} />
      </>
    );
  }

  if (tab === 'cup') {
    return (
      <>
        {tabs}
        <WeeklyCup status={status} />
      </>
    );
  }

  if (tab === 'rankings') {
    return (
      <>
        {tabs}
        <Rankings status={status} />
      </>
    );
  }

  if (tab === 'rewards') {
    return (
      <>
        {tabs}
        <Rewards status={status} />
      </>
    );
  }

  return (
    <>
      {itemLimit && (
        <TooManyItemsDialog
          limit={itemLimit}
          onInventory={() => {
            setItemLimit(null);
            onNavigate?.('inventory');
          }}
          onClose={() => setItemLimit(null)}
        />
      )}
      {tabs}
      {/* 4 Nov 2026: what playing earns today -- first win, streak, welcome back, party. */}
      <BonusBar />
      <Panel
        title={t('ply.matchmaking')}
        subtitle={t('ply.lobby.subtitle')}
        className="cs-band"
      >
        {/* The redesign (15 Nov 2026): the last match's map drifting behind
            the top of the card. */}
        <MapBand src={rows[0]?.art ? mapImageUrl(rows[0].art) : ''} />
        {/* The match that was on the veto tab a second ago, and why it is not
            any more. At the TOP of the card, above the button, because the
            first thing somebody dumped out of a veto does is look for the
            button -- and reading why on the way to it is the difference
            between a bug and an explanation. */}
        {ended && (
          <p className={`notice${ended.ok ? '' : ' notice--warning'}`}>
            {ended.ok
              ? // Sentence case, and no "the lobby disbanded" in front of it:
                // finishing a match is the system working, and it should not
                // be announced in the same words and the same colour as a
                // match that fell over.
                `${endedReason.charAt(0).toUpperCase()}${endedReason.slice(1)}.`
              : ended.code === 'crash_let_off' || ended.code === 'launch_let_off'
                ? t(ended.code === 'crash_let_off' ? 'ply.ended.crashLetOff' : 'ply.ended.launchLetOff').replace(
                    '{n}',
                    String(ended.days ?? 7),
                  )
                : t('ply.ended.disbanded').replace('{reason}', endedReason)}
            {' '}
            {searching
              ? t('ply.ended.requeued')
              : requeueSoon
                ? '' // said just below, with the button to stop it
                : partyMember
                  ? t('ply.ended.leaderCanSearch').replace('{name}', partyLeaderName)
                  : t('ply.ended.pressFind')}
          </p>
        )}
        {/* 6 Dec 2026: a match failed to start because someone else never
            joined. The host puts this player back in the queue by itself as
            soon as they are off the game server; until then this says so,
            with a way to say no. */}
        {requeueSoon && (
          <div className="notice notice--neutral requeue-soon">
            <p className="requeue-soon__text">{t('ply.requeueSoon')}</p>
            <Button disabled={busy} onClick={() => send('mm/cancel')}>
              {t('ply.requeueSoon.stop')}
            </Button>
          </div>
        )}

        {/* An honour duel (22 Dec 2026): why Find Match is off, with the way out
            while the duel has not started, and who stopped the party's search. */}
        {mm?.duelStoppedBy && !searching && (
          <p className="notice">{t('ply.duel.stopped').replace('{name}', mm.duelStoppedBy)}</p>
        )}
        {duelHold !== '' && (
          <div className="notice notice--neutral requeue-soon" role="status">
            <p className="requeue-soon__text">
              {duelHold === 'you' ? t('ply.duel.you') : t('ply.duel.party').replace('{name}', mm?.duelHoldName ?? '')}
            </p>
            {duelHold === 'you' && mm?.duelHoldId && !mm.duelHoldLive && (
              <Button
                disabled={busy}
                onClick={() => {
                  setBusy(true);
                  bridge
                    .invoke('duel/cancel', { duelId: mm.duelHoldId ?? '' })
                    .catch((reason: unknown) => setNotice(reason instanceof Error ? reason.message : String(reason)))
                    .finally(() => setBusy(false));
                }}
              >
                {t('duel.callOff')}
              </Button>
            )}
          </div>
        )}

        {/* This player's game cannot start, so their party can't search (23 Dec
            2026). The leader is told who; this is the one who can fix it. */}
        {inParty && !searching && !lobbyLive && launchProblem !== '' && (
          <div className="notice notice--warning requeue-soon" role="status">
            <p className="requeue-soon__text">{t('ply.cantPlay.body')}</p>
            <Button disabled={busy} onClick={fixLaunchProblem}>
              {t('ply.cantPlay.fix')}
            </Button>
          </div>
        )}

        {/* A member of somebody else's party: the queue is theirs to start.
            Shown in place of a refusal, and while the party IS searching it
            says so even if this player's own snapshot has not caught up. */}
        {partyMember && !searching && !readyCheck && (
          <p className={`notice${partySearching ? '' : ' notice--neutral'}`}>
            {partySearching
              ? t('ply.member.leaderSearching').replace('{name}', partyLeaderName)
              : t('ply.member.onlyLeader').replace('{name}', partyLeaderName)}
          </p>
        )}

        {/* No game path, no search. Above the button, like the obituary
            above, and for the same reason: it is what the player is about to
            be refused for, and the fix is one click away. Cancel is never
            blocked by it -- a queue somebody is already in must stay leavable. */}
        {gamePathSet === false && !searching && (
          <p className="notice notice--warning queue__setup">
            {t('ply.setup.gamePath')}{' '}
            {onNavigate && (
              <Button onClick={() => onNavigate('settings')}>{t('ply.setup.openSettings')}</Button>
            )}
          </p>
        )}

        {/* No username, no search -- the same treatment. The button opens
            the player's own profile, where "Change name" lives. */}
        {usernameSet === false && !searching && (
          <p className="notice notice--warning queue__setup">
            {t('ply.setup.username')}{' '}
            {ownSteamId && (
              <Button onClick={() => openProfile(ownSteamId)}>{t('ply.setup.openProfile')}</Button>
            )}
          </p>
        )}

        {/* The queue cards (15 Nov 2026): one per queue, each with its own
            searching count, so Competitive, Wingman and a Major match are
            told apart at a glance. Picked here, started with FIND MATCH.
            Wingman only when the host offers it; Major match only while the
            player's team has one open, locked with the host's reasons until
            this party can play it. */}
        {!searching && (
          <QueuePicker
            counts={queueCounts}
            selected={pickedMode}
            onSelect={pickQueue}
            disabled={busy || mm === null || readyCheck || mm?.lobbyLive === true || partyMember}
            wingmanShown={mm?.wingmanEnabled === true}
            leagueShown={leagueShown}
            leagueAllowed={teamQueueAllowed}
            leagueReasons={teamQueueReasons}
            waitText={waitTextByMode}
            ranks={
              elo?.known === true
                ? {
                    competitive: modeProgress(elo, elo.ladder, elo.winAtLeast),
                    wingman: modeProgress(elo.wingman, elo.ladder, elo.winAtLeast),
                  }
                : undefined
            }
          />
        )}
        {/* While searching: one lit banner says which queue this is, how many
            are in it, the queue clock and the way out. The other queues stay
            in view, quiet, underneath. */}
        {searching && (
          <>
            <SearchBanner
              mode={searchingMode}
              teamName={mm?.teamQueueName || undefined}
              count={
                searchingMode === 'league'
                  ? queueCounts.teams
                  : searchingMode === 'wingman'
                    ? queueCounts.wingman
                    : queueCounts.competitive
              }
              waitText={searchingMode === 'league' ? null : waitTextByMode[searchingMode]}
              startedAt={searchStartedAt}
              clockOffset={mm?.clockOffset ?? 0}
              cancelLabel={cancelLabel}
              cancelDisabled={busy || mm === null || readyCheck}
              onCancel={() => send('mm/cancel')}
            />
            <OtherQueues
              current={searchingMode}
              counts={queueCounts}
              wingmanShown={mm?.wingmanEnabled === true}
              leagueShown={leagueShown}
              leagueAllowed={teamQueueAllowed}
            />
          </>
        )}
        {/* Why a Major pick cannot search yet, or that it went back to 5v5
            (24 Dec 2026, review): said in words, never done silently. */}
        {!searching && majorBlockText !== '' && <p className="notice notice--warning">{majorBlockText}</p>}
        {!searching && majorBlockText === '' && majorPickDropped && (
          <p className="notice notice--neutral">{t('ply.major.closedPick')}</p>
        )}
        {!searching && majorBlockText === '' && leagueShown && majorRead.failed && (
          <p className="notice notice--neutral">{t('ply.major.readFailed')}</p>
        )}
        {/* The rank bar that sat under the cards is inside each card now (24 Dec 2026). */}
        {pickedMode === 'wingman' && !searching && partySize > 2 && (
          <p className="notice notice--neutral">{t('play.mode.wingmanParty')}</p>
        )}
        {/* Party rank limits (25 Oct 2026): said before FIND MATCH, so a
            refusal is never the first a party hears of the rule. Only while
            the host says the limits are on (24 Dec 2026): the owner switched them
            off, and a rule that is off must not be shown. An older host that
            does not send the field shows nothing. */}
        {mm?.partyRankLimits === true && partySize > 1 && !searching && !readyCheck && !mm?.lobbyLive && (
          <p className="queue__elapsed">{t('ply.partyRankRule')}</p>
        )}

        {(!searching || readyCheck) && (
        <div className="queue">
          {!searching && (
            <Button
              variant="primary"
              className="btn--hero"
              disabled={
                busy ||
                mm === null ||
                readyCheck ||
                gamePathSet === false ||
                usernameSet === false ||
                duelHold !== '' ||
                partyMember ||
                majorBlockText !== ''
              }
              title={majorBlockText || undefined}
              onClick={() =>
                send(
                  pickedMode === 'league'
                    ? 'mm/search-team'
                    : pickedMode === 'wingman'
                      ? 'mm/search-wingman'
                      : 'mm/search',
                )
              }
            >
              {readyCheck
                ? t('ply.btn.matchFound')
                : partyMember
                  ? t('ply.btn.waitingLeader')
                  : t('ply.btn.findMatch')}
            </Button>
          )}

          {/* "Tell me when it fills up": for a player who would rather not sit
              and watch an empty queue. Only when they could start a search. */}
          {!searching && !readyCheck && !mm?.lobbyLive && !partyMember && mm !== null && (
            fillAlert === 'off' ? (
              <Button variant="secondary" className="queue__fill-btn" onClick={() => setFillAlertMode(waitMode)}>
                <BellIcon />
                <span>{t('play.fill.button')}</span>
              </Button>
            ) : (
              <span className="queue__fill">
                <span className="row__meta">
                  {fillAlert === 'wingman' ? t('play.fill.watchingWingman') : t('play.fill.watching')}
                </span>
                <Button variant="secondary" onClick={() => setFillAlertMode('off')}>
                  {t('play.fill.stop')}
                </Button>
              </span>
            )
          )}

          {/* The ready check is not a queue and not a lobby, so it gets its
              own row rather than being folded into either. The popup carries
              the timer and the button; this is the page underneath it saying
              the same thing, for the moment after it is answered. */}
          {readyCheck && (
            <div className="queue__status">
              <span className="queue__found">
                {t('ply.ready.accepted')
                  .replace('{n}', String(mm?.readyAccepted ?? 0))
                  .replace('{total}', String(mm?.readyTotal ?? 0))}
              </span>
              <span className="queue__time">
                {mm?.readyYou ? t('ply.ready.waitingRest') : t('ply.ready.acceptToStart')}
              </span>
            </div>
          )}

          {mm?.lobbyLive && (
            <div className="queue__status">
              <span className="queue__found">{t('notify.matchFound.title')}</span>
              <span className="queue__time">{t('ply.lobby.vetoClassic')}</span>
            </div>
          )}

          {!searching && !mm?.lobbyLive && (
            <span className="queue__conn">
              <ConnectionLine ping={ping} />
            </span>
          )}
        </div>
        )}

        {/* Every server is in use, so the host is holding this search until a
            match ends. Said plainly: otherwise it is a clock with no reason. */}
        {searching && mm?.serversFull && (
          <p className="notice notice--neutral">{t('play.serversFull')}</p>
        )}
        {/* Wingman may only use one server at a time, so the 5v5 queue always
            has somewhere to play. Said while it applies to this player. */}
        {!mm?.serversFull && mm?.wingmanFull && waitMode === 'wingman' && !mm?.lobbyLive && !readyCheck && (
          <p className="notice notice--neutral">{t('play.wingmanFull')}</p>
        )}

        {/* The team's last League result was here until 24 Dec
            2026: the old League is gone, and the new one has its own table. */}

        {/* While you wait (25 Oct 2026): the open Deathmatch and Casual
            servers, Overwatch style, while the search runs. Gone the moment
            a ready check, the anti-AFK prompt or a lobby needs the player. */}
        {searching && !readyCheck && !confirmPending && !mm?.lobbyLive && (
          <WhileYouWait searchKey={searchStartedAt ?? 0} />
        )}
        {/* Anti-AFK: answer it or the host drops the whole group. Its own row
            beneath the action band, as in the GDI layout. */}
        {confirmPending && (
          <div className="confirm">
            <Button variant="primary" disabled={busy} onClick={() => send('mm/confirm')}>
              <ConfirmLabel endsAt={mm?.confirmEndsAt ?? 0} offset={mm?.clockOffset ?? 0} />
            </Button>
            <span className="confirm__warning">{t('ply.confirm.warning')}</span>
          </div>
        )}

        <SmoothPlayersTip ping={ping} />
        {notice && <p className="notice notice--warning">{notice}</p>}
        {!notice && mm?.stoppedForUpdate && !inQueueOrMatch && (
          <p className="notice notice--warning">{t('conn.updateOut')}</p>
        )}
        {error && <p className="notice notice--warning">{error}</p>}

        {/* The whole community, always: online, in a match, matches running,
            servers in use. While searching the connection line moves here,
            out of the way of the banner. */}
        <CommunityStrip
          online={mm?.playersOnline ?? -1}
          searching={mm?.playersSearching ?? 0}
          ingame={mm?.playersInGame ?? 0}
          matches={mm?.matchesRunning ?? -1}
          serversBusy={mm?.serversBusy ?? 0}
          serversTotal={mm?.serversTotal ?? 0}
        >
          {searching && !mm?.lobbyLive && <ConnectionLine ping={ping} />}
        </CommunityStrip>
      </Panel>

      {/* Players on their own who want teammates now, one click to invite.
          Hidden while this player is searching or in a match: they have a
          game, and the list takes them off it anyway. */}
      {!searching && !readyCheck && !mm?.lobbyLive && (
        <LookingForGroup status={status} mode={mm?.wingmanEnabled && playMode === 'wingman' ? 'wingman' : 'competitive'} />
      )}

      <Panel
        title={t('ply.recent.title')}
        subtitle={rows.length > 0 ? t('ply.recent.subtitle') : undefined}
      >
        {rows.length === 0 ? (
          <div className="empty-state">
            <p className="overline empty-state__title">
              {historyError
                ? t('ply.recent.unavailable')
                : history === null
                  ? t('ply.recent.loading')
                  : history.signedIn
                    ? t('ply.recent.none')
                    : t('ply.recent.signedOut')}
            </p>
            <p className="empty-state__detail">
              {historyError ??
                (history === null
                  ? t('ply.recent.fetching')
                  : history.signedIn
                    ? t('ply.recent.noneDetail')
                    : t('ply.recent.signInDetail'))}
            </p>
          </div>
        ) : (
          <>
            <ul className="matches">
              {rows.map((match) => (
                <MatchRow key={match.matchId} match={match} />
              ))}
            </ul>
            {stats && stats.matches > 0 && (
              <p className="overline lifetime">
                {t('ply.lifetime.maps').replace('{n}', String(stats.matches))} &nbsp;{' '}
                {t('ply.lifetime.record').replace('{w}', String(stats.wins)).replace('{l}', String(stats.losses))}
                {decided > 0 && (
                  <>
                    {' '}
                    &nbsp;{' '}
                    {t('ply.lifetime.winRate').replace('{n}', String(Math.round((stats.wins * 100) / decided)))}
                  </>
                )}
              </p>
            )}
          </>
        )}
      </Panel>
    </>
  );
}
