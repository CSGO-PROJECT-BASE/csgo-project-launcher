// ---------------------------------------------------------------------------
// The update check and "Update now": "update/...".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

namespace cs {
namespace bridge {

// Registers the commands for updating the launcher and the game.
void register_update_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    WindowOps& window = context.window;
    GameProcess& game = context.game;

    // -- update gate ----------------------------------------------------------

    /**
     * Verifies this install against the community's current release.
     *
     * The sign-in screen is unusable until this answers, and a mismatch keeps
     * it that way: a launcher whose files are wrong speaks a different bridge
     * contract and produces failures that look like server faults to everyone
     * involved.
     *
     * The comparison is the installer's own: the release manifest against the
     * copy of it the installer wrote into the install root. No files are
     * hashed -- see update_manifest.hpp for why that is the correct check
     * rather than a cheaper one.
     *
     * THREE OUTCOMES, and the page treats them differently: up to date opens
     * the gate, out of date is a stop with an instruction, and a failed check
     * is retryable. Collapsing the last two would tell somebody with a flaky
     * connection to reinstall, which is how a working install gets destroyed.
     *
     * Never fails as a COMMAND. Every outcome, including "we could not reach
     * the server", is a successful answer describing a state -- so the page
     * has one shape to render rather than a result and a rejection that mean
     * overlapping things.
     *
     * `enforced` is false in ADMIN builds, and only there. The gate compares
     * this install against the release the INSTALLER produced, so a launcher
     * built from source has no `.cs_manifest.json` and can never pass it --
     * which locks the people who work on the launcher out of the launcher.
     *
     * The status itself is still reported honestly: an admin build says
     * out-of-date when it is out of date, because a stale bridge contract is
     * exactly what causes the confusing failures this gate exists to prevent,
     * and whoever is developing against it should know. What changes is only
     * whether the page is allowed to continue past it. Player builds compile
     * `enforced` as a literal true; there is nothing in them to toggle.
     *
     * Thread::Background: an HTTP round trip plus a SHA-256 of every listed
     * file. On the caller thread this would freeze the window for as long as
     * the install takes to hash.
     */
    dispatcher.register_command("update/check", Thread::Background,
        [&host, &window](const json::Value&, Responder responder) {
            // The canonical manifest comes from the update host, not from the
            // coordinator -- see kUpdateManifestUrl. The local copy is the one
            // the installer wrote into the game folder beside this exe, which
            // is what module_directory() is.
            const UpdateCheckResult check = check_for_updates(module_directory());

            const char* status = "check-failed";
            if (check.status == UpdateStatus::UpToDate) {
                status = "up-to-date";
            } else if (check.status == UpdateStatus::OutOfDate) {
                status = "out-of-date";
            }

            json::Value result = json::Value::object();
            result.set("status", std::string(status));
#ifdef CS_ADMIN_BUILD
            result.set("enforced", false);
#else
            result.set("enforced", true);
#endif
            result.set("localVersion", check.localVersion);
            result.set("remoteVersion", check.remoteVersion);
            result.set("changedCount", check.changedCount);
            result.set("removedCount", check.removedCount);
            result.set("message", check.message);
            // Whether "Update now" can hand over to the installer copy in the
            // game folder (see update/run).
            result.set("installerAvailable", window.updater_available());
            // An old installer copy (1.x) is not started: see updater_outdated().
            result.set("installerOutdated", window.updater_outdated());

            json::Value files = json::Value::array();
            for (const std::string& path : check.changed) {
                files.push_back(path);
            }
            result.set("changed", std::move(files));

            responder.ok(std::move(result));
        });

    /**
     * "Update now" on the out-of-date screen.
     *
     * Hands over to the installer copy in the game folder (--update
     * --then-play), which updates the changed files and opens the launcher
     * again, and closes this launcher, whose files are about to change. The
     * reply goes out before the window closes, as window/close does.
     *
     * When the copy is missing, or the player says no to the Windows prompt,
     * it fails and the launcher stays open on the same screen; the page says
     * what to do in the player's language.
     *
     * Thread::Caller: the Windows prompt wants the launcher's window as its
     * owner, and closing the window belongs on the thread that owns it.
     */
    dispatcher.register_command("update/run", Thread::Caller,
        [&window](const json::Value&, Responder responder) {
            if (window.updater_outdated()) {
                responder.fail("The installer in the game folder is too old. Download the newest one.");
                return;
            }
            if (!window.updater_available()) {
                responder.fail("The installer is not in the game folder.");
                return;
            }
            if (!window.start_updater()) {
                responder.fail("The update did not start.");
                return;
            }
            responder.ok();
            // quit, not close: with "keep running in the tray" on, close
            // would only hide the launcher and the update would find its
            // files still in use.
            window.quit();
        });
}

}  // namespace bridge
}  // namespace cs
