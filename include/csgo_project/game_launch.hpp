#pragma once

// ---------------------------------------------------------------------------
// Starting the game.
//
// The launcher's whole reason for existing, and until now it lived on
// GraphicalClient -- so the WebView2 front end could show a Start Game button
// but not make it do anything.
//
// Two pieces:
//
//   * The launch SETTINGS, read from csgo_project_controller.cfg. Both
//     front ends read the same file through the same parser, so a launch
//     option set in one is honoured by the other.
//
//   * The child PROCESS. Tracked per instance, because the guard that matters
//     is "did I already start one" -- a second launcher window starting its own
//     copy of the game is the caller's business, and always has been.
//
// The required engine flags are prepended automatically and must never also
// appear in the player's own options, or they are passed twice. That rule is
// enforced on load AND on save, because a player can paste them in by hand.
// ---------------------------------------------------------------------------

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <atomic>
#include <condition_variable>

#include <memory>

#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace cs {

class ClientState;

// Flags the engine always needs. Prepended to every launch.
extern const char* const kDefaultLaunchArgs;
// Console commands appended after the player's own options on every launch
// (see game_launch_options.cpp for why). Not part of the editable value either.
extern const char* const kPostLaunchCommands;

/**
 * The client cvar the in-game inventory tile reads to decide whether to draw
 * an item's float (the Panorama itemtile script in code.pbin polls it with
 * GameInterfaceAPI.GetSettingString). It does not exist in a stock client;
 * `setinfo` creates it, which is why it is set that way (in the launch config
 * file, see kLaunchCfgName) rather than as a plain +cvar. Same device the refund strip uses (cs_refund).
 */
extern const char* const kTileFloatCvar;

/**
 * The in-game watermark (28 Sep 2026): CS:GO PROJECT and the player's
 * launcher name in the top left, drawn by the game's own interface (code.pbin)
 * the same way the item floats are. Both are client cvars created with
 * `setinfo`, like kTileFloatCvar, and read by the interface script with
 * GameInterfaceAPI.GetSettingString.
 *
 * kWatermarkCvar is 0 (off), 1 (only during matches) or 2 (always).
 * kWatermarkNameCvar is the player's name as hex-encoded UTF-8, so that a
 * space, a quote or a non-Latin letter in a name can never break the command
 * line; the script decodes it.
 */
extern const char* const kWatermarkCvar;
extern const char* const kWatermarkNameCvar;

/**
 * The small config file the launcher writes into the game's csgo\cfg folder at
 * every launch (csgo_project_launch.cfg) and runs with +exec (29 Sep 2026).
 * It holds the setinfo lines for the cvars above.
 *
 * WHY A FILE. setinfo needs two arguments, and the game's start-up line cannot
 * give a +command two: `+setinfo cs_tilefloat 1` ran `setinfo cs_tilefloat`
 * and then `1`, and the quoted `+setinfo "cs_tilefloat 1"` reached setinfo as
 * ONE argument, which it refuses ("Syntax: setinfo <key> <value>"). Either
 * way the cvar was never created, so neither the floats nor the watermark
 * could ever switch on. Inside a config file the line is split normally.
 */
extern const char* const kLaunchCfgName;

/**
 * The config line that hands the player's name to the watermark
 * (`setinfo cs_watermark_name <hex>`), or empty for an empty name. At most 64
 * bytes of the name are passed, cut on a whole character.
 */
std::string watermark_name_command(const std::string& utf8Name);

std::vector<std::string> split_launch_args(const std::string& text);

// Removes any default flag the player has in their own options, so it is not
// passed twice.
std::string strip_default_launch_args(const std::string& value);

/**
 * Rewrites options the player typed wrong.
 *
 * `-exec` is a console command written as an engine flag; `-autoexec` is
 * neither. Each correction is appended to `notes` (when given) so the interface
 * can say what it changed rather than silently editing what somebody typed.
 *
 * Extracted from gui_app.cpp: the web Settings page shows the same live
 * preview, and a second implementation of "what will actually be passed to the
 * game" is the one thing a launch-options field must not have.
 */
std::string normalize_launch_args(const std::string& value, std::vector<std::string>* notes);

// csgo_project_controller.cfg, as key/value pairs. One parser, so a
// front end reading two keys and a front end reading eight cannot disagree
// about the file's format.
std::map<std::string, std::string> read_launcher_config(const std::filesystem::path& path);

/**
 * Applies `changes` to csgo_project_controller.cfg, preserving every key
 * already in it that is not being changed.
 *
 * Read-modify-write, and that is the whole point. The classic launcher wrote
 * the file from its own eleven members, which is safe only for a front end
 * that holds all eleven -- the web host knows about five and would have
 * silently dropped the rest, taking the player's chain-launch settings with
 * them. It also means a key written by a future version survives a save by
 * this one.
 *
 * Returns false if the file could not be written; the caller is expected to
 * say so rather than assume it saved.
 */
bool write_launcher_config(const std::map<std::string, std::string>& changes);

// 22 Dec 2026, at every launcher start: the first time only, -refresh with the
// screen's best rate goes in the launch options (the owner: "set to monitor
// refresh rate when first opened and then its up to them"); and old "FPS
// boost" options are taken out of the saved line. Never throws.
void apply_first_open_launch_fixes();

// Where csgo_project_controller.cfg lives. From 8 Nov 2026 the player
// launcher keeps it in %APPDATA%\CsgoProject so installer updates cannot
// reset it (the old file beside the launcher is copied across once); the
// admin launcher and host keep it beside themselves.
std::filesystem::path controller_config_path();

// The game exe's file name, as GC\build-game.bat builds it. It was
// csgo_runtime.exe until 29 Sep 2026. The old name is still recognised
// wherever the game is looked for, so a game folder that has not been
// updated yet, or a path saved in Settings before the rename, keeps working.
inline constexpr const wchar_t* kGameExeName = L"CSGO Project.exe";
inline constexpr const char* kGameExeNameUtf8 = "CSGO Project.exe";
inline constexpr const wchar_t* kOldGameExeName = L"csgo_runtime.exe";

// CSGO Project.exe (or, failing that, the old csgo_runtime.exe) in the
// launcher's own folder, or empty when it is not
// there (a developer's layout with the launcher kept apart from the game).
std::filesystem::path bundled_game_executable();

struct GameLaunchSettings {
    std::string executablePath;
    // True when the game was found by itself: CSGO Project.exe in the
    // launcher's own folder, which is where every player's copy lives. Then
    // the config's `executable` is not used and there is nothing to set.
    bool executableAuto = false;
    // The player's own options only; the defaults are added at launch.
    std::string launchArgs;
    // Whether the in-game inventory writes each skin's float on its tile.
    // Config key `tile_floats`; off unless the player turns it on.
    bool showItemFloats = false;
    // Which in-game buy menu the player gets: the new grid (every item on
    // one screen) or the original wheel. Config key `buy_grid`; ON unless the
    // player turns it off.
    bool buyGrid = true;
    // Whether the mouse is kept on the game's screen while the game is the
    // active window. Config key `lock_cursor`; ON unless the player turns it
    // off, because a mouse sliding onto a second screen and a stray click
    // there is how players end up tabbed out and AFK mid-round.
    bool lockCursor = true;
    // The in-game watermark. Config keys `watermark` and `watermark_always`;
    // both ON unless the player turns them off. With watermarkAlways off it
    // only shows during matches, not in the menus.
    bool watermark = true;
    bool watermarkAlways = true;
    // Whether the game saves a recording of every match on this PC
    // (4 Oct 2026), for watching back and making clips. Config key
    // `record_matches`; ON unless the player turns it off. The recording is
    // started by the HUD script (assets/game_watermark/cs_watermark.js) when
    // it sees cs_autorecord 1, into csgo\cs_recordings.
    bool recordMatches = true;
    // Whether the game is started at the normal user level rather than at
    // the launcher's admin level (11 Oct 2026), so recording apps such as
    // Medal, NVIDIA and OBS can reach it. Config key `game_normal_level`; ON
    // unless set to 0. See csgo_project/game_level.hpp.
    bool normalLevel = true;
    // "My connection is bad: smoother players" (interp_choice.hpp). Config key
    // `smooth_players`; OFF unless the player turns it on. Never by itself.
    bool smoothPlayers = false;
    // The quiet warm-up log (25 Dec 2026, warmup_quiet_log.hpp). Config key
    // `warmup_quiet_log`; ON unless set to 0.
    bool warmupQuietLog = true;

    // Reads what a launch needs out of the config file. Everything else in it
    // belongs to whoever else reads it.
    static GameLaunchSettings load();

    // Defaults, then the player's options.
    std::string effective_args() const;

    // The in-game UI switches, as console commands: appended after
    // effective_args() at launch and in the Settings preview. Separate from
    // effective_args() because that string is pinned verbatim by
    // tools/run_launch_options_tests.sh and these are not launch OPTIONS --
    // they are settings the game has no cvar for until it is told.
    // Since 29 Sep 2026 this is just `+exec csgo_project_launch`; the
    // settings themselves are in launch_cfg().
    std::string ui_commands() const;

    // The text of the launch config file (see kLaunchCfgName), with the
    // player's name for the watermark.
    std::string launch_cfg(const std::string& utf8Name) const;
};

/**
 * The extras a game start can be given.
 *
 * `background` and `userLocalFolder` are for filming a highlight clip (4 Oct
 * 2026, clip_maker.hpp): the game runs out of sight, so the mouse is never
 * held inside its window and the window is asked not to take the keyboard,
 * and it keeps its settings in a folder of its own, so nothing the filming
 * changes can reach the player's own settings. The folder is handed to the
 * game as USRLOCALCSGO, which the game reads at start-up in place of the
 * Steam profile folder.
 */
struct GameLaunchExtras {
    // Added to the end of the start-up line.
    std::string args;
    bool background = false;
    std::filesystem::path userLocalFolder;
    // A game started for montage filming (12 Dec 2026): it gets
    // CS_MOVIE_FILMING=1, which lets the GC's own movie layers (green screen,
    // depth) be switched on while it plays a recording. Never set otherwise.
    bool movieFilming = false;
};

struct GameLaunchResult {
    bool success = false;
    std::string message;
};

/**
 * Whether `settings` names a game that could be started right now: a
 * non-empty executable path, and a file at it.
 *
 * The launch itself makes the same two checks and refuses with the same
 * wording -- this exists so a command that is only worth running if a launch
 * will later succeed (the queue search) can refuse EARLY, before a match is
 * built around a player who cannot join it. On false, `problem` is the
 * sentence for the player, which names Settings because that is where the
 * fix is.
 */
bool game_path_ready_for_launch(const GameLaunchSettings& settings, std::string& problem);

// Writes to the launcher's log which match recordings the game that has just
// ended saved in csgo\cs_recordings, or a warning when it ran for three
// minutes or more with the setting on and saved none. `ranSeconds` is how
// long that game was open.
void log_match_recordings_after_game(const GameLaunchSettings& settings, long long ranSeconds);

struct GameCloseResult {
    // Copies of the game that were found running and told to stop.
    int closed = 0;
    // False when one of them was still alive at the deadline.
    bool allExited = true;
};

// The name the launcher gives a match recording it starts before a join (11
// Oct 2026, see GameProcess::set_match_recording): "cs_recordings/" then this
// PC's date and time at `unixSeconds` and the map, the same shape the HUD
// script uses ("cs_recordings/2026-10-11_01-55_de_mirage"), so the clip maker
// finds it the same way. The map is cut to the file name and to the letters,
// digits and "_" a map name has. Empty when nothing usable is left, or the map
// is a practice map the HUD script never records.
std::string match_recording_name(const std::string& engineMap, long long unixSeconds);

// What GameProcess::apply_settings_to_open_game did (12 Oct 2026).
enum class GameSettingsApplied {
    // No game is open. The change shows from the next start, as it always did.
    NextStart,
    // The open game took the change straight away.
    Now,
    // A game is open but the launcher could not reach it (it was started by
    // hand, it is still loading, or it is frozen). The change shows once the
    // game is closed and started again from the launcher.
    RestartNeeded,
};

// The words for the Settings page's answer: "now", "next" or "restart".
const char* settings_applied_name(GameSettingsApplied applied);

// What GameProcess::join_in_running_game did.
struct GameJoinResult {
    // True when the open game took the instruction to join the server.
    bool joined = false;
    // When not joined: why, in plain words, for the launcher log.
    std::string why;
    // The game answered, and the answer was that it does not take
    // instructions this way. Different from a game that was too busy to
    // answer: this one will never take them, so the old way is used.
    bool refused = false;
    // The game is ours and open, but it did not answer in the time allowed:
    // it is still loading, or it is frozen (10 Oct 2026). A game that has
    // only been open a short while is almost always still loading, and is
    // given more time rather than being closed. See gameOpenSeconds.
    bool busy = false;
    // How long the game had been open when it was asked. 0 when unknown.
    long long gameOpenSeconds = 0;
};

class GameProcess {
public:
    /**
     * BOTH ARE DECLARED HERE AND DEFINED IN THE .cpp, AND NEITHER MAY BE
     * `= default` IN THIS HEADER.
     *
     * The destructor was already out of line. The constructor was `= default`
     * here, which was harmless until this class gained a member with a default
     * initialiser -- at that point the compiler has to generate the
     * constructor at every include site, generating it needs the unwinding
     * path, and the unwinding path needs ~unique_ptr<GuardSession>. The result
     * was "can't delete an incomplete type" in web_view_host.cpp, a file that
     * has nothing to do with any of this.
     */
    GameProcess();
    ~GameProcess();

    GameProcess(const GameProcess&) = delete;
    GameProcess& operator=(const GameProcess&) = delete;

    // Blocking: CreateProcessW plus a filesystem check. Refuses if a game
    // started by THIS instance is still running.
    //
    // `state` is told the game has read inventory.txt, which the game does
    // during startup -- so everything currently in the inventory is now known
    // to its GC memory.
    GameLaunchResult launch(const GameLaunchSettings& settings,
                            ClientState& state,
                            const std::string& extraArgs = std::string());

    // The same, with everything a start can be given (see GameLaunchExtras).
    GameLaunchResult launch(const GameLaunchSettings& settings,
                            ClientState& state,
                            const GameLaunchExtras& extras);

    /**
     * Where the acknowledgement is allowed to run.
     *
     * 4.2: `game/launch` and `mm/connect` are Thread::Background commands, and
     * the acknowledgement they reach is not a flag -- it is a full
     * write_gc_inventory() plus persist_state() against ClientState, which
     * belongs to the window thread and is now also being read there once a
     * second by the import tick. Two unsynchronised writers on the same
     * members.
     *
     * The front end installs a runner that hops to the thread owning
     * ClientState and BLOCKS until the work has run -- the acknowledgement has
     * to be complete before the process starts, or the game reads a file the
     * launcher has not finished claiming. With no runner installed the work
     * runs inline, which is what a single-threaded caller wants.
     */
    using StateThreadRunner = std::function<void(const std::function<void()>&)>;
    void set_state_thread_runner(StateThreadRunner runner)
    {
        stateThreadRunner_ = std::move(runner);
    }

    // True while the child is alive. Reaps the handle when it is not, and
    // notes how it ended (see take_exit).
    bool running();

    struct ExitNote {
        long long exitedAt = 0;      // unix seconds
        long long ranSeconds = 0;    // how long the game had been running
        unsigned long code = 0;              // Round 2 review (22 Dec 2026): started by this launcher, and whether
        // its window was ever seen. A game that showed a window got going.
        bool launchedHere = false;
        bool windowSeen = false;
    };
    bool take_exit(ExitNote& out)
    {
        std::lock_guard<std::recursive_mutex> lock(stateMutex_);
        if (!exitPending_) {
            return false;
        }
        out = lastExit_;
        exitPending_ = false;
        return true;
    }

    /**
     * Whether ANY copy of the configured game is open: the child, or a process
     * whose image is `settings.executablePath` / is named CSGO Project.exe
     * (or the old csgo_runtime.exe)
     * (same match as close_running, never csgo.exe by name). Non-destructive.
     * Blocking for the length of a process snapshot -- a few milliseconds.
     */
    bool any_running(const GameLaunchSettings& settings);

    int free_memory_mb(const GameLaunchSettings& settings);

    /**
     * Ends every running copy of the configured game and waits for it to go.
     *
     * Blocking, up to `timeoutMs` in total. Players were pressing Connect
     * with the game already open -- started from the Home page, from a
     * previous match, or by hand -- and the launch was refused, because the
     * runtime's +connect only works on a fresh start. The instruction on
     * screen was "close the game first", which is exactly the kind of
     * instruction a launcher exists to not give. So Connect closes it.
     *
     * Two sources, because the child this instance started is not the only
     * game that can be open: the one tracked by `running()`, then every
     * process on the machine whose image is `settings.executablePath` (full
     * path, case-insensitive) or, failing a readable path, is named
     * CSGO Project.exe or csgo_runtime.exe. NEVER csgo.exe by name: in a Steam-style install the
     * launcher itself runs under that name.
     *
     * TerminateProcess, not a polite close: the game has no window message
     * that means "quit now" and a player who pressed Connect has already
     * decided. The launcher's own handle is reaped so a launch can follow
     * immediately.
     */
    GameCloseResult close_running(const GameLaunchSettings& settings, DWORD timeoutMs);

    /**
     * Joins a server in the game that is ALREADY OPEN, without closing it
     * (7 Oct 2026).
     *
     * WHY. Connect used to close the open game and start it again with the
     * server on the start-up line, every match. Players were then being
     * kicked with "No Steam logon", and sat in spectator unable to ready up
     * while they waited for the kick. Both come from the same place: the game
     * server only places a player once Steam has confirmed them, and Steam is
     * slow or refuses to confirm a game that was killed and started again
     * seconds ago (the kill skips the game telling Steam it has left, and the
     * new game asks for a fresh pass before Steam has caught up). A game that
     * has been open for a while has none of that, so it is simply told to
     * join.
     *
     * HOW. The game's own window takes console text from another program
     * through the WM_COPYDATA window message; this sends it
     * "connect <address>". Nothing is injected and nothing in the game is
     * changed.
     *
     * Blocking, up to `timeoutMs`: a game that was started a moment ago may
     * not have its window yet, or may be too busy loading to answer. When it
     * returns joined = false nothing has been done to the game, and the
     * caller falls back to closing and starting it.
     */
    GameJoinResult join_in_running_game(const std::string& address, DWORD timeoutMs);

    /**
     * Hands the in-game switches from Settings (floats, buy menu, watermark,
     * match recordings) to a game that is already open (12 Oct 2026).
     *
     * WHY. These used to reach the game only at start-up, through the launch
     * config file. Since 7 Oct 2026 the launcher keeps the game open between
     * matches and only tells it to join, so a player who flipped a switch with
     * the game open never saw it change until they closed the game
     * themselves. Players were turning the new buy menu off and still getting
     * it, match after match. The game's own scripts read these values live,
     * so the same setinfo lines the launch file holds are now also typed into
     * the open game's console, the same way a join is.
     *
     * Only the game this launcher started and is watching, and never a game
     * that is filming a highlight clip. Short and blocking (a couple of
     * seconds at most).
     */
    GameSettingsApplied apply_settings_to_open_game(const GameLaunchSettings& settings,
                                                    const std::string& utf8Name);

    /**
     * Types `text` into the console of the game this launcher started and is
     * still watching (10 Nov 2026, the Demos page's Watch: "playdemo ...").
     * The same window message a join uses; nothing is injected.
     *
     * "sent" when the game took it; "none" when there is no such game;
     * "filming" when the open game is filming a highlight clip out of sight;
     * "unreachable" when the game did not take it (still loading, frozen).
     * Short and blocking (up to `timeoutMs`).
     */
    std::string send_to_open_game(const std::string& text, DWORD timeoutMs = 2000);

    /**
     * For a game that was started a moment ago WITHOUT a server on its
     * start-up line: waits for it to open, waits until it has settled at the
     * menu (its window answering without a pause for twenty seconds), then
     * tells it to join `address` (7 Oct 2026; settled rather than a fixed ten
     * seconds from 10 Oct 2026).
     *
     * WHY SETTLED (10 Oct 2026). On a slow PC the game's window appears long
     * before the game has finished loading, and the game does not answer at
     * all while it loads. Ten seconds after the window appeared, one player's
     * game was still loading: once it took the instruction too early and
     * never joined, and twice it did not answer within the thirty seconds
     * allowed and was never told at all. Now the wait only counts while the
     * game is answering, and a busy game is asked again, for up to four
     * minutes.
     *
     * WHY. A game that joins a server in its first seconds asks Steam for
     * its pass before Steam has caught up with the game being open. The
     * server then waits a long time for Steam to confirm the player (they
     * sit in spectator and cannot ready up) or is told no and kicks them
     * with "No Steam logon". Ten seconds open first is what stopped that
     * for other server owners.
     *
     * Returns at once; the waiting happens on a thread this object owns.
     * While it is waiting, delayed_join_pending() is true and a second
     * press of Connect must not start anything else.
     *
     * IF THE GAME WILL NOT TAKE THE INSTRUCTION AT ALL (it answers, and the
     * answer is no), the game is closed and started again the old way, with
     * the server on the start-up line, and open_game_join_works() is false
     * from then on so every later start goes the old way first time.
     *
     * giveUpSeconds (25 Oct 2026): 0 is the normal wait (four minutes from
     * the window appearing, and a game that never answers is left alone).
     * Above 0 is for a game that was ALREADY OPEN and busy when the match was
     * found -- loading a deathmatch map, say. It is given that many seconds
     * to answer; if it still has not, it is taken to be frozen and is closed
     * and started again with the server on its start-up line. Before, any
     * busy game open over four minutes was closed on the spot.
     */
    void join_when_settled(const GameLaunchSettings& settings, ClientState& state,
                           const std::string& address, int giveUpSeconds = 0);
    bool delayed_join_pending() const { return delayedJoinPending_.load(); }

    // False once a game has answered that it does not take instructions
    // from the launcher. Until the launcher is closed.
    static bool open_game_join_works();

    /**
     * Looks after the match recording of the running game (8 Oct 2026).
     *
     * WHY. A game can answer "Already recording" all match long and still
     * never make the recording file: it took the record command, and then
     * the file was never started. Nothing in the game notices, so the whole
     * match went unrecorded (Inferno Wingman, 8 Oct 2026, 01:15).
     *
     * WHAT. Once the game has been open for a while and no recording file
     * has appeared in csgo\cs_recordings since it started, the game is sent
     * "stop". That ends the recording that never became a file, so the next
     * ask from the HUD script (it never stops asking) starts a fresh one.
     * The first time, the game is also asked to write its console to a
     * file, and the lines about recording are copied into the launcher log,
     * so the game's own reason is on record. As soon as a recording file is
     * seen this does nothing more for that game.
     *
     * Never for a game that is filming a clip. Cheap; called once a second
     * from the window thread and does its real work every 20 seconds.
     */
    void watch_match_recording(const GameLaunchSettings& settings);

    /**
     * THE MATCH RECORDING STARTS THE MOMENT THE GAME JOINS (11 Oct 2026).
     *
     * WHY. The HUD script can only start a recording between rounds, so it
     * used to start a minute or more after the player joined. The game then
     * writes its list of starting values ("instancebaseline") into the file
     * with the names but none of the details, so any value the server made
     * in that minute is lost. A Mirage match on 11 Oct 2026 joined at
     * 01:55:44 and only started recording at 01:56:56; the server made the
     * starting value for dead bodies (CCSRagdoll) in that minute of warm-up,
     * and the clip game stopped the first time someone died.
     *
     * WHAT. A recording asked for at the menu waits and starts the moment the
     * game has joined, before the server has made anything new. So when the
     * launcher tells the game to join a match, it first sends "stop" (ends a
     * recording left over from an earlier match in the same open game), then
     * "record cs_recordings/<date>_<time>_<map>", then "connect". The HUD
     * script still asks as before; the game answers "Already recording".
     *
     * Set by mm/connect before it joins, with the match's map (engine name,
     * "de_mirage"). An empty map, or recordings turned off, means nothing is
     * started here and the HUD script does it the old way.
     */
    void set_match_recording(bool recordMatches, const std::string& engineMap);
    // The same for a game started with the server on its start-up line:
    // "+record cs_recordings/... " to go before "+connect", or empty.
    std::string join_record_args();

    /**
     * What Start Game finds when a game this launcher started is already
     * open (19 Nov 2026). The button used to answer "Game controller is
     * already running (PID n)" -- 382 times in four weeks, half of them in
     * the first 30 seconds of a game that was still loading and had no
     * window yet, pressed again by a player who could see nothing happening.
     *
     * show_open_game() looks, and when the game has a window puts it in
     * front of the launcher. It starts and closes nothing.
     */
    struct OpenGame {
        bool open = false;         // a game this launcher started is running
        bool filming = false;      // ... and it is the out-of-sight clip copy
        bool hasWindow = false;    // ... and its window exists
        long long openSeconds = 0; // how long ago it was started
    };
    OpenGame show_open_game(bool bringForward);

    DWORD process_id() const
    {
        std::lock_guard<std::recursive_mutex> lock(stateMutex_);
        return processId_;
    }


private:
    // Called with stateMutex_ already held.
    void close_handle();

    /**
     * Guards processHandle_, processId_ and guardSession_.
     *
     * NOT decoration. launch() and close_running() are Thread::Background
     * commands and run on a bridge worker; guard_health() and process_id() are
     * read from the window thread while the Diagnostics page is open. Without
     * this, the UI could read guardSession_ on the exact tick launch() was
     * replacing it -- a read of a unique_ptr mid-assignment, which is a use of
     * a pointer that is neither the old object nor yet the new one.
     *
     * Recursive because the public methods call one another: close_running()
     * calls running() and stop_guard_session(), and splitting every one of
     * them into a locked and an unlocked half to avoid that would be more
     * moving parts for no gain. The lock is held across guardSession_->stop(),
     * which blocks briefly and is bounded inside the session itself, so the
     * worst a caller of guard_health() sees is a short wait.
     */
    mutable std::recursive_mutex stateMutex_;

    /**
     * Held for the whole of launch() and close_running(), so only one of them
     * runs at a time.
     *
     * SEPARATE FROM stateMutex_ AND NOT INTERCHANGEABLE WITH IT. stateMutex_
     * is taken for microseconds at a time by the window thread, which polls
     * guard_health() and process_id() while the Diagnostics page is open; it
     * must never be held across anything slow. This one is held across the
     * whole launch -- seconds of it -- and nothing on the window thread ever
     * waits on it.
     *
     * WHY IT IS NEEDED AT ALL. game/launch and mm/connect are Thread::Background
     * commands and the bridge runs six workers, so two launches can genuinely
     * overlap. The `if (running())` check at the top of launch() does not stop
     * that: processHandle_ is not published until the very last line, so two
     * workers both see "not running" and both proceed. What followed was not
     * subtle -- both would move-assign machineScanThread_, and assigning over
     * a joinable std::thread calls std::terminate(). The launcher would simply
     * vanish, with nothing written anywhere.
     */
    std::mutex launchMutex_;

    HANDLE processHandle_ = nullptr;
    long long startedSteadySeconds_ = 0;
    bool windowSeen_ = false;  // the game's window has shown (round 2 review)
    ExitNote lastExit_;
    bool exitPending_ = false;
    // The running game was started out of sight to film a highlight clip.
    // Such a game is never the one a match is joined in. Under stateMutex_.
    bool backgroundGame_ = false;
    DWORD processId_ = 0;
    // For watch_match_recording. All under stateMutex_, and all set back to
    // nothing when a game is started.
    long long recordWatchCheckedAt_ = 0;   // steady seconds of the last look
    long long recordWatchStoppedAt_ = 0;   // steady seconds of the last "stop" sent
    long long recordWatchDumpAskedAt_ = 0; // steady seconds the console was asked for; 0 = not waiting
    int recordWatchStops_ = 0;
    bool recordWatchSeen_ = false;         // a recording file of this game exists
    // Steady seconds the launcher last started a recording before a join
    // (set_match_recording); the watch counts from then, not from the start
    // of the game, so a game left at the menu is not sent "stop" for a
    // recording that is only waiting to join. 0 = none. Under stateMutex_.
    long long recordWatchFrom_ = 0;
    // What set_match_recording was last told. Under stateMutex_.
    bool joinRecord_ = false;
    std::string joinRecordMap_;
    // The console text for a join: "stop", "record ..." (when set) and
    // "connect". `recordingName` is set to the recording it starts, if any.
    std::string join_console_text(const std::string& address, std::string& recordingName);
    StateThreadRunner stateThreadRunner_;




    // THE MOUSE LOCK (26 Sep 2026). While the game is the active window the
    // mouse is clipped to the game's screen, so it cannot drift onto another
    // monitor and a stray click there cannot tab the player out mid-round.
    // Alt+Tab and the Windows key still work: the lock lifts the moment the
    // game stops being the active window. Runs until the game closes.
    void start_cursor_lock();
    void stop_cursor_lock();
    void run_cursor_lock();
    std::thread cursorThread_;
    std::mutex cursorMutex_;
    std::condition_variable cursorWake_;
    bool cursorStop_ = false;

    // The three public calls above stop a waiting join first and then run
    // these. The waiting join's own thread calls these directly: it cannot
    // stop itself.
    GameLaunchResult launch_now(const GameLaunchSettings& settings, ClientState& state,
                                const GameLaunchExtras& extras);
    GameCloseResult close_running_now(const GameLaunchSettings& settings, DWORD timeoutMs);
    GameJoinResult join_in_running_game_now(const std::string& address, DWORD timeoutMs);

    // THE WAITING JOIN (join_when_settled). delayedJoinControl_ is held to
    // start or stop the thread, so two bridge workers can never join the
    // same thread; the thread itself never takes it.
    void stop_delayed_join();
    void run_delayed_join(GameLaunchSettings settings, ClientState* state, std::string address,
                          int giveUpSeconds);
    std::thread delayedJoinThread_;
    std::mutex delayedJoinControl_;
    std::mutex delayedJoinMutex_;
    std::condition_variable delayedJoinWake_;
    bool delayedJoinStop_ = false;
    std::atomic<bool> delayedJoinPending_{false};

};

}  // namespace cs
