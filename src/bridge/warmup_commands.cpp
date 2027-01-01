// ---------------------------------------------------------------------------
// Warm-up routines: "warmup/...".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

#include "csgo_project/fps_share.hpp"
#include "csgo_project/names_when_aiming.hpp"

#include "csgo_project/warmup_movements.hpp"

#include <atomic>
#include <algorithm>
#include <cctype>
#include <mutex>
#include <random>

namespace cs {
namespace bridge {

namespace {

// My movements (22 Dec 2026): warmup_movements.json is read and written from
// several bridge threads (the page's three-second status look, start, and
// the page's own buttons), one at a time.
std::mutex& moves_lock()
{
    static std::mutex lock;
    return lock;
}

// Set when a damaged movements file was removed, until the page is told.
std::atomic<bool> g_damagedRemoved{false};

// the owner (22 Dec 2026): a damaged movements file is removed and the player
// told, so saving works again straight away. Called with moves_lock held.
void drop_damaged_moves(const std::filesystem::path& file)
{
    if (warmup::remove_damaged_moves(file)) {
        g_damagedRemoved = true;
        log_warn("warmup", "the movements file was damaged, so it was removed; the player is told to record again");
    }
}

// Movements kept or deleted in the game since the last look go into the file.
int harvest_moves(const std::filesystem::path& csgo, const std::filesystem::path& file)
{
    std::lock_guard<std::mutex> hold(moves_lock());
    drop_damaged_moves(file);
    const int changes = warmup::harvest_moves(csgo, file);
    if (changes > 0) {
        log_info("warmup", "took " + std::to_string(changes) + " movement changes from the game");
    } else if (changes == -2) {
        // Review round 3: the file is kept as it is. Said once a run, not on
        // every three-second look.
        static bool said = false;
        if (!said) {
            said = true;
            log_warn("warmup", "the movements file is there but could not be read; it is left as it is");
        }
    } else if (changes < 0) {
        log_warn("warmup", "could not save movements from the game; trying again on the next look");
    }
    return changes;
}

// 4 Dec 2026, play test: right after the game was closed to free its memory,
// warm-up start still found it "open" (the closed game stays in Windows'
// process list for a moment while other threads let go of it) and told the
// player "The game is open, but it was not started from the launcher". So
// after closing, this waits up to ten seconds for it to be really gone.
static void wait_until_game_gone(GameProcess& game, const GameLaunchSettings& settings)
{
    for (int i = 0; i < 40 && game.any_running(settings); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
}

// 1 Dec 2026: the memory watch for a warm-up routine that moves between maps.
//
// WHY. The game is a 32-bit program with 4 GB to use. It keeps some memory from
// every map it loads, and the first map of a game already takes it down to
// about 940 MB free. Each later map took another 176 to 558 MB in testing, and
// the game closes itself once it is below about 600 MB. So a routine on three
// or four maps (the library's prefire tour, say) would crash part way through.
//
// HOW. The routine writes "WU|<token>|change|<drill>|<map>" to its console log
// five seconds before it changes map. This thread reads the log once a second.
// When a change line comes and the GC's last memory line says the game has
// less than kRestartBelowMb left, the game is closed and a fresh one started.
// The fresh game runs cs_routine_resume.cfg, which starts the routine again
// from that drill on the new map, so the player carries on where they were.
// The console log is added to, not replaced, so the results page still sees
// every drill.
//
// It stops when the routine ends, when the game has been closed by the player
// for a minute, or after six hours.
// The newest routine started from this launcher (23 Dec 2026, review round
// 1): an older routine's watcher must not take our line out of
// gamemode_casual_server.cfg from under a newer one.
std::atomic<long long>& latest_routine()
{
    static std::atomic<long long> token{0};
    return token;
}

// Our line in gamemode_casual_server.cfg goes again once the routine is
// over, however the watcher ends, unless a newer routine has started since.
struct TakeAwayOurLine {
    std::filesystem::path csgo;
    long long token;
    ~TakeAwayOurLine()
    {
        if (latest_routine().load() == token) {
            warmup::quiet_map_start_remove(csgo);
        }
    }
};

// Watches how much memory the game has left during a routine, and starts it
// afresh in time.
void watch_routine_memory(AppHost& host, GameProcess& game, const GameLaunchSettings& settings,
                          const std::filesystem::path& csgo, long long token, bool backToMenu)
{
    const TakeAwayOurLine takeAway{csgo, token};
    const int kRestartBelowMb = 1200;
    std::size_t seen = 0;
    int gone = 0;
    const auto begin = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - begin < std::chrono::hours(6)) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        const warmup::LogWatch watch = warmup::watch_log(csgo, token);
        if (watch.ended) {
            // Review round 1 (23 Dec 2026): a routine that goes back to the
            // menu keeps its bots still for the 8 seconds of "Routine
            // complete". If the player left the map in that time the
            // routine could not put the bot settings back, so the launcher
            // does, once that time is over, unless a newer routine began.
            std::this_thread::sleep_for(std::chrono::seconds(12));
            // Only for a routine that goes back to the menu (review round 2):
            // a player who stays on the map to practise keeps the cheats on.
            if (backToMenu && latest_routine().load() == token && game.any_running(settings)) {
                game.send_to_open_game("bot_stop 0; bot_dont_shoot 0; sv_cheats 0\n");
            }
            return;
        }
        if (!game.any_running(settings)) {
            if (++gone >= 60) {
                return;
            }
            continue;
        }
        gone = 0;
        if (watch.changes.size() <= seen) {
            continue;
        }
        seen = watch.changes.size();
        const warmup::MapChange change = watch.changes.back();
        // Live from the game itself, not the GC's once-a-minute line, which
        // can be from before the map loaded. The GC's line is the fallback.
        int freeMb = game.free_memory_mb(settings);
        if (freeMb < 0) {
            freeMb = warmup::game_free_mb(csgo);
        }
        if (freeMb < 0 || freeMb >= kRestartBelowMb) {
            log_info("core", "warm-up: the routine is moving to " + change.map + " with " +
                                 std::to_string(freeMb) + " MB of memory free, so the game carries on");
            continue;
        }
        log_info("core", "warm-up: the routine is moving to " + change.map + " with only " +
                             std::to_string(freeMb) + " MB of memory free, so the game is restarted first");
        if (!warmup::write_resume_config(csgo, token, change.index, change.map, settings.warmupQuietLog)) {
            log_warn("core", "warm-up: could not write the resume config, so the game changes map itself");
            continue;
        }
        game.close_running(settings, 15000);
        wait_until_game_gone(game, settings);
        const GameLaunchResult result = game.launch(settings, host.state(), std::string());
        if (!result.success) {
            log_warn("core", "warm-up: the fresh game would not start: " + result.message);
            return;
        }
        fps_share::handed_over("other", std::string());  // FPS sharing: a warm-up is never sent
        const std::string command = std::string("exec ") + warmup::kResumeConfig + "\n";
        const auto launched = std::chrono::steady_clock::now();
        auto lastSent = launched - std::chrono::hours(1);
        bool resumed = false;
        while (std::chrono::steady_clock::now() - launched < std::chrono::minutes(4)) {
            std::this_thread::sleep_for(std::chrono::seconds(3));
            if (warmup::watch_log(csgo, token).lastBoot >= change.index) {
                resumed = true;
                break;
            }
            if (std::chrono::steady_clock::now() - lastSent < std::chrono::seconds(40)) {
                continue;
            }
            names_when_aiming::before_routine(csgo);
            const std::string sent = game.send_to_open_game(command);
            if (sent == "none") {
                log_warn("core", "warm-up: the fresh game closed before the routine could carry on");
                return;
            }
            if (sent == "sent") {
                lastSent = std::chrono::steady_clock::now();
                log_info("core", "warm-up: told the fresh game to carry on the routine from drill " +
                                     std::to_string(change.index + 1));
            }
        }
        if (!resumed) {
            log_warn("core", "warm-up: the routine did not carry on within four minutes of the fresh game opening");
            return;
        }
        log_info("core", "warm-up: the routine carried on in the fresh game on " + change.map);
        seen = warmup::watch_log(csgo, token).changes.size();
    }
}

}  // namespace

// Registers the commands for the warm-up routines.
void register_warmup_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    GameProcess& game = context.game;
    MatchmakingSession& matchmaking = context.matchmaking;

    // WARM-UP ROUTINES (29 Nov 2026, the Warm-up page in the Play menu). The
    // player builds a list of drills on the page; warmup/start writes it into
    // the game (warmup_routines.hpp) and loads a local game that plays it,
    // the open game when there is one, a new one when there is not. The
    // page keeps its own document (the player's routines and past results)
    // through warmup/read and warmup/save, and follows a running routine
    // with warmup/status, which reads the game's console log.
    //
    // The routines live in %APPDATA%, never in the game folder.
    const auto warmup_store = []() {
        static std::once_flag storeOnce;
        static std::filesystem::path chosen;
        std::call_once(storeOnce, [] {
            const std::filesystem::path folder = warmup::own_folder();
            std::error_code ec;
            if (!folder.empty()) {
                std::filesystem::create_directories(folder, ec);
            }
            if (folder.empty() || !std::filesystem::is_directory(folder, ec)) {
                chosen = controller_config_path().parent_path() / "warmup_routines.json";
                log_warn("warmup", "no folder for the player's own files, so the routines stay at " +
                                       chosen.u8string());
            } else {
                chosen = folder / "warmup_routines.json";
            }
        });
        return chosen;
    };
    const auto moves_file = [warmup_store]() { return warmup_store().parent_path() / "warmup_movements.json"; };

    dispatcher.register_command("warmup/read", Thread::Background,
        [warmup_store, moves_file](const json::Value&, Responder responder) {
            const std::filesystem::path csgo = demos::csgo_folder(GameLaunchSettings::load());
            harvest_moves(csgo, moves_file());
            json::Value result = json::Value::object();
            result.set("document", warmup::read_store(warmup_store()));
            result.set("maps", csgo.empty() ? json::Value::array() : warmup::maps(csgo));
            result.set("gameSet", !csgo.empty());
            result.set("last", warmup::read_log(csgo));
            responder.ok(std::move(result));
        });

    dispatcher.register_command("warmup/save", Thread::Background,
        [warmup_store](const json::Value& params, Responder responder) {
            std::string error;
            if (!warmup::write_store(warmup_store(), params["document"].as_string(), error)) {
                responder.fail(error);
                return;
            }
            responder.ok(json::Value::object());
        });

    dispatcher.register_command("warmup/status", Thread::Background,
        [moves_file](const json::Value&, Responder responder) {
            const std::filesystem::path csgo = demos::csgo_folder(GameLaunchSettings::load());
            harvest_moves(csgo, moves_file());
            responder.ok(warmup::read_log(csgo));
        });

    // My movements (22 Dec 2026): the list, with a share code for each.
    dispatcher.register_command("warmup/moves", Thread::Background,
        [moves_file](const json::Value&, Responder responder) {
            const std::filesystem::path csgo = demos::csgo_folder(GameLaunchSettings::load());
            harvest_moves(csgo, moves_file());
            std::lock_guard<std::mutex> hold(moves_lock());
            json::Value result = json::Value::object();
            result.set("moves", warmup::moves_json(warmup::read_moves(moves_file())));
            // Review round 2: movements kept in the game that the launcher
            // could not keep, for a line on the page.
            result.set("refused", warmup::refusals_json(warmup::read_refusals(moves_file())));
            // Review round 3: for a line on the page; the file is kept.
            result.set("unreadable",
                       warmup::moves_file_state(moves_file()) == warmup::MovesFileState::Unreadable);
            // the owner (22 Dec 2026): a damaged file was removed; said once.
            result.set("damagedRemoved", g_damagedRemoved.exchange(false));
            responder.ok(std::move(result));
        });

    // The page has shown the refused line and the player closed it.
    dispatcher.register_command("warmup/move_refused_clear", Thread::Background,
        [moves_file](const json::Value&, Responder responder) {
            std::lock_guard<std::mutex> hold(moves_lock());
            std::string error;
            // Refuses on its own when the file cannot be read (round 3).
            if (!warmup::clear_refusals(moves_file(), error)) {
                responder.fail(error);
                return;
            }
            responder.ok(json::Value::object());
        });

    dispatcher.register_command("warmup/move_delete", Thread::Background,
        [moves_file](const json::Value& params, Responder responder) {
            std::lock_guard<std::mutex> hold(moves_lock());
            // Review round 3 should fix: the list comes from the same read
            // that was checked, so a file held for a moment never saves short.
            std::vector<warmup::Movement> moves;
            drop_damaged_moves(moves_file());
            if (warmup::read_moves_checked(moves_file(), moves) == warmup::MovesFileState::Unreadable) {
                responder.fail(warmup::kMovesUnreadable);
                return;
            }
            const std::string id = params["id"].as_string();
            const auto before = moves.size();
            moves.erase(std::remove_if(moves.begin(), moves.end(),
                                       [&id](const warmup::Movement& m) { return m.id == id; }),
                        moves.end());
            std::string error;
            if (moves.size() != before && !warmup::write_moves(moves_file(), moves, error)) {
                responder.fail(error);
                return;
            }
            json::Value result = json::Value::object();
            result.set("moves", warmup::moves_json(moves));
            responder.ok(std::move(result));
        });

    dispatcher.register_command("warmup/move_rename", Thread::Background,
        [moves_file](const json::Value& params, Responder responder) {
            std::lock_guard<std::mutex> hold(moves_lock());
            // Review round 3 should fix: the list comes from the same read
            // that was checked, so a file held for a moment never saves short.
            std::vector<warmup::Movement> moves;
            drop_damaged_moves(moves_file());
            if (warmup::read_moves_checked(moves_file(), moves) == warmup::MovesFileState::Unreadable) {
                responder.fail(warmup::kMovesUnreadable);
                return;
            }
            const std::string id = params["id"].as_string();
            const std::string name = warmup::clean_move_name(params["name"].as_string());
            std::string error;
            if (!warmup::move_name_ok(name, error)) {
                responder.fail(error);
                return;
            }
            warmup::Movement* found = nullptr;
            for (warmup::Movement& m : moves) {
                if (m.id == id) {
                    found = &m;
                }
            }
            if (found == nullptr) {
                responder.fail("That movement is not on this PC any more.");
                return;
            }
            for (const warmup::Movement& m : moves) {
                // Any capitals: the game finds movements by name that way.
                const auto lower = [](std::string text) {
                    for (char& c : text) {
                        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    }
                    return text;
                };
                if (&m != found && m.map == found->map && lower(m.name) == lower(name)) {
                    responder.fail("You already have a movement called " + name + " on that map.");
                    return;
                }
            }
            found->name = name;
            if (!warmup::write_moves(moves_file(), moves, error)) {
                responder.fail(error);
                return;
            }
            json::Value result = json::Value::object();
            result.set("moves", warmup::moves_json(moves));
            responder.ok(std::move(result));
        });

    dispatcher.register_command("warmup/move_import", Thread::Background,
        [moves_file](const json::Value& params, Responder responder) {
            warmup::Movement move;
            std::string error;
            if (!warmup::move_from_code(params["code"].as_string(), move, error)) {
                responder.fail(error);
                return;
            }
            std::lock_guard<std::mutex> hold(moves_lock());
            // Review round 3 should fix: the list comes from the same read
            // that was checked, so a file held for a moment never saves short.
            std::vector<warmup::Movement> moves;
            drop_damaged_moves(moves_file());
            if (warmup::read_moves_checked(moves_file(), moves) == warmup::MovesFileState::Unreadable) {
                responder.fail(warmup::kMovesUnreadable);
                return;
            }
            for (const warmup::Movement& m : moves) {
                const bool samePoints = m.points.size() == move.points.size() &&
                    std::equal(m.points.begin(), m.points.end(), move.points.begin(),
                               [](const warmup::MovePoint& a, const warmup::MovePoint& b) {
                                   return a.x == b.x && a.y == b.y && a.z == b.z && a.t == b.t;
                               });
                if (m.map == move.map && samePoints) {
                    responder.fail("You already have that movement, as " + m.name + ".");
                    return;
                }
            }
            std::random_device device;
            move.id = "c" + std::to_string(std::uniform_int_distribution<long long>(100000000, 999999999)(device));
            move.from = "code";
            if (!warmup::add_move(moves, move, error) || !warmup::write_moves(moves_file(), moves, error)) {
                responder.fail(error);
                return;
            }
            json::Value result = json::Value::object();
            result.set("moves", warmup::moves_json(moves));
            result.set("added", moves.front().id);
            result.set("name", moves.front().name);
            result.set("map", moves.front().map);
            responder.ok(std::move(result));
        });

    dispatcher.register_command("warmup/start", Thread::Background,
        [&host, &game, &matchmaking, moves_file](const json::Value& params, Responder responder) {
            if (clips::busy()) {
                responder.fail("A highlight clip is being made in the background. Start your routine as soon as "
                               "it is done, which is usually within a minute or two.");
                return;
            }
            const mmproto::MatchmakingSnapshot snapshot = matchmaking.matchmaking();
            if (snapshot.ready_check() || snapshot.phase == "veto" || snapshot.phase == "changing_map" ||
                snapshot.phase == "complete") {
                responder.fail("You are in a match right now. Run your routine once it is over.");
                return;
            }
            const GameLaunchSettings settings = GameLaunchSettings::load();
            // Movements kept in the last routine are taken from its log
            // before prepare() clears it for the new one (22 Dec 2026).
            // Review round 3 should fix: if they could not be taken now (the
            // movements file held or not saved), the old log is kept aside
            // first and taken on a later look, so prepare() never loses it.
            if (harvest_moves(demos::csgo_folder(settings), moves_file()) < 0) {
                std::lock_guard<std::mutex> hold(moves_lock());
                std::string asideError;
                if (!warmup::keep_log_aside(demos::csgo_folder(settings), moves_file(), asideError)) {
                    log_warn("warmup", "could not keep the last routine's log aside, so the start waits");
                    responder.fail(asideError);
                    return;
                }
            }
            std::vector<warmup::Movement> moves;
            {
                std::lock_guard<std::mutex> hold(moves_lock());
                moves = warmup::read_moves(moves_file());
            }
            const warmup::Prepared prepared =
                warmup::prepare(demos::csgo_folder(settings), params["routine"], moves, settings.warmupQuietLog);
            if (!prepared.ok) {
                responder.fail(prepared.error);
                return;
            }
            latest_routine().store(prepared.token);
            // As prepare reads it: anything but "stay" goes back to the menu.
            const bool backToMenu = params["routine"]["finish"].as_string() != "stay";
            // Review round 2: only this routine's log lines can add or
            // delete movements from now on.
            {
                std::lock_guard<std::mutex> hold(moves_lock());
                std::string runError;
                if (!warmup::set_moves_run(moves_file(), prepared.token, runError)) {
                    // Review round 3 (test F): without it every movement of
                    // this routine would be ignored, so the player is told
                    // and the routine is not started.
                    log_warn("warmup", "could not note the routine's number for movements: " + runError);
                    responder.fail("Your movements could not be set up on this PC just now, so the routine "
                                   "was not started. Try again in a moment.");
                    return;
                }
            }
            json::Value payload = json::Value::object();
            payload.set("token", prepared.token);
            const std::string command = std::string("exec ") + warmup::kStartConfig;
            // 1 Dec 2026: the game is a 32-bit program and keeps some memory
            // from every map it loads, so a routine (which loads maps) in a
            // game that has already been to several can run it out of memory
            // and close itself on the next map. When the GC says the open game
            // has less than 1,500 MB left, it is closed and a fresh one started.
            // Live from the game when it can be read (see free_memory_mb).
            int freeMb = game.free_memory_mb(settings);
            if (freeMb < 0) {
                freeMb = warmup::game_free_mb(demos::csgo_folder(settings));
            }
            if (freeMb >= 0 && freeMb < 1500 && game.any_running(settings)) {
                log_info("core", "warm-up: the open game has only " + std::to_string(freeMb) +
                                     " MB of memory left, so it is restarted for the routine");
                game.close_running(settings, 15000);
                wait_until_game_gone(game, settings);
            }
            fps_share::handed_over("other", std::string());  // FPS sharing: a warm-up is never sent
            names_when_aiming::before_routine(demos::csgo_folder(settings));
            const std::string sent = game.send_to_open_game(command + "\n");
            if (sent == "sent") {
                log_info("core", "warm-up: the open game was told to start a routine of " +
                                     std::to_string(prepared.drills) + " drills on " + prepared.firstMap);
                payload.set("message", std::string("Your routine is loading in your game."));
                payload.set("started", false);
                {
                    const std::filesystem::path watchCsgo = demos::csgo_folder(settings);
                    const long long watchToken = prepared.token;
                    std::thread([&host, &game, settings, watchCsgo, watchToken, backToMenu]() {
                        watch_routine_memory(host, game, settings, watchCsgo, watchToken, backToMenu);
                    }).detach();
                }
                responder.ok(std::move(payload));
                return;
            }
            if (sent == "filming") {
                responder.fail("A highlight clip is being made in the background. Try again once it is done.");
                return;
            }
            if (sent == "unreachable") {
                responder.fail("Your game did not answer. If it is still loading, wait for its menu and press "
                               "Start again.");
                return;
            }
            if (game.any_running(settings)) {
                responder.fail("The game is open, but it was not started from the launcher, so it cannot be told "
                               "to run the routine. Close it and press Start again.");
                return;
            }
            // 30 Nov 2026: the routine is no longer put on the game's command
            // line. Started that way the game reached its menu and never loaded
            // the map, so the player had to come back and press Start a second
            // time. Now the game starts as normal, and once its window takes
            // console lines the launcher sends the start config, and sends it
            // again if the routine has not started 40 seconds later (it can be
            // sent while the game is still loading its menu). The routine's
            // own log lines say when it has started.
            const GameLaunchResult result = game.launch(settings, host.state(), std::string());
            if (!result.success) {
                report_launch_failure(std::string(), false, result.message);
                responder.fail(result.message);
                return;
            }
            const std::filesystem::path csgo = demos::csgo_folder(settings);
            const long long token = prepared.token;
            std::thread([&host, &game, settings, command, csgo, token, backToMenu]() {
                const TakeAwayOurLine takeAway{csgo, token};
                const auto started = [&]() {
                    const json::Value log = warmup::read_log(csgo);
                    return log["found"].as_bool() && log["token"].as_integer() == token;
                };
                const auto begin = std::chrono::steady_clock::now();
                auto lastSent = begin - std::chrono::hours(1);
                bool sentOnce = false;
                while (std::chrono::steady_clock::now() - begin < std::chrono::minutes(4)) {
                    std::this_thread::sleep_for(std::chrono::seconds(3));
                    if (started()) {
                        log_info("core", "warm-up: the routine has started in the game");
                        // 1 Dec 2026: now watch its memory between maps.
                        watch_routine_memory(host, game, settings, csgo, token, backToMenu);
                        return;
                    }
                    if (std::chrono::steady_clock::now() - lastSent < std::chrono::seconds(40)) {
                        continue;
                    }
                    names_when_aiming::before_routine(csgo);
                    const std::string sent = game.send_to_open_game(command + "\n");
                    if (sent == "none") {
                        log_warn("core", "warm-up: the game closed before the routine could start");
                        return;
                    }
                    if (sent == "sent") {
                        lastSent = std::chrono::steady_clock::now();
                        log_info("core", std::string("warm-up: sent the routine to the game") +
                                             (sentOnce ? " again" : ""));
                        sentOnce = true;
                    }
                }
                log_warn("core", "warm-up: the routine did not start within four minutes of the game opening");
            }).detach();
            log_info("core", "warm-up: started the game for a routine of " +
                                 std::to_string(prepared.drills) + " drills on " + prepared.firstMap);
            payload.set("message", std::string("Starting the game. Your routine begins as soon as it has loaded."));
            payload.set("started", true);
            responder.ok(std::move(payload));
        });
}

}  // namespace bridge
}  // namespace cs
