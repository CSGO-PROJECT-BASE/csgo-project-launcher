// ---------------------------------------------------------------------------
// The game problem window (22 Dec 2026): damaged game files, a crash and its
// Discord ticket, and a game that is already open. See game_problem.hpp.
//
//   game/problem          the current problem, or null
//   game/problem-dismiss  the player closed the window
//   game/front            bring the open game to the front
//   game/close            close every open copy of the game
//   game/check-files      open the installer (Check and fix files), then quit
//   game/installer-repair whether the installer starts that check by itself
//   crash/show-file       open the folder with the crash file (or log) picked
//   crash/ticket          ask the host to open a Discord ticket for the crash
//   crash/ticket-state    has the bot opened it?
//
// No path ever comes from the page: the files are the ones the launcher kept
// for the crash itself.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

#include "csgo_project/game_problem.hpp"
#include "csgo_project/game_problem_rules.hpp"
#include "csgo_project/update_manifest.hpp"

#include <windows.h>
#include <shellapi.h>

#include <fstream>
#include <sstream>

namespace cs {
namespace bridge {

namespace {

std::string file_name_of(const std::wstring& path)
{
    return path.empty() ? std::string() : wide_to_utf8(std::filesystem::path(path).filename().wstring());
}

std::string folder_of(const std::wstring& path)
{
    return path.empty() ? std::string() : wide_to_utf8(std::filesystem::path(path).parent_path().wstring());
}

// The game's release version, from the installer's record in the game folder.
std::string installed_game_version()
{
    try {
        std::ifstream in(module_directory() / kLocalManifestFilename, std::ios::binary);
        if (!in) {
            return std::string();
        }
        std::stringstream text;
        text << in.rdbuf();
        std::string error;
        const json::Value root = json::parse(text.str(), error);
        return root.is_object() ? root["version"].as_string().substr(0, 32) : std::string();
    } catch (...) {
        return std::string();
    }
}

}  // namespace

// 22 Dec 2026, game_problem_commands.cpp.
void register_game_problem_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    WindowOps& window = context.window;
    GameProcess& game = context.game;

    dispatcher.register_command("game/problem", Thread::Caller,
        [&window](const json::Value&, Responder responder) {
            json::Value result = json::Value::object();
            game_problem::Problem problem;
            if (!game_problem::current(problem)) {
                result.set("problem", json::Value());
                responder.ok(std::move(result));
                return;
            }
            json::Value p = json::Value::object();
            p.set("id", static_cast<long long>(problem.id));
            p.set("kind", problem.kind);
            p.set("at", problem.at);
            p.set("installerAvailable", window.updater_available());
            if (problem.kind == "options") {
                json::Value removed = json::Value::array();
                for (const std::string& name : problem.removedOptions) {
                    removed.push_back(name);
                }
                p.set("removed", std::move(removed));
            }
            if (problem.kind == "crash") {
                const GameCrashForPage& c = problem.crash;
                p.set("place", c.place);
                p.set("code", c.code);
                p.set("reason", c.reason);
                p.set("dumpFile", file_name_of(c.dumpPath));
                p.set("dumpFolder", folder_of(c.dumpPath));
                // Round 2 review: over 10 MB the page never asks for a drag
                // into Discord (its limit).
                p.set("dumpSize", static_cast<long long>(c.dumpSize));
                p.set("logFile", file_name_of(c.logPath));
                p.set("logFolder", folder_of(c.logPath));
                p.set("inMatch", c.inMatch);
                p.set("driverMaker", c.driverMaker);
                p.set("driverVersion", c.driverVersion);
                p.set("driverBuiltAt", c.driverBuiltAt);
                p.set("ticketedBefore", problem.ticketedBefore);
            }
            result.set("problem", std::move(p));
            responder.ok(std::move(result));
        });

    dispatcher.register_command("game/problem-dismiss", Thread::Caller,
        [](const json::Value& params, Responder responder) {
            game_problem::dismiss(static_cast<unsigned long>(params["id"].as_integer(0)));
            responder.ok();
        });

    // "Bring it to the front" when a start found the game already open.
    dispatcher.register_command("game/front", Thread::Caller,
        [&game](const json::Value&, Responder responder) {
            const GameProcess::OpenGame open = game.show_open_game(true);
            json::Value result = json::Value::object();
            result.set("open", open.open);
            result.set("hasWindow", open.hasWindow);
            responder.ok(std::move(result));
        });

    // "Close it": every open copy of the game, also one this launcher did not
    // start (a copy stuck out of sight). Up to 15 seconds.
    dispatcher.register_command("game/close", Thread::Background,
        [&game](const json::Value&, Responder responder) {
            if (clips::busy()) {
                responder.fail("A highlight clip is being filmed in the background. Wait for it to finish.");
                return;
            }
            const GameCloseResult closed = game.close_running(GameLaunchSettings::load(), 15000);
            log_info("launch", "the player closed the open game from the launcher (" +
                                   std::to_string(closed.closed) + " copies, " +
                                   (closed.allExited ? "all gone" : "one still closing") + ")");
            json::Value result = json::Value::object();
            result.set("closed", closed.closed);
            result.set("allExited", closed.allExited);
            responder.ok(std::move(result));
        });

    // Check and fix files: the installer on its own screen, and the launcher
    // closes so its own files can be put back too.
    dispatcher.register_command("game/installer-repair", Thread::Background,
        [&window](const json::Value&, Responder responder) {
            json::Value result = json::Value::object();
            result.set("repair", !window.updater_outdated() && window.installer_can_repair());
            responder.ok(std::move(result));
        });

    dispatcher.register_command("game/check-files", Thread::Caller,
        [&window](const json::Value&, Responder responder) {
            if (window.updater_outdated() || !window.updater_available()) {
                responder.fail("installer-missing");
                return;
            }
            if (!window.start_installer_check()) {
                responder.fail("installer-refused");
                return;
            }
            responder.ok();
            window.quit();
        });

    dispatcher.register_command("crash/show-file", Thread::Caller,
        [](const json::Value& params, Responder responder) {
            game_problem::Problem problem;
            if (!game_problem::current(problem) || problem.kind != "crash") {
                responder.fail("There is no crash file to show.");
                return;
            }
            const std::wstring path =
                params["which"].as_string() == "log" || problem.crash.dumpPath.empty() ? problem.crash.logPath
                                                                                        : problem.crash.dumpPath;
            std::error_code error;
            if (path.empty() || !std::filesystem::exists(path, error)) {
                responder.fail("The file is not there any more.");
                return;
            }
            const std::wstring arguments = L"/select,\"" + path + L"\"";
            const HINSTANCE opened =
                ShellExecuteW(nullptr, L"open", L"explorer.exe", arguments.c_str(), nullptr, SW_SHOWNORMAL);
            if (reinterpret_cast<INT_PTR>(opened) <= 32) {
                responder.fail("The folder could not be opened.");
                return;
            }
            responder.ok();
        });

    dispatcher.register_command("crash/ticket", Thread::Background,
        [&host](const json::Value&, Responder responder) {
            game_problem::Problem problem;
            if (!game_problem::current(problem) || problem.kind != "crash") {
                responder.fail("There is no crash to open a ticket for.");
                return;
            }
            const GameCrashForPage& c = problem.crash;
            InventoryManager::CrashTicketRequest request;
            request.crashedAt = c.crashedAt;
            request.place = c.place;
            request.code = c.code;
            request.reason = c.reason;
#if defined(CS_VERSION)
            request.launcherVersion = CS_VERSION;
#endif
            request.gameVersion = installed_game_version();
            request.dumpPath = game_problem::hide_user_name(wide_to_utf8(c.dumpPath));
            request.fileSize = c.dumpPath.empty() ? 0 : c.dumpSize;
            request.logPath = game_problem::hide_user_name(wide_to_utf8(c.logPath));
            request.inMatch = c.inMatch;
            request.signature = c.signature;
            std::string ticket, state, error, soonKind;
            long long wait = 0;
            if (!host.inventory().send_crash_ticket(request, ticket, state, wait, error, &soonKind)) {
                log_warn("crash", "crash ticket: " + error);
                responder.fail(error.empty() ? std::string("The request could not be sent.") : error);
                return;
            }
            log_info("crash", "crash ticket asked for " + c.signature + ": " + state +
                                  (ticket.empty() ? std::string() : " #" + ticket));
            json::Value result = json::Value::object();
            result.set("state", state);
            result.set("ticket", ticket);
            result.set("wait", wait);
            // Round 3 review: "soon" is either a recent ticket or the 3 an
            // hour limit. The host says which ("recent" or "limit"); anything
            // else is empty and the page uses words true in both cases.
            result.set("soonKind", soonKind);
            responder.ok(std::move(result));
        });

    dispatcher.register_command("crash/ticket-state", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            std::string state, channel, error;
            if (!host.inventory().crash_ticket_state(params["ticket"].as_string(), state, channel, error)) {
                responder.fail(error.empty() ? std::string("The ticket could not be checked.") : error);
                return;
            }
            if (state == "posted") {
                game_problem::Problem problem;
                if (game_problem::current(problem) && problem.kind == "crash") {
                    game_problem::remember_ticket(problem.crash.signature);
                }
            }
            json::Value result = json::Value::object();
            result.set("state", state);
            result.set("channel", channel);
            responder.ok(std::move(result));
        });
}

}  // namespace bridge
}  // namespace cs
