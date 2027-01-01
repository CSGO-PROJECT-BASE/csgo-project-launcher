#pragma once

// ---------------------------------------------------------------------------
// The command table.
//
// One place that knows which commands exist, what each one reads, and which
// thread it is safe to read it on. Kept out of web_view_host.cpp deliberately:
// the host is about a window and a control, and the command table will outgrow
// it -- by Stage 7 this is where inventory, party, matchmaking and profile
// commands live.
//
// Every handler here reads or calls something that already exists. Nothing in
// this file computes a value the launcher does not already compute, and nothing
// returns a placeholder: a command that cannot answer fails with a reason.
// ---------------------------------------------------------------------------

#include "csgo_project/startup_trace.hpp"

#include <string>

namespace cs {

class AppHost;
class BridgeDispatcher;
class GameProcess;
class MatchmakingSession;
class InventoryPricing;
class InventoryPriceCache;
class ItemImageResolver;

// The window operations the page can ask for. An interface rather than a
// direct dependency so this translation unit needs no windows.h, and so the
// command table is not welded to WebView2 -- a second host (or a test) can
// implement it.
class SoundPlayer;

/**
 * Signing in and out, as the front end that owns the session performs it.
 *
 * An interface for the same reason WindowOps is: the steps are shared
 * (ClientState login, adopt the backend inventory, create a coordinator
 * session) but what happens AROUND them is not. Each front end starts its own
 * event delivery and tells its own UI, and a bridge command cannot reach into
 * WebViewHost to do either.
 *
 * The interactive half of sign-in lives here rather than in
 * client_session.hpp, which deliberately carries only the non-interactive
 * auto-login path.
 */
class SessionOps {
public:
    virtual ~SessionOps() = default;

    struct SignInRequest {
        // Sign Up rather than Sign In: consumes an invitation code where the
        // community runs in closed mode.
        bool registerNew = false;
        std::string inviteCode;
        // Persists the 7-day auto-login token, or drops it.
        bool rememberMe = false;
        // The launcher signing in by itself at a start, with no box to have
        // ticked, so the token is left exactly as it is (20 Dec 2026). Never
        // set from the page.
        bool automatic = false;
    };

    struct SignInOutcome {
        bool signedIn = false;
        // Phrased for the player. On failure this is the reason -- an invite
        // gate, a ban, Steam not running -- never a log line.
        std::string message;
    };

    virtual SignInOutcome sign_in(const SignInRequest& request) = 0;
    virtual void sign_out() = 0;

    // Why this account was refused as banned, in the community server's own
    // words ("You are banned from this community: <reason> (permanent)"), or
    // empty when it has not been. Set when a sign-in is refused for a ban and
    // when a signed-in player is banned while the launcher is open; cleared
    // by the next sign-in that works. auth/state hands it to the page, which
    // shows the ban screen instead of the sign-in form.
    virtual std::string ban_notice() const { return std::string(); }

    // 14 Nov 2026: this account's identity token belongs to another launcher
    // (a new PC, a fresh Windows, a reinstall), so the sign-in was refused and
    // the account is locked. auth/state hands it to the page, which shows the
    // lock screen with its "Open a ticket" button. Cleared by the next
    // sign-in that works.
    virtual bool identity_locked() const { return false; }
};

class WindowOps {
public:
    virtual ~WindowOps() = default;

    // Hands the drag to the platform's move loop. Returns true if the gesture
    // was treated as a title-bar double-click (and therefore maximised or
    // restored) rather than starting a drag.
    virtual bool begin_drag_or_toggle() = 0;

    // Hands an edge or corner resize to the platform's sizing loop. The page
    // covers the whole window, so it -- not the window frame -- sees the press
    // on an edge and asks for this. edge is "left", "right", "top", "bottom",
    // "top-left", "top-right", "bottom-left" or "bottom-right"; anything else,
    // or a maximised window, does nothing.
    virtual void begin_resize(const std::string& edge) { (void)edge; }

    virtual void minimize() = 0;
    virtual bool toggle_maximize() = 0;  // returns the new maximised state
    virtual void close() = 0;
    // Closes the launcher for good, even with "keep running in the tray" on
    // (the updater needs it gone). close() hides it in the tray instead when
    // that setting is on.
    virtual void quit() { close(); }
    // The "keep running in the tray" setting changed: the tray icon is put up
    // or taken away straight away.
    virtual void close_to_tray_changed(bool enabled) { (void)enabled; }
    virtual bool is_maximized() const = 0;

    /**
     * The platform's "choose a file" dialog, for the game executable.
     *
     * A window operation rather than a settings one: it is modal, it needs an
     * owner window, and it runs its own message loop. Empty means the player
     * cancelled -- which is not an error and must not be reported as one.
     */
    virtual std::string browse_for_executable() = 0;

    /**
     * The same dialog for a song (the Montage page's own music, 12 Dec 2026).
     * Empty means cancelled. Not every window has one: none, by default.
     */
    virtual std::string browse_for_music() { return std::string(); }

    /**
     * Hands a URL to the platform's default browser. Returns false if it
     * refused to open.
     *
     * A window operation for the same reason browse_for_executable() is: it is
     * the platform shell, it needs no state of ours, and putting it here keeps
     * bridge_commands.cpp free of windows.h -- which is the point of this
     * interface existing at all.
     *
     * The CALLER has already checked the scheme. This is the mechanism; the
     * policy about which URLs a page may ask for lives with the command, where
     * it can be read alongside the reason it exists.
     */
    virtual bool open_external(const std::string& url) = 0;

    /**
     * Makes the game's clips folder reachable by the page as web addresses,
     * so the Clips page can play the videos inside the launcher (7 Oct 2026).
     * `folder` is the full path of csgo\cs_clips, in UTF-8. Answers the
     * address the files are under ("https://csgoproject.clips/"), or
     * empty when it could not be done. A window operation because the web
     * view is the window's; call it on the window's thread.
     */
    virtual std::string map_clips_folder(const std::string& folder) = 0;

    /**
     * The one-click update from the out-of-date screen.
     *
     * The installer keeps a copy of itself in the game folder, "CS:GO
     * Project Installer.exe". Started with --update --then-play it asks Windows
     * for administrator rights, updates only the files that changed, and opens
     * the launcher again. The launcher closes straight after starting it,
     * because the files it is running from are about to be replaced.
     *
     * updater_available() says whether that copy is there. Installs made by
     * the old installer do not have one, and then the page keeps telling the
     * player to run the installer themselves.
     *
     * start_updater() returns false when the copy is missing or the player
     * said no to the Windows prompt; the launcher then stays open.
     */
    virtual bool updater_available() const = 0;
    virtual bool start_updater() = 0;
    /**
     * 19 Dec 2026: the copy is there but is the old Python installer (1.x),
     * which gets stuck on its own half-finished downloads. updater_available()
     * is false then, and the page offers the newest installer's download.
     */
    virtual bool updater_outdated() const = 0;
    /**
     * 22 Dec 2026: the same installer copy started with nothing after its
     * name, so it opens on its own screen with "Check and fix files" at the
     * top right (the damaged game files window). False when the copy is
     * missing or old, or the player said no to the Windows prompt. Not pure,
     * so a test stand-in does not have to have it.
     */
    virtual bool start_installer_check() { return false; }
    // The installer copy knows --repair: Check and fix files starts by itself.
    virtual bool installer_can_repair() { return false; }
};

// Facts about the running build. Passed in rather than read from macros here,
// so the values come from the translation unit CMake actually stamped.
struct HostIdentity {
    // The release version, "MAJOR.MINOR.PATCH" -- CS_VERSION, from
    // project(VERSION) in CMakeLists.txt. This is the number a player quotes.
    std::string version;
    // The git short hash of the commit this binary was built from, with a
    // trailing '+' if the tree was dirty. Exact, and unreadable: Diagnostics
    // shows it and nothing else does.
    std::string buildStamp;
    bool adminBuild = false;
    std::string uiMode;  // "web" | "gdi"
};

// Registers every command the launcher answers. Call once, after the dispatcher
// exists and before the page is navigated.
//
// `host`, `window`, `game` and `matchmaking` must outlive the dispatcher.
void register_bridge_commands(
    BridgeDispatcher& dispatcher,
    AppHost& host,
    WindowOps& window,
    GameProcess& game,
    MatchmakingSession& matchmaking,
    InventoryPricing& pricing,
    InventoryPriceCache& prices,
    ItemImageResolver& images,
    SoundPlayer& sounds,
    SessionOps& session,
    StartupTrace& startup,
    HostIdentity identity);

// What pressing CONNECT on the match page does (18 Nov 2026: moved out of the
// mm/connect command so the launcher can also do it by itself the moment the
// server is ready -- see fast_join). ok=false with the reason when the match
// cannot be joined; ok=true with what is happening otherwise.
struct MatchConnectResult {
    bool ok = false;
    std::string message;
};
MatchConnectResult connect_to_match(AppHost& host, GameProcess& game, MatchmakingSession& matchmaking);

// Opens the game at its main menu for a match that has just been found, so it
// has finished loading by the time the server is ready (18 Nov 2026). Does
// nothing, and says why in `why`, when a game is already open, the game path
// is not set, or the open game cannot be told to join (then CONNECT would
// close and start it again anyway, and opening it early only wastes time).
bool open_game_for_match(AppHost& host, GameProcess& game, std::string& why);

// The "fast_join" setting (18 Nov 2026): open the game when a match is found
// and join as soon as the server is ready. On unless turned off.
bool fast_join_enabled();

// The "idle_nudge" setting (18 Nov 2026): the "come and play" card. On unless
// turned off.
bool idle_nudge_enabled();

// Plays one of the player's recordings in the open game, with the same safety
// steps as the Demos page's Watch button (8 Dec 2026, for the game's own
// Case Watch panel, which lists the recordings in csgo\cs_recordings).
// `file` is the name demos::list gave. True when the game was told; `message`
// says what happened either way, in words for the player.
bool play_recording_in_open_game(AppHost& host, GameProcess& game, MatchmakingSession& matchmaking,
                                 const std::string& file, std::string& message);

}  // namespace cs
