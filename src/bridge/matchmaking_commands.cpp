// ---------------------------------------------------------------------------
// The match search, the lobby and its chat: "mm/...".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"
#include "csgo_project/launch_check.hpp"
#include "csgo_project/search_steps.hpp"

namespace cs {
namespace bridge {

namespace {

// AN UPDATE RELEASED WHILE THE LAUNCHER WAS OPEN (21 Nov 2026).
//
// The update gate runs when the launcher opens. A launcher left open across
// a release kept queueing on the old files: in the 21 Nov sweep 11 players
// were still playing the 8 Nov release nine days later. Every search now asks
// the update server again, the same question the gate asks, and an install
// that is no longer the released one is told to update before it can queue.
//
// The answer is kept for two minutes, so pressing Search again does not
// download the file list again. A check that could not run (no connection,
// the update server not answering) keeps the last answer and never stops a
// search on its own: a flaky connection must not lock players out. Nor does it
// hold a search up for more than a few seconds (search_steps.hpp).
bool update_released_since_this_launcher_opened()
{
    return search_steps::update_look().out_of_date([]() {
        const UpdateStatus status = check_for_updates(module_directory()).status;
        return status == UpdateStatus::OutOfDate  ? search_steps::UpdateAnswer::OutOfDate
               : status == UpdateStatus::UpToDate ? search_steps::UpdateAnswer::Current
                                                  : search_steps::UpdateAnswer::Unknown;
    });
}

}  // namespace

// Why this player may not queue or join a party for want of a username, or
// nullptr when they may (10 Oct 2026).
//
// "No chosen name" used to be read straight off the inventory status. But that
// status only learns the name when it reads the player's inventory from the
// community server, so a launcher that had not reached the server yet -- or
// whose start-up connect failed -- told players who HAD a username to go and
// set one. When the launcher is not connected, it does not know either way,
// and says that instead. It reconnects by itself (web_view_host's ten-second
// poll) and reads the name as soon as it does.
const char* username_refusal(AppHost& host)
{
    if (host.inventory().status().displayNameChosen) {
        return nullptr;
    }
    if (!host.inventory().ready()) {
        return "Still connecting to the CS:GO Project server, so your username has not loaded yet. "
               "Give it a few seconds and try again.";
    }
    return "Set a username on your profile before searching for a match.";
}

// Registers the commands for searching, accepting, the map ban and joining.
void register_matchmaking_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    GameProcess& game = context.game;
    MatchmakingSession& matchmaking = context.matchmaking;
    SessionOps& session = context.session;
    const HostIdentity& identity = context.identity;

    // -- matchmaking --------------------------------------------------------
    //
    // Thread::Background throughout: every one of these is a blocking POST to
    // the coordinator, and the coordinator is the authority. The page sends an
    // intent and renders the snapshot that comes back -- it never decides that
    // a search started, that a queue has ten players, or that a match was
    // found. Those are answers, not opinions.
    //
    // There is no poll on this side either. The coordinator already pushes
    // `mm.state` and `party.state` over its own /events channel, and the web
    // host forwards both as nudges (see forward_coordinator_event); the page
    // re-reads mm/state when it sees one.

    const auto matchmaking_json = [](const MatchmakingSession& session) {
        const mmproto::MatchmakingSnapshot snapshot = session.matchmaking();
        json::Value result = json::Value::object();
        // Distinguishes "the host says idle" from "nothing has been asked yet",
        // which look identical in the fields below and read very differently to
        // someone who just pressed Find Match.
        result.set("known", session.known());
        result.set("phase", snapshot.phase);
        result.set("searching", snapshot.searching());
        result.set("lobbyLive", snapshot.lobby_live());
        result.set("queued", snapshot.queued);
        result.set("needed", snapshot.needed);
        // Global population, present in every phase (idle included) so the lobby
        // card can always show how many are searching and how many are in a
        // match, not only while this player is queueing.
        result.set("playersSearching", snapshot.playersSearching);
        result.set("playersInGame", snapshot.playersInGame);
        // League (team mode): whole teams searching, whether THIS
        // group is queued as a team, and both teams of a league lobby.
        result.set("teamsSearching", snapshot.teamsSearching);
        // Server pool use: "3 of 4 servers in use", and whether every one is.
        result.set("serversTotal", snapshot.serversTotal);
        result.set("serversBusy", snapshot.serversBusy);
        result.set("serversFull", snapshot.serversFull);
        // Wingman: this player's search or lobby mode, and its population.
        result.set("mode", snapshot.mode);
        result.set("wingmanSearching", snapshot.wingmanSearching);
        result.set("wingmanEnabled", snapshot.wingmanEnabled);
        result.set("wingmanFull", snapshot.wingmanFull);
        result.set("partyRankLimits", snapshot.partyRankLimits);
        // Players online, matches running and the typical waits (-1 = unknown).
        result.set("playersOnline", snapshot.playersOnline);
        result.set("matchesRunning", snapshot.matchesRunning);
        result.set("typicalWait", snapshot.typicalWait);
        result.set("typicalWaitWingman", snapshot.typicalWaitWingman);
        result.set("busyFrom", snapshot.busyFrom);
        result.set("busyTo", snapshot.busyTo);
        // "Tell me when it fills up": which mode is being watched, or "off".
        result.set("fillAlert", std::string(fill_alert_name(fill_alert_mode().load())));
        result.set("teamQueue", snapshot.teamQueue);
        result.set("teamQueueName", snapshot.teamQueueName);
        result.set("teamMatch", snapshot.teamMatch);
        result.set("teamMatchMine", snapshot.teamMatchMine);
        result.set("teamMatchOpponent", snapshot.teamMatchOpponent);
        result.set("teamMatchMineId", snapshot.teamMatchMineId);
        result.set("teamMatchOpponentId", snapshot.teamMatchOpponentId);
        result.set("confirmPending", snapshot.confirmPending);
        result.set("confirmEndsAt", snapshot.confirmEndsAt);
        // When this queue was joined, so the page can draw "total time
        // searching" without owning the origin itself. It used to: Play.tsx
        // stamped it in component state, which the page threw away every time
        // the player navigated off it. 0 means not searching.
        result.set("searchStartedAt", snapshot.searchStartedAt);

        // Why the last lobby ended, when there is no longer one. This is what
        // lets the page say "the match was called off because not everyone
        // accepted in time" instead of leaving a veto screen that has quietly
        // become empty. Empty string = nothing to report, which is the normal
        // answer.
        result.set("lobbyEndedAt", snapshot.lobbyEndedAt);
        result.set("lobbyEndedReason", snapshot.lobbyEndedReason);
        // Played, or called off. The page needs both -- the sentence and
        // whether it is bad news.
        result.set("lobbyEndedOk", snapshot.lobbyEndedOk);
        // 6 Dec 2026: going back in the queue by itself once off the game
        // server; and the rating that leaving the lobby now would cost.
        result.set("requeueSoon", snapshot.requeueSoon);
        // 22 Dec 2026: an honour duel keeps this player or their party from
        // searching, and who in the party stopped a search with one.
        result.set("duelHold", snapshot.duelHold);
        result.set("duelHoldId", snapshot.duelHoldId);
        result.set("duelHoldLive", snapshot.duelHoldLive);
        result.set("duelHoldName", snapshot.duelHoldName);
        result.set("duelStoppedBy", snapshot.duelStoppedBy);
        result.set("duelMate", snapshot.duelMate);
        result.set("duelMateMinutes", snapshot.duelMateMinutes);
        result.set("leaveRating", snapshot.leaveRating);
        // 23 Dec 2026: why this PC cannot start the game (launch_check.hpp),
        // which keeps the party from searching; players needed and players in
        // while the match waits (0 needed = the host cannot say); and a crash
        // that was let off, said in the player's own language.
        result.set("launchProblem", launch_check::remembered());
        // 28 Dec 2026: the search was stopped, an update has come out (search_steps.hpp).
        result.set("stoppedForUpdate", search_steps::update_look().stopped());
        result.set("joinExpected", snapshot.joinExpected);
        result.set("joinHere", snapshot.joinHere);
        result.set("lobbyEndedCode", snapshot.lobbyEndedCode);
        result.set("lobbyEndedDays", snapshot.lobbyEndedDays);

        // -- the ready check --------------------------------------------------
        //
        // Sent as its own flag rather than left to a phase-string comparison on
        // the page, for exactly the reason `searching` and `lobbyLive` are:
        // what counts as "being asked to accept" is the launcher's reading of
        // the host's word, and a popup that decides for itself is a popup that
        // can be up while the host thinks the match already started.
        //
        // `readyOutstanding` is derived natively too. It is the number the
        // player actually reads -- "waiting on 3" -- and two subtractions that
        // can disagree is one subtraction too many.
        result.set("readyCheck", snapshot.ready_check());
        result.set("readyEndsAt", snapshot.readyEndsAt);
        // Seconds to add to this PC's clock to get the host's (see
        // MatchmakingSnapshot::hostClockOffset). Every deadline above and
        // below is on the host's clock.
        result.set("clockOffset", snapshot.hostClockOffset);
        result.set("readyAccepted", snapshot.readyAccepted);
        result.set("readyTotal", snapshot.readyTotal);
        result.set("readyOutstanding", snapshot.ready_outstanding());
        result.set("readyYou", snapshot.readyYou);
        result.set("lobbyId", snapshot.lobbyId);
        // Deliberately NOT sent: serverIp. The page has no use for it -- the
        // launcher is what connects the game to a server -- and a game-server
        // address is not something to hand to a document that can be inspected.
        result.set("turnEndsAt", snapshot.turnEndsAt);
        // When the connect window opened, host-owned, so the countdown beside
        // CONNECT survives a page change, the game closing and a relaunch.
        result.set("serverReadyAt", snapshot.serverReadyAt);
        result.set("myTeam", snapshot.myTeam);
        result.set("turnTeam", snapshot.turnTeamAbs);

        // -- the veto, decided here and not on the page ---------------------
        //
        // Which slot belongs to whom, which map survives, whether CONNECT may
        // unlock: these are rules, and a rule computed on both sides is a rule
        // that can disagree with itself. The page renders the answers.
        result.set("banSlots", snapshot.ban_slots());
        result.set("bansComplete", snapshot.bans_complete());
        result.set("banActive", snapshot.ban_active());
        result.set("activeTeam", snapshot.active_team());
        result.set("deciderIndex", snapshot.decider_index());
        // A Major best of 3 (10 Nov 2026): the steps ('b' ban, 'p' pick) and
        // the maps it plays in order. Empty plan = the usual ban-only veto.
        result.set("vetoPlan", snapshot.vetoPlan);
        result.set("bestOf", snapshot.vetoPlan.empty() ? 1 : 3);
        result.set("major", snapshot.major);
        {
            json::Value series = json::Value::array();
            for (const int index : snapshot.seriesOrder) {
                series.push_back(index);
            }
            result.set("series", std::move(series));
        }
        result.set("serverReady", snapshot.server_ready());
        result.set("serverFailed", snapshot.server_failed());
        // What the host did with the server handoff, in its words. Empty until
        // the veto resolves. The page prints it verbatim rather than choosing
        // its own sentence for a fact it does not have.
        result.set("serverMessage", snapshot.serverMessage);
        // Only a captain may ban. The host re-checks it; this is what stops the
        // page offering an action that would be refused.
        result.set("isCaptain", snapshot.is_my_captain(session.identity()));
        result.set("myTeamName", snapshot.teamNames[
            static_cast<std::size_t>(snapshot.myTeam < 0 || snapshot.myTeam > 1 ? 0 : snapshot.myTeam)]);

        json::Value maps = json::Value::array();
        for (std::size_t index = 0; index < snapshot.maps.size(); ++index) {
            json::Value map = json::Value::object();
            map.set("name", snapshot.maps[index]);
            // Resolved natively from the same table the classic launcher loads
            // its bitmaps with. The page asked for "Dust 2.jpg" when it was
            // deriving this itself, and got one blank tile out of nine.
            map.set("art", map_art_file(snapshot.maps[index]));
            map.set("banned", snapshot.map_banned(static_cast<int>(index)));
            // Which slot banned it, and therefore which team -- that is what
            // colours the tile. -1 when it is still available.
            int slot = -1;
            for (std::size_t ban = 0; ban < snapshot.banOrder.size(); ++ban) {
                if (snapshot.banOrder[ban] == static_cast<int>(index)) {
                    slot = static_cast<int>(ban);
                    break;
                }
            }
            map.set("banSlot", slot);
            map.set("banTeam", slot >= 0 ? snapshot.slot_team(slot) : -1);
            // A Major best of 3 (10 Nov 2026): picked maps, and where each
            // map sits in the series (1, 2, 3; 0 when it is not played).
            map.set("picked", snapshot.slot_is_pick(slot));
            map.set("seriesNumber", snapshot.series_number(static_cast<int>(index)));
            maps.push_back(std::move(map));
        }
        result.set("maps", std::move(maps));

        // -- the lineup ------------------------------------------------------
        //
        // Ordered RELATIVE: your team first, then the opponents, which is how
        // the classic launcher's rail reads and how anyone looking at it
        // thinks. Ids cross as strings for the usual 64-bit reason.
        const std::string identity = session.identity();
        json::Value teams = json::Value::array();
        for (int relative = 0; relative < 2; ++relative) {
            const auto absolute = static_cast<std::size_t>(
                relative == 0 ? (snapshot.myTeam < 0 || snapshot.myTeam > 1 ? 0 : snapshot.myTeam)
                              : (snapshot.myTeam == 0 ? 1 : 0));
            json::Value team = json::Value::object();
            team.set("name", snapshot.teamNames[absolute]);
            team.set("mine", relative == 0);
            // The host withheld this team's identities (the other side): its
            // ids are synthetic and its names are numbered. Passed through so
            // the page draws seats, not people -- no avatar, no profile link.
            team.set("anonymous", snapshot.teamAnonymous[absolute]);
            json::Value players = json::Value::array();
            const auto& formList = snapshot.teamForm[absolute];
            const auto& roleList = snapshot.teamRoles[absolute];
            for (std::size_t i = 0; i < snapshot.teamPlayers[absolute].size(); ++i) {
                const auto& entry = snapshot.teamPlayers[absolute][i];
                json::Value slot = json::Value::object();
                slot.set("steamId", entry.first);
                slot.set("persona", entry.second);
                slot.set("captain", !entry.first.empty() &&
                                    entry.first == snapshot.teamCaptains[absolute]);
                slot.set("you", !identity.empty() && entry.first == identity);
                // Recent form, newest first, as the host's W/L/D letters.
                slot.set("form", i < formList.size() ? formList[i] : std::string());
                // Their usual role (2 Nov 2026); "" when not known.
                slot.set("role", i < roleList.size() ? roleList[i] : std::string());
                players.push_back(std::move(slot));
            }
            team.set("players", std::move(players));
            teams.push_back(std::move(team));
        }
        result.set("teams", std::move(teams));

        json::Value slots = json::Value::array();
        for (int slot = 0; slot < snapshot.ban_slots(); ++slot) {
            slots.push_back(snapshot.slot_team(slot));
        }
        result.set("slotTeams", std::move(slots));

        json::Value bans = json::Value::array();
        for (const int index : snapshot.banOrder) {
            bans.push_back(index);
        }
        result.set("banOrder", std::move(bans));

        // -- team chat -------------------------------------------------------
        //
        // Your own team's messages only -- the host never sends the other
        // team's. The sender's id stays here: the page needs to know which
        // lines are yours, not whose Steam id wrote the rest.
        json::Value chat = json::Value::array();
        for (const mmproto::TeamChatLine& line : snapshot.chat) {
            json::Value entry = json::Value::object();
            entry.set("seq", line.seq);
            entry.set("at", line.at);
            entry.set("name", line.senderName);
            entry.set("you", !identity.empty() && line.senderId == identity);
            entry.set("text", line.text);
            chat.push_back(std::move(entry));
        }
        result.set("chat", std::move(chat));
        result.set("chatLast", snapshot.chatLast);
        return result;
    };

    /**
     * The snapshot, served from the launcher's own poll when that poll is
     * current, and fetched only when it is not.
     *
     * WHY THIS IS NOT A PLAIN REFRESH ANY MORE -- the accept-match prompt that
     * "did not pop up" for some players.
     *
     * The web host polls this session once a second while a ready check, a
     * veto or a search is live, and emits `mm.changed` when the snapshot moves.
     * The page re-reads on that nudge. Every one of those re-reads used to be
     * its own blocking POST to the coordinator, for state the launcher had
     * fetched a moment earlier -- and there are TWO subscribers (Play and the
     * accept gate), so a ready check produced roughly three round trips per
     * second per player, from ten players at once, at exactly the moment the
     * host was also allocating a game server.
     *
     * Any ONE of those page-side POSTs failing was fatal to the prompt:
     * useMatchmaking dropped the snapshot to null on error and the gate renders
     * nothing without one. Recovery needed another `mm.changed`, which is only
     * emitted when the fingerprint MOVES -- and during a ready check where
     * nobody else has accepted yet, every field in that fingerprint is
     * constant. So the prompt vanished, nothing brought it back, and twenty
     * seconds later the player had missed a match they were never shown.
     *
     * Serving the cache removes the round trip, and with it the failure. The
     * bound is deliberately tighter than the idle poll (5s) so a page mounting
     * cold still does a real fetch -- this endpoint is also the reconnect path,
     * where a relaunched client rediscovers its queue spot -- while a live
     * ready check, polled every second, is always served locally.
     */
    // `static`, and that is not decoration. A plain function-local constexpr
    // referenced inside a lambda with an EXPLICIT capture list is accepted by
    // gcc (it is not odr-used, so it needs no capture) and rejected by MSVC:
    //
    //   error C3493: 'kMatchmakingSnapshotMaxAgeMs' cannot be implicitly
    //   captured because no default capture mode has been specified
    //
    // Static storage duration removes the question for both. This is exactly
    // the divergence tools/linux-syntax-check/check.sh says in its own header
    // that it cannot catch, so the rule is a convention rather than a check:
    // constants a lambda reads live at namespace scope or are `static`.
    static constexpr long long kMatchmakingSnapshotMaxAgeMs = 3000;
    // The refusal for queueing or grouping up without a chosen username lives
    // in username_refusal() above. The Play page shows the same sentence
    // before the press (AuthState.usernameSet) with a button to the profile
    // page, where the fix is.

    dispatcher.register_command("mm/state", Thread::Background,
        [&matchmaking, matchmaking_json](const json::Value&, Responder responder) {
            if (matchmaking.known() &&
                matchmaking.snapshot_age_ms() <= kMatchmakingSnapshotMaxAgeMs) {
                responder.ok(matchmaking_json(matchmaking));
                return;
            }
            std::string error;
            if (!matchmaking.refresh(error)) {
                // A host that cannot be reached is reported as such. The last
                // snapshot is NOT dressed up as current: a queue position that
                // may no longer exist is worse than saying the line went quiet.
                // The page keeps what it had and shows this alongside it --
                // see useMatchmaking, which no longer discards a live prompt
                // over one failed read.
                responder.fail(error);
                return;
            }
            responder.ok(matchmaking_json(matchmaking));
        });

    // Find Match, and Cancel while searching -- one command each rather than a
    // toggle, because the page must not be the thing that decides which of the
    // two the button currently means.
    struct MatchmakingIntent {
        const char* command;
        const char* action;
        // Whether the intent is pointless without a game to start. Only the
        // search sets it: a player who joins the queue with no CSGO Project.exe
        // configured is a player who will be found a match, accept it, sit
        // through the veto and then hit a Connect that cannot start anything
        // -- taking nine other people's match with them. Refusing the search
        // is the earliest and cheapest place to say so.
        bool needsGamePath;
        // Whether the intent needs a chosen username. The name the player
        // picked on their profile is what the game server forces on them for
        // the match (and prints in every report), so a player who never
        // picked one -- whose "name" is whatever Steam persona they had that
        // day -- is not queued. Only the search: the rest act on a queue or
        // a match the player is already in.
        bool needsUsername;
        // Extra request lines. The team queue is the same "search" with
        // team=1; the HOST decides whether the party is a team (see
        // host_runtime.cpp's search wrapper), never this launcher.
        const char* extra;
    };
    static const MatchmakingIntent kMatchmakingIntents[] = {
        {"mm/search", "search", true, true, ""},
        {"mm/search-team", "search", true, true, "team=1\n"},
        // Wingman, 2v2: the same search with mode=wingman. The host keeps
        // it in its own queue and refuses a party bigger than two.
        {"mm/search-wingman", "search", true, true, "mode=wingman\n"},
        // 18 Nov 2026: the same two searches started from the "come and play"
        // pop-up. nudge=1 tells the host, which pays 2 cases (once a day) when
        // the match this search finds is finished.
        {"mm/search-nudge", "search", true, true, "nudge=1\n"},
        {"mm/search-wingman-nudge", "search", true, true, "mode=wingman\nnudge=1\n"},
        {"mm/cancel", "cancel", false, false, ""},
        // The anti-AFK prompt: answer it or the host drops the group.
        {"mm/confirm", "confirm", false, false, ""},
        // The ready check. Accept is what promotes a matched roster into the
        // veto -- the host starts nothing until every player has sent one.
        // Decline ends the prompt: the accepters go back in the queue, and
        // everyone who stayed silent loses their place with the decliner.
        {"mm/accept", "accept", false, false, ""},
        {"mm/decline", "decline", false, false, ""},
    };

    // The veto. The map is chosen BY INDEX into the snapshot the launcher
    // holds, never by name: a page that could name a map could name one that is
    // not in this lobby's pool, and the launcher would forward it. The host
    // re-validates everything regardless -- this is about not sending nonsense
    // in the first place.
    // Connection quality: ping every game server from this PC (three probes
    // each) and report the best server's ping and the packet loss. Kept for
    // 30 seconds so opening the Play page twice does not ping twice.
    dispatcher.register_command("mm/ping", Thread::Background,
        [&matchmaking](const json::Value&, Responder responder) {
            static std::mutex cacheMutex;
            static long long cachedAt = 0;
            static std::string cachedTargets;
            static json::Value cached;
            const std::string targetsText = matchmaking.matchmaking().pingTargets;
            const long long now = static_cast<long long>(std::time(nullptr));
            {
                std::lock_guard<std::mutex> lock(cacheMutex);
                if (now - cachedAt < 30 && targetsText == cachedTargets && cached.is_object()) {
                    responder.ok(cached);
                    return;
                }
            }
            std::vector<std::string> targets;
            for (const std::string& item : mmproto::split(targetsText, ',')) {
                if (!item.empty() && targets.size() < 16) {
                    targets.push_back(item);
                }
            }
            json::Value result = json::Value::object();
            json::Value servers = json::Value::array();
            int best = -1;
            int sent = 0;
            int answered = 0;
            // What the measurement found, for the launcher log. Written only
            // when it changes, so the check every two minutes does not fill
            // the log. Servers on one machine share one line.
            std::string howText;
            if (!targets.empty()) {
                for (const ServerPing& ping : ping_game_servers(targets)) {
                    const std::size_t colon = ping.address.rfind(':');
                    const std::string machine = colon == std::string::npos ? ping.address : ping.address.substr(0, colon);
                    std::string line = machine + ": ";
                    line += ping.bestMs >= 0 ? std::to_string(ping.bestMs) + " ms by " + ping.method : std::string("no answer");
                    if (!ping.silent.empty()) {
                        line += " (no answer to: " + ping.silent + ")";
                    }
                    if (howText.find(line) == std::string::npos) {
                        howText += (howText.empty() ? "" : "; ") + line;
                    }
                    json::Value entry = json::Value::object();
                    entry.set("bestMs", ping.bestMs);
                    entry.set("averageMs", ping.averageMs);
                    entry.set("lossPercent", ping.sent > 0 ? (100 * (ping.sent - ping.answered)) / ping.sent : 100);
                    servers.push_back(entry);
                    sent += ping.sent;
                    answered += ping.answered;
                    if (ping.bestMs >= 0 && (best < 0 || ping.bestMs < best)) {
                        best = ping.bestMs;
                    }
                }
            }
            {
                static std::mutex logMutex;
                static std::string lastLogged;
                std::lock_guard<std::mutex> lock(logMutex);
                if (!howText.empty() && howText != lastLogged) {
                    lastLogged = howText;
                    log_info("ping", "ping to the game servers: " + howText);
                }
            }
            result.set("known", !targets.empty());
            result.set("bestMs", best);
            result.set("lossPercent", sent > 0 ? (100 * (sent - answered)) / sent : 0);
            if (best >= 0) {
                LauncherActivity::get().set_ping(best, sent > 0 ? (100 * (sent - answered)) / sent : 0);
            }
            result.set("servers", servers);
            {
                std::lock_guard<std::mutex> lock(cacheMutex);
                cachedAt = now;
                cachedTargets = targetsText;
                cached = result;
            }
            responder.ok(std::move(result));
        });

    // "Tell me when it fills up". mode = "competitive", "wingman" or "off".
    // The poll thread (web_view_host_matchmaking_poll.cpp) does the watching and the
    // notifying; this only sets what it watches for.
    dispatcher.register_command("mm/fill-alert", Thread::Background,
        [](const json::Value& params, Responder responder) {
            const std::string mode = params["mode"].as_string();
            fill_alert_mode().store(mode == "competitive" ? kFillAlertCompetitive
                                    : mode == "wingman"   ? kFillAlertWingman
                                                          : kFillAlertOff);
            json::Value result = json::Value::object();
            result.set("fillAlert", std::string(fill_alert_name(fill_alert_mode().load())));
            responder.ok(std::move(result));
        });

    // The "come and play" pop-up (18 Nov 2026). The poll thread in
    // web_view_host_matchmaking_poll.cpp decides when to show it (see idle_nudge.hpp); this
    // reads it. action "later" is "Not now" (away for an hour), "dismiss"
    // takes it down after Join.
    dispatcher.register_command("mm/idle-nudge", Thread::Background,
        [](const json::Value& params, Responder responder) {
            const std::string action = params["action"].as_string();
            if (action == "later") {
                // "Not now": an hour before it may come back.
                const long long nowSteady = static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count());
                idle_nudge_clear(nowSteady + kIdleNudgeSnoozeSeconds);
            } else if (action == "dismiss") {
                idle_nudge_clear();  // they pressed Join
            }
            const IdleNudge nudge = idle_nudge_snapshot();
            json::Value result = json::Value::object();
            result.set("pending", nudge.pending);
            result.set("mode", nudge.mode);
            result.set("searching", static_cast<long long>(nudge.searching));
            result.set("needed", static_cast<long long>(nudge.needed));
            responder.ok(std::move(result));
        });

    dispatcher.register_command("mm/ban", Thread::Background,
        [&matchmaking, matchmaking_json](const json::Value& params, Responder responder) {
            const mmproto::MatchmakingSnapshot snapshot = matchmaking.matchmaking();
            const long long index = params["mapIndex"].as_integer(-1);
            if (index < 0 || index >= static_cast<long long>(snapshot.maps.size())) {
                responder.fail("That map is not in this lobby's pool.");
                return;
            }
            // Cheap local checks only improve the message; the host decides.
            if (!snapshot.ban_active()) {
                responder.fail("The ban phase is complete.");
                return;
            }
            if (snapshot.map_banned(static_cast<int>(index))) {
                responder.fail(snapshot.maps[static_cast<std::size_t>(index)] + " is already banned.");
                return;
            }
            if (snapshot.active_team() != 0) {
                responder.fail("It is the enemy team's turn to ban.");
                return;
            }
            if (!snapshot.is_my_captain(matchmaking.identity())) {
                responder.fail("Only your team captain can ban maps.");
                return;
            }

            std::string error;
            if (!matchmaking.post(
                    "ban",
                    "map=" + sanitize_field_value(snapshot.maps[static_cast<std::size_t>(index)]) + "\n",
                    error)) {
                responder.fail(error);
                return;
            }
            responder.ok(matchmaking_json(matchmaking));
        });

    // Team chat during the veto. Only your teammates see it: the host files
    // the line under your team and sends each player their own team's lines
    // and nothing else. The flood limit and the final clean-up are the
    // host's; this only refuses what is obviously not worth a round trip.
    dispatcher.register_command("mm/chat", Thread::Background,
        [&matchmaking, matchmaking_json](const json::Value& params, Responder responder) {
            const mmproto::MatchmakingSnapshot snapshot = matchmaking.matchmaking();
            if (!snapshot.lobby_live() || snapshot.server_failed()) {
                responder.fail("Team chat is only open while you are in a match.");
                return;
            }
            std::string text = trim_copy(sanitize_field_value(params["text"].as_string()));
            if (text.empty()) {
                responder.fail("Type a message first.");
                return;
            }
            // Far more than the host keeps (160 characters); this is only
            // there so a pasted essay is not posted whole.
            if (text.size() > 1024) {
                text.resize(1024);
            }
            std::string error;
            if (!matchmaking.post("team_chat", "text=" + text + "\n", error)) {
                responder.fail(error);
                return;
            }
            responder.ok(matchmaking_json(matchmaking));
        });

    dispatcher.register_command("mm/connect", Thread::Background,
        [&host, &game, &matchmaking](const json::Value&, Responder responder) {
            const MatchConnectResult result = connect_to_match(host, game, matchmaking);
            if (!result.ok) {
                responder.fail(result.message);
                return;
            }
            json::Value payload = json::Value::object();
            payload.set("message", result.message);
            payload.set("processId", static_cast<long long>(game.process_id()));
            responder.ok(std::move(payload));
        });

    for (const MatchmakingIntent& intent : kMatchmakingIntents) {
        dispatcher.register_command(intent.command, Thread::Background,
            [&host, &matchmaking, intent, matchmaking_json](const json::Value&, Responder responder) {
                const std::string extraLines = intent.extra;
#ifndef CS_ADMIN_BUILD
                // Only the searches (needsUsername marks them). Admin builds
                // are built from source and can never pass the update check,
                // the same reason the gate lets them through.
                if (intent.needsUsername && update_released_since_this_launcher_opened()) {
                    responder.fail("An update has been released. Close the launcher and open it "
                                   "again to update, then search for a match.");
                    return;
                }
#endif
                // No username, no search. status() reflects a name saved on
                // the profile page a moment ago (set_own_display_name adopts
                // it), so there is nothing to re-read here.
                if (intent.needsUsername) {
                    if (const char* refusal = username_refusal(host)) {
                        responder.fail(refusal);
                        return;
                    }
                }
                if (intent.needsGamePath) {
                    const launch_check::Problem problem = launch_check::look(host.state().game_item_count());
                    launch_check::remember(problem.code);
                    if (!problem.code.empty()) {
                        responder.fail(problem.message);
                        return;
                    }
                }
                std::string error;
                if (!search_steps::send(matchmaking, intent.action, extraLines, error)) {
                    responder.fail(error);
                    return;
                }
                // The reply to an intent IS a fresh snapshot, so the page gets
                // the new state with its answer rather than having to ask again.
                responder.ok(matchmaking_json(matchmaking));
            });
    }
}

}  // namespace bridge
}  // namespace cs
