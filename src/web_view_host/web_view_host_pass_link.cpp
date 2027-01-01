// ---------------------------------------------------------------------------
// The Season Pass, kept linked to the game.
//
// Split out of web_view_host.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#if defined(CS_HAVE_WEBVIEW2)

#include "web_view_host_impl.hpp"

namespace cs {

// ---- the Season Pass, linked to the game (6 Nov 2026) ---------------
//
// the owner: "tie in the launcher battlepass to the in game one (link them)". The
// host keeps the pass; the game reads it from inventory.txt's
// "cs_operation" block (season_pass_link.hpp), which this keeps in step
// with the host's pass_state answer.
//
// When it asks: at once when the game starts (the GC reads inventory.txt
// straight away), every 60 s while the game runs, every 5 minutes when it
// does not, right after anything that moved the pass -- a pass drop
// claimed or an Armory buy in game (the mint bridge, below), a pass drop
// or a mission claimed on the launcher's pages (AppHost::
// notify_pass_changed) -- and again 15 s after a failed attempt.
long long WebViewHost::Impl::pass_link_now_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// Every second, on the window thread (WM_TIMER).
void WebViewHost::Impl::pass_link_tick()
{
    if (host_ui_mode()) {
        return;  // the host window has no player
    }
    // 10 Nov 2026: the refresh an Armory buy or a pass claim asked for, once
    // the buying has stopped (armoryHoldUntilMs).
    if (passLinkAfterArmory.load() && pass_link_now_ms() >= armoryHoldUntilMs.load() &&
        passLinkAfterArmory.exchange(false)) {
        refresh_pass_link("armory");
    }
    const bool gameRunning = game.running() || mintBridge.seconds_since_game_spoke() <= kGameHeartbeatSeconds;
    const bool gameJustStarted = gameRunning && !passLinkGameWasRunning;
    passLinkGameWasRunning = gameRunning;
    const long long now = pass_link_now_ms();
    const long long lastOk = passLinkLastOkMs.load();
    const long long lastTried = passLinkLastTriedMs.load();
    const long long every = gameRunning ? 60000 : 300000;
    const bool due = gameJustStarted ||
                     ((lastTried == 0 || now - lastTried >= 15000) && (lastOk == 0 || now - lastOk >= every));
    if (due) {
        refresh_pass_link(gameJustStarted ? "game start" : "tick");
    }
}

// Asks the host for the pass on a worker thread and, when the block
// changed or the host claimed drops for the player (a lap's leftovers,
// see inventory_pass.cpp), rewrites inventory.txt from the window thread.
void WebViewHost::Impl::refresh_pass_link(const char* why)
{
    if (host_ui_mode()) {
        return;
    }
    if (passLinkBusy.exchange(true)) {
        passLinkAgain.store(true);  // the running one asks once more when it is done
        return;
    }
    passLinkLastTriedMs.store(pass_link_now_ms());
    // Guarded and kept (10 Nov 2026): an unexpected error is logged
    // instead of closing the launcher, and run() waits for the worker at
    // shutdown instead of letting it touch a window that has gone.
    std::lock_guard<std::mutex> threadLock(passLinkThreadMutex);
    if (backgroundJobsStop.load()) {
        passLinkBusy.store(false);
        return;
    }
    if (passLinkThread.joinable()) {
        passLinkThread.join();  // the previous one has already finished (it cleared passLinkBusy)
    }
    passLinkThread = spawn_guarded_thread("season-pass-refresh", [this, reason = std::string(why)] {
        // Cleared however this ends, an error included, so one bad answer
        // cannot stop the pass from ever being refreshed again.
        struct BusyReset {
            std::atomic<bool>& busy;
            ~BusyReset() { busy.store(false); }
        } busyReset{passLinkBusy};
        for (;;) {
            passLinkAgain.store(false);
            std::vector<std::string> lines;
            std::string error;
            bool known = false;
            std::string block;
            std::vector<InventoryItem> granted;
            if (host.inventory().pass_request("pass_state", std::string(), lines, error)) {
                season_pass::LinkState state;
                if (season_pass::parse_link_state(lines, state)) {
                    block = season_pass::gc_operation_block(state);
                    known = true;
                }
                for (const std::string& line : lines) {
                    InventoryItem item;
                    if (line.rfind("ITEM\t", 0) == 0 && InventoryManager::parse_service_item_line(line, item)) {
                        granted.push_back(std::move(item));
                    }
                }
            } else if (error == InventoryManager::kSeasonPassNotLive) {
                known = true;  // a host without the pass: no block, the game's operation is off
            }
            if (known) {
                passLinkLastOkMs.store(pass_link_now_ms());
                bool changed = false;
                {
                    std::lock_guard<std::mutex> lock(passLinkMutex);
                    changed = passLinkBlock != block;
                    passLinkBlock = block;
                }
                if (changed || !granted.empty()) {
                    run_on_state_thread([this, granted] {
                        const bool adopted =
                            !granted.empty() && host.state().adopt_host_minted_items(granted, /*persistNow=*/false);
                        host.state().refresh_gc_inventory_file();
                        if (adopted) {
                            queue_deferred_persist();
                        }
                    });
                    if (!granted.empty() && bridge) {
                        bridge->emit("inventory.changed");
                    }
                    debug_log("season pass: " + reason + ": " +
                              (block.empty() ? std::string("off for this player")
                                             : std::string("block rewritten")) +
                              (granted.empty() ? std::string()
                                               : ", " + std::to_string(granted.size()) +
                                                     " item(s) the host claimed at the lap's end"));
                }
            } else {
                debug_log("season pass: " + reason + ": the host did not answer pass_state (" + error +
                          "); trying again shortly");
            }
            if (!passLinkAgain.load() || backgroundJobsStop.load()) {
                break;
            }
        }
    });
}

}  // namespace cs

#endif  // CS_HAVE_WEBVIEW2
