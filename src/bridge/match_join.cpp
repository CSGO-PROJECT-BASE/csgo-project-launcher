// ---------------------------------------------------------------------------
// Getting the game onto a server: joining the match that was found, joining a server from the Servers
// tab, opening the game early for a match, and playing a recording in the open game.
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

#include "csgo_project/fps_share.hpp"
#include "csgo_project/game_failed_report.hpp"

namespace cs {
namespace bridge {

void report_launch_failure(const std::string& steamId, bool forMatch, const std::string& message)
{
    const LauncherActivity& activity = LauncherActivity::get();
#if defined(CS_VERSION)
    const std::string version = CS_VERSION;
#else
    const std::string version = "unknown";
#endif
    activity.post_event("game_event",
                        "{\"kind\":\"launch_failed\",\"installId\":" + LauncherActivity::json_string(activity.install_id()) +
                            ",\"steamId\":" + LauncherActivity::json_string(steamId) +
                            ",\"version\":" + LauncherActivity::json_string(version) +
                            ",\"inMatch\":" + (forMatch ? "true" : "false") +
                            ",\"reason\":" + LauncherActivity::json_string(message.substr(0, 96)) + "}");
}

// Puts the player's game on a casual server from the Servers tab
// (servers/join). The open game is asked first; failing that it is started
// with the server to go to.
void join_server_in_game(AppHost& host, GameProcess& game, const std::string& connect,
                         const std::string& name, Responder responder)
{
    fps_share::handed_over_join();  // FPS sharing: what this join is (23 Dec 2026)
    if (game.delayed_join_pending()) {
        responder.fail("The game is already starting to join a server. Try again in a moment.");
        return;
    }
    const GameLaunchSettings settings = GameLaunchSettings::load();
    // The open game joins without being closed, as admin/server-connect
    // and mm/connect. No match, so nothing is recorded.
    game.set_match_recording(false, std::string());
    static constexpr DWORD kJoinOpenGameTimeoutMs = 20000;
    const GameJoinResult joined = game.join_in_running_game(connect, kJoinOpenGameTimeoutMs);
    json::Value payload = json::Value::object();
    if (joined.joined) {
        payload.set("message", "Joining " + name + " in the game you already have open...");
        responder.ok(std::move(payload));
        return;
    }
    if (joined.busy && joined.gameOpenSeconds < 240) {
        game.join_when_settled(settings, host.state(), connect);
        payload.set("message", "The game is still loading. It joins " + name + " by itself once it is ready.");
        responder.ok(std::move(payload));
        return;
    }
    // 25 Oct 2026: busy but open a while (loading a map, say). A minute to
    // answer before it is treated as frozen, instead of closing it now.
    if (joined.busy) {
        game.join_when_settled(settings, host.state(), connect, 60);
        payload.set("message", "The game is busy. It joins " + name + " by itself as soon as it answers.");
        responder.ok(std::move(payload));
        return;
    }
    log_info("launch", "servers tab: not joining in an open game (" + joined.why
                           + "); starting the game for " + name);
    static constexpr DWORD kGameCloseTimeoutMs = 15000;
    const GameCloseResult closed = game.close_running(settings, kGameCloseTimeoutMs);
    if (!closed.allExited) {
        responder.fail("The game is still closing. Try again in a moment.");
        return;
    }
    const bool waitAtMenu = GameProcess::open_game_join_works();
    const GameLaunchResult result = game.launch(
        settings, host.state(), waitAtMenu ? std::string() : "+connect " + connect);
    if (!result.success) {
        responder.fail(result.message);
        return;
    }
    if (waitAtMenu) {
        game.join_when_settled(settings, host.state(), connect);
    }
    payload.set("message", (waitAtMenu
        ? "Starting the game. It joins " + name + " by itself a few seconds after it opens."
        : "Starting the game and joining " + name + "..."));
    responder.ok(std::move(payload));
}

}  // namespace bridge

using namespace bridge;

// Plays one of the player's recordings in the open game, with the same safety
// steps as the Demos page's Watch button (8 Dec 2026, for the game's own Case
// Watch panel, which lists the recordings in csgo\cs_recordings). `file` is the
// name demos::list gave.
bool play_recording_in_open_game(AppHost& host, GameProcess& game, MatchmakingSession& matchmaking,
                                 const std::string& file, std::string& message)
{
    if (clips::busy()) {
        message = "A highlight clip is being made in the background. Try again in a minute or two.";
        return false;
    }
    const mmproto::MatchmakingSnapshot snapshot = matchmaking.matchmaking();
    if (snapshot.ready_check() || snapshot.phase == "veto" || snapshot.phase == "changing_map" ||
        snapshot.phase == "complete") {
        message = "You are in a match right now. Watch recordings once it is over.";
        return false;
    }
    const GameLaunchSettings settings = GameLaunchSettings::load();
    const std::filesystem::path path = demos::demo_path(settings, file);
    if (path.empty()) {
        message = "That recording is not on this PC any more.";
        return false;
    }
    const demos::Header header = demos::read_header(path);
    if (!header.ok) {
        message = "That file is not a match recording the game can play.";
        return false;
    }
    if (header.seconds <= 0.0) {
        message = "That match is still being recorded.";
        return false;
    }
    const InventoryManager::Status& account = host.inventory().status();
    const demos::Prepared prepared = demos::prepare_to_watch(
        settings, path, server_baselines_asker(host, account.steamId64, header.map, demos::ended_at(path)));
    if (!prepared.ok) {
        message = prepared.error;
        return false;
    }
    const std::string sent = game.send_to_open_game("playdemo " + prepared.playName + "\n");
    if (sent != "sent") {
        message = sent == "filming" ? "A highlight clip is being made in the background. Try again once it is done."
                                    : "The game could not be told to play it. Use Watch on the launcher's Demos page.";
        return false;
    }
    log_info("core", "demos: the game's Case Watch panel played " + prepared.playName);
    message = prepared.note.empty() ? std::string("Opening the recording.") : prepared.note;
    return true;
}

MatchConnectResult connect_to_match(AppHost& host, GameProcess& game, MatchmakingSession& matchmaking)
{
    const mmproto::MatchmakingSnapshot snapshot = matchmaking.matchmaking();
    if (!snapshot.server_ready()) {
        // The host's own sentence where it sent one. It knows whether
        // the pool was busy, unreachable or empty; the launcher does
        // not, and "timed out" was a guess that happened to be wrong
        // for every case except an actual timeout.
        const std::string why = trim_copy(snapshot.serverMessage);
        return {false, snapshot.server_failed()
            ? (why.empty() ? std::string("This match was cancelled before a server was ready. Please search again.")
                           : "This match was cancelled: " + why + " Please search again.")
            : std::string("The server is still preparing the match - connect unlocks once the map change is confirmed.")};
    }
    const std::string serverIp = matchmaking.server_ip();
    if (serverIp.empty()) {
        // Should now be unreachable: the host refuses to call a lobby
        // "complete" without an address (MatchmakingService::
        // finalize_match_locked). Kept as a backstop against an older
        // host, and worded as what it is -- the host said ready and
        // then sent no address -- rather than blaming its config file,
        // which is what the previous wording did and which sent one
        // admin looking through a cfg that was correct all along.
        return {false, "The host reported this match ready but sent no server address. "
                       "Its matchmaking log has the reason."};
    }

    // The game was started for this match a moment ago and is being
    // left open for ten seconds before it joins (see
    // GameProcess::join_when_settled). A second press must not send
    // it there early or start anything else.
    if (game.delayed_join_pending()) {
        json::Value payload = json::Value::object();
        payload.set("message", "The game is starting. It joins the match by itself a few "
                               "seconds after it opens.");
        payload.set("processId", static_cast<long long>(game.process_id()));
        return {true, payload["message"].as_string()};
    }

    const GameLaunchSettings settings = GameLaunchSettings::load();

    // A League match: put both teams' logos where the
    // game's scoreboard looks for them, BEFORE the game joins.
    // Best effort -- a logo that cannot be fetched or written is a
    // blank on the board, never a refused connect.
    if (snapshot.teamMatch) {
        std::string note;
        team_logo_files::install(host, std::filesystem::u8path(trim_copy(settings.executablePath)),
                                 {snapshot.teamMatchMineId, snapshot.teamMatchOpponentId}, note);
        log_info("team", "league logos: " + note);
    }

    // THE OPEN GAME JOINS, WITHOUT BEING CLOSED (7 Oct 2026). A game
    // this launcher started and is still watching is simply told to
    // connect. Closing it and starting it again for every match was
    // getting players kicked with "No Steam logon" -- see
    // GameProcess::join_in_running_game for why. When the open game
    // cannot be told (it was started by hand, it is frozen, it will
    // not take the instruction) the old way below still runs, so the
    // worst case is exactly what happened before.
    // 11 Oct 2026: the match recording starts with the join, under
    // the map the veto chose (see GameProcess::set_match_recording).
    {
        const int decider = snapshot.decider_index();
        game.set_match_recording(settings.recordMatches,
                                 decider >= 0 && static_cast<std::size_t>(decider) < snapshot.maps.size()
                                     ? engine_map_for(snapshot.maps[static_cast<std::size_t>(decider)])
                                     : std::string());
    }
    // FPS sharing (23 Dec 2026): this game's figures belong to the match.
    {
        const int decider = snapshot.decider_index();
        const bool wingman = snapshot.mode == "wingman";
        fps_share::handed_over(wingman ? "wingman" : "5v5",
                               decider >= 0 && static_cast<std::size_t>(decider) < snapshot.maps.size()
                                   ? engine_map_for(snapshot.maps[static_cast<std::size_t>(decider)])
                                   : std::string());
    }
    static constexpr DWORD kJoinOpenGameTimeoutMs = 20000;
    // Asked before the join, because the join is what changes the answer.
    const GameJoinResult joined = game.join_in_running_game(serverIp, kJoinOpenGameTimeoutMs);
    if (joined.joined) {
        log_info("launch", "match joined in the game that was already open");
        json::Value payload = json::Value::object();
        payload.set("message", "Joining the match in the game you already have open...");
        payload.set("processId", static_cast<long long>(game.process_id()));
        return {true, payload["message"].as_string()};
    }
    // STILL LOADING IS NOT FROZEN (10 Oct 2026). A game this launcher
    // started a few minutes ago that does not answer is nearly always
    // still loading. Closing it and starting it again only starts the
    // same long load over, and the player never gets in. It is left
    // to load and joins by itself once it has settled at the menu.
    if (joined.busy && joined.gameOpenSeconds < 240) {
        log_info("launch", "the game is still loading (open " + std::to_string(joined.gameOpenSeconds)
                               + " seconds); it joins the match by itself once it has settled");
        game.join_when_settled(settings, host.state(), serverIp);
        json::Value payload = json::Value::object();
        payload.set("message", "The game is still loading. It joins the match by itself "
                               "once it is ready.");
        payload.set("processId", static_cast<long long>(game.process_id()));
        return {true, payload["message"].as_string()};
    }
    // 25 Oct 2026: busy but open a while -- loading a deathmatch map
    // while the player waited for a match, say. It used to be closed
    // on the spot, and the restart is the slowest way into a match
    // nine other people are waiting in. Now it gets a minute to
    // answer, and is only closed and started again if it stays frozen.
    if (joined.busy) {
        log_info("launch", "the open game is busy (open " + std::to_string(joined.gameOpenSeconds)
                               + " seconds); giving it a minute to answer before starting it again");
        game.join_when_settled(settings, host.state(), serverIp, 60);
        json::Value payload = json::Value::object();
        payload.set("message", "The game is busy. It joins the match by itself as soon as it answers.");
        payload.set("processId", static_cast<long long>(game.process_id()));
        return {true, payload["message"].as_string()};
    }
    log_info("launch", "not joining in an open game (" + joined.why
                           + "); starting the game for this match");

    // A game that is open but cannot be told to join is closed and
    // started again with the connect address. Players were being told
    // to close it themselves -- and by the time they had found the
    // window, quit to the menu and quit again, the connect window had
    // run out on a match nine other people were sitting in. See
    // GameProcess::close_running for what counts as "the game".
    //
    // The wait is bounded: a copy that will not die inside it is
    // reported rather than launched over, because the runtime refuses
    // a second instance and the failure would come back as a launch
    // error that names the wrong problem.
    static constexpr DWORD kGameCloseTimeoutMs = 15000;
    const GameCloseResult closed = game.close_running(settings, kGameCloseTimeoutMs);
    if (!closed.allExited) {
        return {false, "The game is still closing. Press Connect again in a moment."};
    }

    // A FRESH START WAITS AT THE MENU BEFORE IT JOINS (7 Oct 2026).
    // The game is started without the server on its start-up line,
    // left open for ten seconds, and then told to join -- because a
    // game that joins in its first seconds is the one Steam is slow
    // to confirm. Only while the game is known to take that
    // instruction; once one has refused it, the server goes on the
    // start-up line as it always did.
    const bool waitAtMenu = GameProcess::open_game_join_works();
    const GameLaunchResult result = game.launch(
        settings, host.state(), waitAtMenu ? std::string() : game.join_record_args() + "+connect " + serverIp);
    if (!result.success) {
        report_launch_failure(matchmaking.identity(), true, result.message);
        // So a game that would not start is not taken for not turning up
        // (23 Dec 2026). Sent by the window's own tick.
        game_failed_report::note(matchmaking.identity(), snapshot.lobbyId, "launch_failed");
        return {false, result.message};
    }
    if (waitAtMenu) {
        game.join_when_settled(settings, host.state(), serverIp);
    }
    json::Value payload = json::Value::object();
    payload.set("message", std::string(waitAtMenu
        ? (closed.closed > 0
               ? "Closed the running game and started it again. It joins the match by "
                 "itself a few seconds after it opens."
               : "Starting the game. It joins the match by itself a few seconds after "
                 "it opens.")
        : (closed.closed > 0
               ? "Closed the running game - reconnecting to the match server..."
               : "Connecting to the match server...")));
    payload.set("processId", static_cast<long long>(game.process_id()));
    return {true, payload["message"].as_string()};
}

bool fast_join_enabled()
{
    const auto values = read_launcher_config(controller_config_path());
    const auto found = values.find("fast_join");
    return found == values.end() || trim_copy(found->second) != "0";
}

bool idle_nudge_enabled()
{
    const auto values = read_launcher_config(controller_config_path());
    const auto found = values.find("idle_nudge");
    return found == values.end() || trim_copy(found->second) != "0";
}

// Opens the game at its main menu for a match that has just been found, so it
// has finished loading by the time the server is ready (18 Nov 2026).
bool open_game_for_match(AppHost& host, GameProcess& game, std::string& why)
{
    const GameLaunchSettings settings = GameLaunchSettings::load();
    if (game.running() || game.delayed_join_pending() || game.any_running(settings)) {
        why = "the game is already open";
        return false;
    }
    // A game that cannot be told to join would be closed and started again
    // by CONNECT, so opening it now would only make the wait longer.
    if (!GameProcess::open_game_join_works()) {
        why = "the open game cannot be told to join on this PC";
        return false;
    }
    std::string problem;
    if (!game_path_ready_for_launch(settings, problem)) {
        why = problem;
        return false;
    }
    const GameLaunchResult result = game.launch(settings, host.state(), std::string());
    if (!result.success) {
        why = result.message;
        return false;
    }
    why = "opened the game at its menu";
    return true;
}

}  // namespace cs
