// ---------------------------------------------------------------------------
// The once-a-second matchmaking check that drives the queue, the accept prompt and the lobby.
//
// Split out of web_view_host.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#if defined(CS_HAVE_WEBVIEW2)

#include "web_view_host_impl.hpp"
#include "csgo_project/launch_check.hpp"
#include "csgo_project/search_steps.hpp"

namespace cs {

// Measures the ping now and then.
void WebViewHost::Impl::maybe_measure_ping()
{
    static std::atomic<bool> measuring{false};
    const auto now = std::chrono::steady_clock::now();
    if (measuring.load() || (pingMeasuredAt.time_since_epoch().count() != 0 &&
                             now - pingMeasuredAt < std::chrono::minutes(10))) {
        return;
    }
    std::vector<std::string> targets;
    for (const std::string& item : mmproto::split(matchmaking.matchmaking().pingTargets, ',')) {
        if (!item.empty() && targets.size() < 16) {
            targets.push_back(item);
        }
    }
    if (targets.empty()) {
        return;
    }
    pingMeasuredAt = now;
    measuring.store(true);
    std::thread([targets]() {
        try {
            int best = -1, sent = 0, answered = 0;
            for (const ServerPing& ping : ping_game_servers(targets)) {
                sent += ping.sent;
                answered += ping.answered;
                if (ping.bestMs >= 0 && (best < 0 || ping.bestMs < best)) {
                    best = ping.bestMs;
                }
            }
            if (best >= 0) {
                LauncherActivity::get().set_ping(best, sent > 0 ? (100 * (sent - answered)) / sent : 0);
            }
        } catch (...) {
        }
        measuring.store(false);
    }).detach();
}

// One of: game (the game is open), away (no input for two minutes),
// minimised (the launcher is minimised or in the tray), background (the
// launcher is open behind another window) or active (the launcher is the
// window in front and the player is using the PC). Called from the
// matchmaking poll thread: every call here is safe from any thread.
std::string WebViewHost::Impl::activity_state()
{
    if (game.running() || mintBridge.seconds_since_game_spoke() <= kGameHeartbeatSeconds) {
        return "game";
    }
    LASTINPUTINFO input{};
    input.cbSize = sizeof(input);
    if (GetLastInputInfo(&input) && GetTickCount() - input.dwTime >= kAwayAfterMs) {
        return "away";
    }
    const HWND window = hwnd;
    if (window == nullptr) {
        return "active";
    }
    if (IsIconic(window) || !IsWindowVisible(window)) {
        return "minimised";
    }
    const HWND front = GetForegroundWindow();
    if (front != nullptr && (front == window || GetAncestor(front, GA_ROOTOWNER) == window)) {
        return "active";
    }
    return "background";
}

MatchmakingSession::Config WebViewHost::Impl::matchmaking_config()
{
    MatchmakingSession::Config config;

    // Beside the other launcher-owned state files. This is what lets a
    // launcher closed and reopened mid-queue keep counting from when the
    // queue actually started rather than from when it was reopened.
    config.queueStampPath = module_directory() / "csgo_project_queue.cfg";

    // The community service when one is configured, otherwise the
    // coordinator -- which always hosts the matchmaking service too.
    config.baseUrl = [this]() {
        const std::string& serviceUrl = host.inventory().configured_service_url();
        return serviceUrl.empty() ? host.settings().coordinatorUrl : serviceUrl;
    };

    // These run on the matchmaking poll thread and on bridge workers, so
    // they read the locked identity copies, never status() or
    // current_player() directly: both are written on other threads
    // (sign-in and sign-out, a name change) and racing a std::string or a
    // pointer into a growing vector is a crash (sweep, 27 Sep 2026).
    config.identity = [this]() -> std::string {
        const unsigned long long steamId = host.inventory().identity_snapshot().steamId64;
        if (steamId != 0) {
            return std::to_string(steamId);
        }
        // Steam-registered accounts store their steam64 in the email field,
        // and the game server whitelists by that id -- so it stays the
        // matchmaking identity even when the Steam bridge is down.
        const ClientState::IdentitySnapshot player = host.state().identity_snapshot();
        if (!player.signedIn) {
            return std::string();
        }
        const unsigned long long fromEmail = steamid_from_email(player.email);
        return fromEmail != 0 ? std::to_string(fromEmail) : std::string();
        // GraphicalClient has a third branch here: a per-window "local:"
        // id so demo profiles can be matched against each other on one
        // machine. There is no demo sign-in on this front end, so there is
        // nothing for it to identify.
    };

    // The identity token the host issued this account: proof, sent with
    // every matchmaking request, that the request is really this player's.
    config.ptoken = [this]() -> std::string {
        unsigned long long steamId = host.inventory().identity_snapshot().steamId64;
        if (steamId == 0) {
            const ClientState::IdentitySnapshot player = host.state().identity_snapshot();
            steamId = player.signedIn ? steamid_from_email(player.email) : 0ULL;
        }
        return steamId != 0 ? host.inventory().identity_token_snapshot(steamId) : std::string();
    };

    config.country = []() -> std::string {
        static const std::string cached = []() {
            const GEOID nation = GetUserGeoID(GEOCLASS_NATION);
            if (nation == GEOID_NOT_AVAILABLE) {
                return std::string();
            }
            wchar_t code[8] = {};
            if (GetGeoInfoW(nation, GEO_ISO2, code, 8, 0) == 0) {
                return std::string();
            }
            std::string out;
            for (const wchar_t* c = code; *c != L'\0' && out.size() < 2; ++c) {
                if ((*c >= L'A' && *c <= L'Z') || (*c >= L'a' && *c <= L'z')) {
                    out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(*c))));
                }
            }
            return out.size() == 2 ? out : std::string();
        }();
        return cached;
    };

    config.activity = [this]() -> std::string {
        const LauncherActivity& activity = LauncherActivity::get();
        std::string lines = "activity=" + activity_state() + "\n";
        // Seconds since the keyboard or mouse was last touched anywhere on
        // the PC, the game included (19 Nov 2026). The host uses it to
        // skip the 10 minute "still searching?" question for a player who
        // is plainly at their PC: 415 searches in four weeks were dropped
        // by that question, many with the player sat in another window or
        // warming up in the game.
        {
            LASTINPUTINFO input{};
            input.cbSize = sizeof(input);
            if (GetLastInputInfo(&input)) {
                // 22 Dec 2026 (privacy): "here" or "away", not the number of
                // seconds. The host only asks whether it is under two minutes
                // (kAtPcIdleSeconds, 120), so 0 and 120 say all it uses.
                lines += GetTickCount() - input.dwTime < kAwayAfterMs ? "idle=0\n" : "idle=120\n";
            }
        }
#if defined(CS_VERSION)
        // 25 Oct 2026: which launcher this is. The host refuses searches
        // from launchers older than min_launcher_version (host_runtime.cpp).
        lines += std::string("launcher=") + CS_VERSION + "\n";
#endif
        // 23 Dec 2026: this PC cannot start the game, looked at while in a
        // party (below), so the party does not search until it is put right.
        const std::string cannotPlay = launch_check::remembered();
        if (!cannotPlay.empty()) {
            lines += "cannotPlay=" + cannotPlay + "\n";
        }
        const std::string screen = activity.screen();
        if (!screen.empty()) {
            lines += "screen=" + screen + "\n";
        }
        const std::string install = activity.install_id();
        if (!install.empty()) {
            lines += "install=" + install + "\n";
        }
        // Best ping to our game servers, from the last measurement.
        if (activity.ping_ms() >= 0) {
            lines += "ping=" + std::to_string(activity.ping_ms()) + "\n";
            lines += "loss=" + std::to_string(std::max(0, activity.loss_percent())) + "\n";
        }
        return lines;
    };

    config.displayName = [this]() -> std::string {
        const ClientState::IdentitySnapshot player = host.state().identity_snapshot();
        if (player.signedIn && !player.username.empty()) {
            return player.username;
        }
        const std::string persona = host.inventory().identity_snapshot().personaName;
        return persona.empty() ? std::string("Player") : persona;
    };

    return config;
}

// Queue / lobby poll. One second while there is something to watch -- a search
// running or a lobby live -- and five seconds otherwise, which is what lets a
// party member's search show up without the page asking.
void WebViewHost::Impl::start_matchmaking_poll()
{
    if (matchmakingThread.joinable()) {
        return;
    }
    matchmakingThread = spawn_guarded_thread("matchmaking-poll", [this]() {
        std::string fingerprint;
        // The public figures on their own (19 Dec 2026): see "mm.counts" below.
        std::string countsFingerprint;
        long long ownChangeAt = 0;
        bool seeded = false;
        std::string partyFingerprint;
        bool partySeeded = false;
        // What Discord was last told. Its own, because the fingerprint
        // above moves on things Rich Presence does not show -- see the
        // presence block below.
        std::string presenceFingerprint;
        // When the rating was last fetched from the Elo host. Epoch-zero
        // so the first pass always asks.
        std::chrono::steady_clock::time_point presenceRatingAt{};
        // The phase this thread last SAW, which is what the accept-match
        // sounds are sequenced against. Deliberately not seeded from
        // anywhere: a launcher that starts up into a live ready check
        // should hear its countdown, and an empty string is not
        // "ready_check", so it does.
        std::string previousPhase;
        // Whether the host was already asking "are you still searching?"
        // on the last read, so its sound plays once per prompt.
        bool previousConfirmPending = false;
        // The newest team chat message this thread has seen, and in which
        // lobby, so a teammate's message plays the message sound once --
        // and a launcher opened into a veto with chat already in it does
        // not play it for old lines.
        std::string previousChatLobby;
        long long previousChatLast = 0;
        // 18 Nov 2026: when this player last searched, was in a match or
        // had the game open (steady-clock seconds), for the "come and
        // play" pop-up. Starts at launch: opening the launcher is not
        // sitting in it.
        const auto steadySeconds = []() {
            return static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
        };
        long long busyAt = steadySeconds();
        long long launchCheckAt = 0;  // the last look at whether the game can start
        // The player's "idle_nudge" setting, read from the settings file
        // at most every 30 seconds rather than on every pass.
        bool nudgeAllowed = true;
        long long nudgeSettingReadAt = 0;

        while (!matchmakingStop.load()) {
            // Profiling build only: one zone per pass, ended before the wait.
            CS_ZONE_BEGIN(mmPassZone, "launcher.mm.Poll");
            maybe_measure_ping();
            bool fast = false;
            // Consumed here so a nudge arriving DURING this pass is not
            // thrown away: it re-arms the flag and the wait below returns
            // immediately instead of sleeping through the change.
            matchmakingNudged.store(false);

            {
                // No guard on sign-in: MatchmakingSession::refresh returns
                // false immediately, without touching the network, when
                // there is no identity yet. That means this thread starts
                // working the moment sign-in completes, with nothing extra
                // to wire up.
                std::string error;

                // SPEED (28 Sep 2026): the party and the queue are asked
                // for AT THE SAME TIME rather than one after the other.
                // Each is a round trip to the host, and asking in turn made
                // every pass -- and so every "match found" -- wait for both.
                // The answers are still handled below in the same order.
                std::string partyError;
                bool partyAnswered = false;
                std::thread partyAsk;
                // Joined on every way out of this block, so an exception
                // from the queue read can never leave the thread running.
                struct JoinOnExit {
                    std::thread& thread;
                    ~JoinOnExit()
                    {
                        if (thread.joinable()) {
                            thread.join();
                        }
                    }
                } joinPartyAsk{partyAsk};
                try {
                    partyAsk = std::thread([this, &partyAnswered, &partyError]() {
                        try {
                            partyAnswered = matchmaking.refresh_party(partyError);
                        } catch (...) {
                            partyAnswered = false;
                        }
                    });
                } catch (...) {
                    // No thread to be had: ask here, one after the other,
                    // exactly as before.
                    partyAnswered = matchmaking.refresh_party(partyError);
                }
                const bool stateAnswered = matchmaking.refresh(error);
                if (partyAsk.joinable()) {
                    partyAsk.join();
                }

                // The party goes round the same loop. An invite is the one
                // thing here that arrives entirely unprompted -- somebody
                // else acts and this client has to notice -- so it is
                // polled rather than left to a nudge, for the same reason
                // the queue is.
                if (partyAnswered) {
                    const mmproto::PartySnapshot party = matchmaking.party();
                    std::string next = party.partyId;
                    next += ':' + std::string(party.searching ? "1" : "0");
                    next += ':' + std::to_string(party.members.size());
                    for (const auto& member : party.members) {
                        // The name as well as the id (19 Dec 2026): a member
                        // who renames changes nothing else here, and the
                        // others kept the old name on screen.
                        next += '|' + member.first + '=' + member.second;
                    }
                    next += ":inv";
                    for (const auto& invite : party.invites) {
                        next += '|' + invite.first + '=' + invite.second;
                    }
                    // Invites this party sent: a decline or an accept
                    // elsewhere changes the leader's "waiting on" line.
                    next += ":sent";
                    for (const auto& sent : party.sent) {
                        next += '|' + sent.first + '=' + sent.second;
                    }
                    if (next != partyFingerprint) {
                        partyFingerprint = std::move(next);
                        if (partySeeded && bridge) {
                            bridge->emit("party.changed");
                        }
                    }
                    partySeeded = true;
                }

                // 23 Dec 2026: can this PC start the game? Looked at now and
                // then in a party (its leader presses Find Match, not this
                // player), and while a problem is standing, so it clears.
                if (launchCheckAt == 0 || steadySeconds() - launchCheckAt >= 30) {
                    if (matchmaking.party().in_party() || !launch_check::remembered().empty()) {
                        launchCheckAt = steadySeconds();
                        launch_check::remember(launch_check::look(host.state().game_item_count()).code);
                    }
                }

                if (stateAnswered) {
                    // 28 Dec 2026: an update list that came after the search went out.
                    if (search_steps::stop_outdated(matchmaking, search_steps::update_look())) {
                        log_info("matchmaking", "Search stopped: an update has been released.");
                    }
                    const mmproto::MatchmakingSnapshot snapshot = matchmaking.matchmaking();
                    // A ready check counts as something to watch: the
                    // popup shows a per-second countdown and a live
                    // accepted counter, and a five-second cadence under
                    // either of those is a clock that visibly stutters.
                    // Every second only while something on screen counts
                    // down or waits on this player: the queue, the ready
                    // check, the map ban and the map change. Not for a
                    // lobby that is "complete" or "failed" (22 Oct 2026):
                    // lobby_live() stays true for those for as long as the
                    // host keeps the lobby -- fifteen minutes to six hours
                    // after a match -- and every launcher polled the host
                    // every second for all of it, game running or not.
                    fast = snapshot.searching() || snapshot.ready_check() ||
                           snapshot.phase == "veto" || snapshot.phase == "changing_map";

                    // -- the accept-match sounds -------------------------
                    //
                    // Sequenced HERE rather than from the page. This
                    // thread is the one place that sees every phase
                    // transition exactly once and in order, whether or not
                    // the WebView has painted -- so the countdown cannot
                    // start twice, and it cannot still be running when the
                    // fanfare plays.
                    //
                    // That those two are never audible together is the
                    // whole requirement, and it holds because this is one
                    // if/else on one thread. Two components each deciding
                    // when to fire is how you get them overlapping on the
                    // one machine where the render landed late.
                    if (snapshot.phase != previousPhase) {
                        if (snapshot.ready_check()) {
                            // Also on the very first read: a launcher
                            // reopened into a live prompt is the case that
                            // needs the sound most.
                            sounds.play(SoundId::AcceptCountdown);
                            // And the part that does not depend on the
                            // speakers: flash, raise, notify.
                            if (hwnd != nullptr) {
                                PostMessageW(hwnd, WM_MATCH_ATTENTION, 0, 0);
                            }
                        } else {
                            if (previousPhase == "ready_check" && hwnd != nullptr) {
                                PostMessageW(hwnd, WM_MATCH_ATTENTION_END, 0, 0);
                            }
                            // Stop unconditionally on the way OUT of a
                            // ready check, whatever it turned into. A
                            // prompt that timed out or was declined drops
                            // back to searching, and a countdown still
                            // ticking over an empty queue is worse than no
                            // countdown at all.
                            if (previousPhase == "ready_check") {
                                sounds.stop(SoundId::AcceptCountdown);
                            }
                            // ...and only THEN the fanfare, which is the
                            // ordering the whole arrangement exists for.
                            // Guarded on previousPhase being non-empty so
                            // a launcher relaunched into a veto already in
                            // progress does not announce a match that was
                            // found ten minutes ago.
                            if (snapshot.phase == "veto" && !previousPhase.empty()) {
                                sounds.play(SoundId::MatchFound);
                            }
                        }
                        // -- faster into matches (18 Nov 2026) --------------
                        //
                        // Match found: open the game at its menu now, so
                        // it has loaded by the time the server is ready.
                        // Server ready: join by itself, exactly as pressing
                        // CONNECT does. Both only on a change this thread
                        // saw happen (previousPhase not empty), so a
                        // launcher opened into an old lobby does nothing,
                        // and both on their own thread: opening and joining
                        // the game can take seconds and must not hold up
                        // this poll.
                        if (!previousPhase.empty() && fast_join_enabled()) {
                            const bool found = (snapshot.phase == "veto" || snapshot.phase == "changing_map") &&
                                               (previousPhase == "ready_check" || previousPhase == "searching" ||
                                                previousPhase == "idle");
                            const bool ready = snapshot.phase == "complete" && snapshot.server_ready() &&
                                               (previousPhase == "changing_map" || previousPhase == "veto");
                            if (found) {
                                std::thread([this]() {
                                    try {
                                        std::string why;
                                        const bool opened = open_game_for_match(host, game, why);
                                        log_info("launch", std::string("match found: ") +
                                                               (opened ? why : "game not opened early (" + why + ")"));
                                    } catch (...) {
                                        log_info("launch", "match found: opening the game early failed");
                                    }
                                }).detach();
                            }
                            if (ready) {
                                std::thread([this]() {
                                    try {
                                        const MatchConnectResult joined = connect_to_match(host, game, matchmaking);
                                        log_info("launch", std::string("server ready, joined by itself: ") +
                                                               (joined.ok ? "" : "failed - ") + joined.message);
                                    } catch (...) {
                                        log_info("launch", "server ready: joining by itself failed");
                                    }
                                }).detach();
                            }
                        }
                        previousPhase = snapshot.phase;
                    }

                    // -- the "come and play" card (18 Nov 2026) ---------
                    //
                    // Thirty minutes in the launcher without searching,
                    // being in a match or having the game open, and enough
                    // people searching for a mode. It is only shown while
                    // the player is looking at the launcher (the window in
                    // front, PC in use): no notification and no flashing
                    // taskbar, so nothing reaches someone busy with
                    // something else. "Not now" keeps it away for an hour,
                    // and the Settings switch turns it off. See
                    // idle_nudge.hpp.
                    {
                        const long long nowSteady = steadySeconds();
                        if (nowSteady - nudgeSettingReadAt >= 30) {
                            nudgeAllowed = idle_nudge_enabled();
                            nudgeSettingReadAt = nowSteady;
                        }
                        const std::string activity = activity_state();
                        const bool busy = snapshot.searching() || snapshot.ready_check() ||
                                          snapshot.phase == "veto" || snapshot.phase == "changing_map" ||
                                          !snapshot.duelHold.empty() || activity == "game";
                        const int wingman = snapshot.wingmanSearching > 0 ? snapshot.wingmanSearching : 0;
                        const int others = wingman + 5 * (snapshot.teamsSearching > 0 ? snapshot.teamsSearching : 0);
                        const int competitive =
                            snapshot.playersSearching > others ? snapshot.playersSearching - others : 0;
                        // The mode nearest to filling, by share of its match.
                        const bool pickWingman = wingman * 10 >= competitive * 4 && wingman > 0;
                        const std::string mode = pickWingman ? "wingman" : "competitive";
                        const int searchingNow = pickWingman ? wingman : competitive;
                        const int neededNow = pickWingman ? 4 - (wingman % 4) : 10 - (competitive % 10);
                        const bool worthIt = pickWingman ? wingman >= kIdleNudgeWingmanMinimum
                                                         : competitive >= kIdleNudgeCompetitiveMinimum;
                        bool changed = false;
                        {
                            std::lock_guard<std::mutex> nudgeLock(idle_nudge_mutex());
                            IdleNudge& nudge = idle_nudge_state();
                            if (busy || !nudgeAllowed) {
                                if (busy) {
                                    busyAt = nowSteady;
                                }
                                if (nudge.pending) {
                                    nudge = IdleNudge{};  // playing now, or turned off
                                    changed = true;
                                }
                            } else if (nudge.pending) {
                                if (nowSteady - nudge.shownAt > kIdleNudgeLifetimeSeconds || !worthIt) {
                                    nudge = IdleNudge{};
                                    changed = true;
                                } else if (nudge.mode != mode || nudge.searching != searchingNow ||
                                           nudge.needed != neededNow) {
                                    // Keep the numbers on the card live.
                                    nudge.mode = mode;
                                    nudge.searching = searchingNow;
                                    nudge.needed = neededNow;
                                    changed = true;
                                }
                            } else if (nowSteady - busyAt >= kIdleNudgeAfterSeconds &&
                                       nowSteady >= idle_nudge_snooze_until() && activity == "active" &&
                                       worthIt) {
                                nudge.pending = true;
                                nudge.mode = mode;
                                nudge.searching = searchingNow;
                                nudge.needed = neededNow;
                                nudge.shownAt = nowSteady;
                                busyAt = nowSteady;  // the next one is thirty minutes away at the earliest
                                changed = true;
                                log_info("matchmaking", "Come and play card shown (" + mode + ", " +
                                                            std::to_string(searchingNow) + " searching).");
                            }
                        }
                        if (changed && bridge) {
                            bridge->emit("mm.idle-nudge");
                        }
                    }

                    // -- the "are you still searching?" prompt ----------
                    //
                    // The host asks after 10 minutes in the queue and drops
                    // the group if nobody answers, so play the queue warning
                    // the moment it appears, whichever page is open (or none).
                    // Also on the very first read, like the ready check: a
                    // launcher reopened into a live prompt needs it most.
                    // Stopped as soon as the prompt is answered or gone.
                    if (snapshot.confirmPending != previousConfirmPending) {
                        if (snapshot.confirmPending) {
                            sounds.play(SoundId::QueueWarning);
                            // And the part that does not depend on the
                            // speakers: the taskbar icon flashes.
                            if (hwnd != nullptr) {
                                PostMessageW(hwnd, WM_QUEUE_CONFIRM_ATTENTION, 0, 0);
                            }
                        } else {
                            sounds.stop(SoundId::QueueWarning);
                            // Not when a match was found in the same
                            // read: that flash belongs to the ready check
                            // (posted just above) and must keep going.
                            if (hwnd != nullptr && !snapshot.ready_check()) {
                                PostMessageW(hwnd, WM_QUEUE_CONFIRM_ATTENTION_END, 0, 0);
                            }
                        }
                        previousConfirmPending = snapshot.confirmPending;
                    }

                    // -- "tell me when it fills up" ----------------------
                    //
                    // Watched here for the same reason as the sounds: this
                    // thread sees every snapshot whether or not the page
                    // is open. Fires once, then switches itself off. A
                    // player who starts searching no longer needs telling.
                    {
                        int watching = fill_alert_mode().load();
                        if (watching != kFillAlertOff) {
                            if (snapshot.searching() || snapshot.ready_check() || snapshot.lobby_live()) {
                                fill_alert_mode().compare_exchange_strong(watching, kFillAlertOff);
                            } else {
                                const int wingman = snapshot.wingmanSearching > 0 ? snapshot.wingmanSearching : 0;
                                // League teams search as whole teams of
                                // five and never fill an ordinary match, so they
                                // are not counted towards one.
                                const int others = wingman + 5 * (snapshot.teamsSearching > 0 ? snapshot.teamsSearching : 0);
                                const int competitive = snapshot.playersSearching > others
                                                            ? snapshot.playersSearching - others
                                                            : 0;
                                const bool filling = watching == kFillAlertWingman
                                                         ? wingman >= kFillAlertWingmanThreshold
                                                         : competitive >= kFillAlertCompetitiveThreshold;
                                if (filling && fill_alert_mode().compare_exchange_strong(watching, kFillAlertOff) &&
                                    hwnd != nullptr) {
                                    PostMessageW(hwnd, WM_FILL_ALERT, static_cast<WPARAM>(watching), 0);
                                    if (bridge) {
                                        bridge->emit("mm.changed");
                                    }
                                }
                            }
                        }
                    }

                    // Everything the page renders. The turn deadline is in
                    // here so the veto clock cannot silently stop, and the
                    // ban count so each ban lands as its own change.
                    std::string next = snapshot.phase;
                    next += ':' + std::to_string(snapshot.queued);
                    next += '/' + std::to_string(snapshot.needed);
                    next += ':' + std::string(snapshot.confirmPending ? "1" : "0");
                    next += ':' + std::to_string(snapshot.confirmEndsAt);
                    // The accepted counter is in here so every player's
                    // popup moves the moment somebody else presses Accept
                    // -- that count IS the state during a ready check, and
                    // a fingerprint blind to it would leave nine popups
                    // frozen on "1 of 10".
                    next += ':' + std::to_string(snapshot.readyAccepted);
                    next += '/' + std::to_string(snapshot.readyTotal);
                    next += ':' + std::to_string(snapshot.readyEndsAt);
                    next += ':' + snapshot.lobbyId;
                    next += ':' + std::to_string(snapshot.turnEndsAt);
                    next += ':' + std::to_string(snapshot.banOrder.size());
                    // Team chat: a new message is a change the page has to
                    // show, so it moves the fingerprint too.
                    next += ':' + std::to_string(snapshot.chatLast);
                    // The names in the lobby (19 Dec 2026), so a player who
                    // renames shows up on everybody's screen. The other team
                    // is "Player 1" to "Player 5" here, which never moves.
                    for (std::size_t side = 0; side < snapshot.teamPlayers.size(); ++side) {
                        next += ':' + snapshot.teamNames[side];
                        for (const auto& player : snapshot.teamPlayers[side]) {
                            next += '|' + player.second;
                        }
                    }
                    // The live numbers on the Play screen. Without them a
                    // player sitting on Play (not searching) saw the
                    // online count, matches running, typical wait and
                    // "all servers are full" frozen at whatever they were
                    // when the page opened, because nothing else moved.
                    //
                    // Kept apart from the rest (19 Dec 2026) and told to the
                    // page as "mm.counts". They move whenever anybody at all
                    // comes online, searches or finishes, and as part of
                    // "mm.changed" each move made every launcher read its
                    // missions, team, rating notices and match history again.
                    std::string counts = std::to_string(snapshot.playersSearching);
                    counts += '/' + std::to_string(snapshot.playersInGame);
                    counts += '/' + std::to_string(snapshot.playersOnline);
                    counts += '/' + std::to_string(snapshot.matchesRunning);
                    counts += '/' + std::to_string(snapshot.typicalWait);
                    counts += '/' + std::to_string(snapshot.typicalWaitWingman);
                    counts += '/' + std::to_string(snapshot.serversBusy);
                    counts += '/' + std::to_string(snapshot.serversTotal);
                    counts += '/' + std::string(snapshot.serversFull ? "1" : "0");
                    counts += '/' + std::to_string(snapshot.wingmanSearching);
                    counts += '/' + std::string(snapshot.wingmanFull ? "1" : "0");
                    counts += '/' + std::to_string(snapshot.busyFrom);
                    counts += '/' + std::to_string(snapshot.busyTo);

                    // The message sound for a TEAMMATE'S new line. Never
                    // for your own, and never on the first read of a lobby.
                    if (snapshot.lobby_live() && !snapshot.lobbyId.empty() &&
                        snapshot.lobbyId == previousChatLobby &&
                        snapshot.chatLast > previousChatLast && !snapshot.chat.empty() &&
                        snapshot.chat.back().senderId != matchmaking.identity()) {
                        sounds.play(SoundId::Message);
                    }
                    previousChatLobby = snapshot.lobbyId;
                    previousChatLast = snapshot.chatLast;

                    // A best of three is scored map by map inside one live
                    // lobby, so the page is also told once a minute while a
                    // match is on. Missions and rating then move between maps.
                    const bool countsMoved = counts != countsFingerprint;
                    countsFingerprint = std::move(counts);
                    const bool matchMinute = snapshot.phase == "complete" && steadySeconds() - ownChangeAt >= 60;

                    // An honour duel starting, ending or stopping the party's search.
                    next += '/' + snapshot.duelHold + '/' + snapshot.duelHoldId + '/' +
                            (snapshot.duelHoldLive ? "1" : "0") + '/' + snapshot.duelHoldName + '/' +
                            snapshot.duelStoppedBy + '/' + std::to_string(snapshot.duelStoppedAt) + '/' +
                            snapshot.duelMate + '/' + std::to_string(snapshot.duelMateMinutes);
                    // Players getting into the match, and a game that cannot start.
                    next += '/' + std::to_string(snapshot.joinHere) + '/' + std::to_string(snapshot.joinExpected) +
                            '/' + launch_check::remembered();

                    if (next != fingerprint || matchMinute) {
                        ownChangeAt = steadySeconds();
                        fingerprint = std::move(next);
                        // The first read only seeds: the page fetches the
                        // state itself when it mounts.
                        if (seeded && bridge) {
                            bridge->emit("mm.changed");
                        }
                        seeded = true;
                    } else {
                        // THE RECOVERY NUDGE, and the reason it is
                        // unconditional during a ready check.
                        //
                        // A fingerprint that does not move emits nothing,
                        // which is right for an idle queue and wrong for
                        // the one phase with a deadline on it. During a
                        // ready check where nobody has accepted yet, every
                        // field above is constant -- phase, the counts,
                        // readyEndsAt -- so the page got ONE nudge and
                        // then silence. If its read of that nudge failed,
                        // nothing ever told it to try again, and the
                        // player sat looking at no prompt until the check
                        // expired. That is the "accept match did not pop
                        // up" report.
                        //
                        // So while the prompt is live, say so every pass.
                        // It costs one event a second for at most twenty
                        // seconds, and mm/state now answers it from this
                        // thread's own snapshot without touching the
                        // network -- so a page that missed the transition
                        // recovers within a second, every time.
                        if (seeded && bridge && snapshot.ready_check()) {
                            bridge->emit("mm.changed");
                        } else if (seeded && bridge && countsMoved) {
                            bridge->emit("mm.counts");
                        }
                        seeded = true;
                    }

                    // -- Discord Rich Presence ------------------------
                    //
                    // Driven from HERE, off the snapshot this thread has
                    // already fetched, rather than from a poll of its
                    // own. This loop is the only place in the launcher
                    // that knows the phase moved, and it knows within a
                    // second; a presence updater with its own timer would
                    // be a second poller asking the host the same
                    // question, and it would always be a beat behind the
                    // page.
                    //
                    // Guarded by its own fingerprint because the SDK does
                    // real work on every publish. The mm fingerprint
                    // above moves on things Discord does not show -- a
                    // ban landing, the accepted counter ticking -- and
                    // republishing an identical activity once a second
                    // for the length of a veto is pure noise on the wire.
                    if (discord_status::running()) {
                        const mmproto::PartySnapshot party = matchmaking.party();
                        std::string presenceNext = snapshot.phase;
                        // The mode Discord names (19 Nov 2026): the Major
                        // and league team matches by name, then whatever
                        // the host says the queue or lobby is.
                        const std::string presenceMode =
                            snapshot.major ? std::string("major")
                            : (snapshot.teamMatch || snapshot.teamQueue) ? std::string("league")
                            : snapshot.mode;
                        presenceNext += '|' + presenceMode;

                        if (snapshot.lobby_live()) {
                            // The map is decided by the veto, so it only
                            // exists once one map survives. Until then
                            // this is still "in a match" with no map,
                            // which is exactly what the player sees.
                            const int decided = snapshot.decider_index();
                            const std::string map =
                                (decided >= 0 && decided < static_cast<int>(snapshot.maps.size()))
                                    ? snapshot.maps[static_cast<std::size_t>(decided)]
                                    : std::string();
                            presenceNext += '|' + map;
                            presenceNext += '|' + snapshot.lobbyId;

                            // THE SCORE AND THE PLAYER'S OWN K/A/D, from
                            // the game (game_state_feed). Both are in the
                            // fingerprint so a kill or a round won sends
                            // a new presence; discord_status holds them
                            // back to one update every few seconds, so a
                            // fast round cannot get the pipe dropped.
                            // Not while a clip is filming: that game is
                            // playing back an old match, not this one.
                            //
                            // 19 Nov 2026: never CT or T. The teams go by
                            // the names the launcher gives them ("Team
                            // the owner", or a league team's own name), the
                            // player's own team first.
                            std::string liveScore;
                            std::string liveKad;
                            if (!clips::busy()) {
                                const game_state_feed::Live live = game_state_feed::current();
                                const std::size_t mineIndex =
                                    static_cast<std::size_t>(snapshot.myTeam == 1 ? 1 : 0);
                                std::string mineName = snapshot.teamNames[mineIndex];
                                std::string theirName = snapshot.teamNames[1 - mineIndex];
                                if (mineName.empty()) {
                                    mineName = snapshot.teamMatchMine;
                                }
                                if (theirName.empty()) {
                                    theirName = snapshot.teamMatchOpponent;
                                }
                                liveScore = game_state_feed::score_with_teams(live, mineName, theirName);
                                liveKad = game_state_feed::kad_line(live);
                            }
                            presenceNext += '|' + liveScore;
                            presenceNext += '|' + liveKad;
                            if (presenceNext != presenceFingerprint) {
                                // serverReadyAt, not "now": it is when the
                                // MATCH started, and Discord counts up
                                // from whatever it is given. Passing the
                                // current time would restart the elapsed
                                // timer on every republish.
                                // Turned into this PC's clock: Discord
                                // counts from the PC's clock, and the
                                // host's can be minutes away from it.
                                discord_status::set_in_game(map, liveScore, snapshot.lobbyId,
                                                            snapshot.serverReadyAt > 0
                                                                ? snapshot.serverReadyAt - snapshot.hostClockOffset
                                                                : 0,
                                                            liveKad, presenceMode);
                            }
                        } else if (snapshot.ready_check()) {
                            if (presenceNext != presenceFingerprint) {
                                discord_status::set_match_found(presenceMode);
                            }
                        } else if (snapshot.searching()) {
                            // How long they have been searching, on this
                            // PC's clock (Discord counts from it), and the
                            // party searching with them.
                            const long long searchStarted =
                                snapshot.searchStartedAt > 0
                                    ? snapshot.searchStartedAt - snapshot.hostClockOffset
                                    : 0;
                            const int partyMax = presenceMode == "wingman" ? 2 : 5;
                            const int partySize =
                                party.in_party() ? static_cast<int>(party.members.size()) : 0;
                            presenceNext += '|' + std::to_string(searchStarted);
                            presenceNext += '|' + party.partyId;
                            presenceNext += '|' + std::to_string(partySize);
                            if (presenceNext != presenceFingerprint) {
                                discord_status::set_queueing(presenceMode, searchStarted,
                                                             party.partyId, partySize,
                                                             partySize > 0 ? partyMax : 0);
                            }
                        } else if (party.in_party()) {
                            presenceNext += '|' + party.partyId;
                            presenceNext += '|' + std::to_string(party.members.size());
                            if (presenceNext != presenceFingerprint) {
                                // Five, because that is a CS:GO Project
                                // team. The party card shows the same cap.
                                discord_status::set_party(
                                    party.partyId, static_cast<int>(party.members.size()), 5);
                            }
                        } else {
                            if (presenceNext != presenceFingerprint) {
                                discord_status::set_launcher();
                            }
                        }
                        presenceFingerprint = std::move(presenceNext);

                        // THE RATING, FROM THE ELO HOST, NOT FROM LOCAL
                        // STATE.
                        //
                        // This used to read ClientState's strikeRating and
                        // send an empty rank, and both were wrong on
                        // screen: Discord showed "Unranked • SR 1000" for
                        // a player the launcher itself was showing as D1
                        // with 1129. ClientState's copy is a local mirror
                        // that only moves when adopt_skill_rating happens
                        // to be called, so on most sessions it is still
                        // the starting 1000 -- and the rank NAME is not in
                        // that struct at all, which is why nothing could
                        // have filled it in.
                        //
                        // /v1/elo/profile is the same endpoint elo/ratings
                        // uses for the scoreboard and the Rankings page,
                        // and it answers with both halves: the real rating
                        // and the tier string from rank_tier_for_rating.
                        // Asking it is what makes the presence agree with
                        // the rest of the launcher, because it is
                        // literally the same answer.
                        //
                        // ONCE A MINUTE, not once a pass. A rating moves
                        // when a match ends; this loop runs every second
                        // while queueing. The 3s timeout is the one
                        // elo/ratings uses, and a failure just leaves the
                        // last good value in place.
                        const auto nowSteady = std::chrono::steady_clock::now();
                        if (nowSteady - presenceRatingAt >= std::chrono::seconds(60)) {
                            presenceRatingAt = nowSteady;
                            const unsigned long long me =
                                host.inventory().status().steamId64;
                            const std::string& serviceUrl =
                                host.inventory().configured_service_url();
                            const std::string eloBase = serviceUrl.empty()
                                ? host.settings().coordinatorUrl : serviceUrl;
                            if (me != 0 && !eloBase.empty()) {
                                const HttpResponse profileResponse = http_get_url(
                                    eloBase + "/v1/elo/profile?steamId=" +
                                        std::to_string(me), 3000);
                                if (profileResponse.success && profileResponse.statusCode == 200) {
                                    std::string profileError;
                                    const json::Value profile =
                                        json::parse(profileResponse.body, profileError);
                                    // ratingVisible is false while a
                                    // player is in placements, and the
                                    // service withholds the number on
                                    // purpose. Showing nothing is the
                                    // truth there; inventing a rating
                                    // would not be.
                                    if (profileError.empty() && profile["ok"].as_bool() &&
                                        profile["ratingVisible"].as_bool()) {
                                        discord_status::set_rating(
                                            profile["rankTier"].as_string(),
                                            static_cast<int>(
                                                profile["skillRating"].as_integer(0)));
                                    }
                                }
                            }
                        }
                    }
                }
                // A failed refresh deliberately does NOT clear the
                // fingerprint. The host being briefly unreachable is not a
                // state change, and announcing one would make the page
                // re-read into the same failure.
            }

            CS_ZONE_END(mmPassZone);
            std::unique_lock<std::mutex> lock(matchmakingWakeMutex);
            matchmakingWake.wait_for(lock, std::chrono::seconds(fast ? 1 : 5),
                                     [this]() {
                                         return matchmakingStop.load() || matchmakingNudged.load();
                                     });
        }
    });
}

void WebViewHost::Impl::wake_matchmaking_poll()
{
    matchmakingNudged.store(true);
    matchmakingWake.notify_all();
}

}  // namespace cs

#endif  // CS_HAVE_WEBVIEW2
