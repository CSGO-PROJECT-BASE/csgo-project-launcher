// ---------------------------------------------------------------------------
// Keeping the launcher, the game and the server agreeing on the inventory.
//
// Split out of web_view_host.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#if defined(CS_HAVE_WEBVIEW2)

#include "web_view_host_impl.hpp"

namespace cs {

// Asks the backend whether this player's inventory moved, and loads it if it
// did. Runs on the poll thread; the ADOPT happens on the window thread through
// WM_BACKEND_SYNC, because ClientState belongs to it.
void WebViewHost::Impl::poll_backend_inventory()
{
    if (!host.inventory().ready()) {
        return;
    }
    const unsigned long long steamId = host.inventory().status().steamId64;
    if (steamId == 0) {
        return;
    }
    // Only for the account actually signed in: an inventory belongs to a
    // player, and adopting one for a different email is corruption.
    if (host.state().active_player_email() != "steam:" + std::to_string(steamId)) {
        return;
    }

    // 14 Nov 2026: held while a quick open or auto trade-up is minting,
    // the same as the save (request_backend_push). Every load answered
    // mid-run is already behind the host -- the insta filter sells while
    // it runs -- and adopting one put sold skins back on screen. The
    // first tick after the run sees the version moved and loads once.
    if (host.inventory().bulk_mint_run_active()) {
        return;
    }
    bool changed = false;
    const bool polled = host.inventory().poll_backend_version(changed);
    // A Steam sign-in waiting to be sent goes with a full read.
    if (polled && host.inventory().take_full_load_request()) {
        changed = true;
    }
    // A refreshed voucher with no inventory change: inventory.txt still
    // has to be rewritten so the game carries the new one. Goes through
    // the push-result path, which already applies on the window thread.
    if (polled && !changed && host.inventory().take_voucher_changed()) {
        auto result = std::make_unique<BackendPushResult>();
        result->steamId = steamId;
        result->voucherChanged = true;
        if (hwnd != nullptr &&
            PostMessageW(hwnd, WM_BACKEND_PUSH_DONE, 0, reinterpret_cast<LPARAM>(result.get()))) {
            result.release();
        }
    }
    if (!polled || !changed) {
        return;
    }

    auto sync = std::make_unique<BackendSync>();
    sync->steamId = steamId;
    if (!host.inventory().load_player_inventory(sync->items, sync->defaultEquips,
                                                sync->walletBalanceCents)) {
        // The version moved but the load failed. Deliberately NOT adopted
        // and deliberately not recorded as seen -- the next tick asks
        // again, which is what makes a dropped connection self-healing.
        return;
    }

    if (hwnd == nullptr ||
        !PostMessageW(hwnd, WM_BACKEND_SYNC, 0, reinterpret_cast<LPARAM>(sync.get()))) {
        return;  // the window is gone; the unique_ptr frees it
    }
    sync.release();  // the handler owns it now
}

void WebViewHost::Impl::adopt_backend_sync(BackendSync& sync)
{
    // The signed-in account may have changed while the load was in flight.
    // Adopting another account's inventory would be corruption, not a
    // stale read.
    if (host.state().active_player_email() != "steam:" + std::to_string(sync.steamId)) {
        return;
    }
    // B3: adopted together and persisted once. As two calls this persisted
    // twice back to back for one logical change, and every persist rewrote
    // csgo_gc/inventory.txt -- two 42KB re-parses in the game, and two
    // rounds of dropped coordinator subscribers, for one grant.
    host.state().adopt_backend_snapshot(sync.walletBalanceCents,
                                        std::move(sync.items),
                                        std::move(sync.defaultEquips));

    // The authoritative inventory has now been read, which is the whole
    // condition backendAdopted stands for. Sign-in sets it when ITS load
    // works; when that load failed (the host was unreachable for a
    // moment) this is the first read, and without this line the session
    // never pushed anything for as long as it stayed open (10 Oct 2026).
    backendAdopted = true;

    // The page re-reads inventory/list. Sent after the adopt, so a read
    // that arrives immediately sees the new items rather than the old.
    if (bridge) {
        bridge->emit("inventory.changed");
    }
    debug_log("Inventory updated from the community server.");
}

// Runs `work` on the thread that owns ClientState and returns once it has.
bool WebViewHost::Impl::run_on_state_thread(const std::function<void()>& work)
{
    if (!work) {
        return false;
    }
    if (hwnd == nullptr || GetCurrentThreadId() == GetWindowThreadProcessId(hwnd, nullptr)) {
        work();
        return true;
    }
    using Clock = std::chrono::steady_clock;
    const auto started = Clock::now();
    // SHARED, NOT BORROWED (sweep, 27 Sep 2026). This used to pass the
    // address of `work` -- which lives in the caller's frame, and whose
    // lambda holds references into it -- and give up after five seconds.
    // But a timeout only cancels a message the window thread has not
    // started on; one it has already picked up runs to the end anyway. So
    // a window thread that reached the message at 4.9 seconds ran the
    // work after this function had returned "not run" and the caller's
    // frame was gone: a use-after-free, and the "not run" was a lie.
    const auto job = std::make_shared<StateThreadJob>(work);
    auto* holder = new std::shared_ptr<StateThreadJob>(job);
    DWORD_PTR sendResult = 0;
    bool ran = SendMessageTimeoutW(hwnd, WM_RUN_ON_STATE_THREAD, 0,
                                   reinterpret_cast<LPARAM>(holder),
                                   SMTO_NORMAL | SMTO_ABORTIFHUNG, 5000, &sendResult) != 0;
    if (!ran) {
        // Either the window thread never took the message (then this
        // claims the job and it can never run), or it has taken it and is
        // running it now (then this waits for it to finish, because the
        // work is using this caller's variables).
        int expected = StateThreadJob::kPending;
        if (!job->state.compare_exchange_strong(expected, StateThreadJob::kAbandoned)) {
            std::unique_lock<std::mutex> lock(job->mutex);
            job->finished.wait(lock, [&job] {
                return job->state.load() == StateThreadJob::kDone;
            });
            ran = true;
        }
        // A message the window never received is never delivered, so
        // `holder` is not freed by anybody in that case: a few bytes, on
        // a path that only happens when the window is gone or wedged.
    }
    const auto waitedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count();
    if (!ran) {
        // M24: NOT run inline. The work reads and writes ClientState,
        // which belongs to the window thread; running it here while that
        // thread is busy is a data race, and "busy" is exactly when this
        // path was taken. The caller gets false and says so.
        debug_log("run_on_state_thread: the window thread did not answer within 5s; the work was NOT run.");
        return false;
    }
    if (waitedMs > 50) {
        // Phase 0: contention on the window thread, in milliseconds.
        debug_log("run_on_state_thread: waited " + std::to_string(waitedMs) + "ms for the window thread");
    }
    return true;
}

void WebViewHost::Impl::gc_import_tick()
{
    // host_mode() is only known after connect_backend answers, and it can
    // move again; this is the edge detector. A no-op when nothing changed.
    update_inventory_service_hosting();

    // The game folder is not ours alone -- updaters, antivirus and a second
    // launcher instance shutting down have all been seen to take
    // mint_bridge.txt away while this bridge was still listening, which
    // breaks every unbox until a restart. Put it back. Stat-only when the
    // file is fine, which is every tick but the rare one.
    mintBridge.ensure_pairing_file();

    if (signingIn.load()) {
        return;  // a sign-in is mid-flight and is writing ClientState
    }
    if (pushDeferred.exchange(false)) {
        queue_backend_push();  // raised during that sign-in, dropped then
    }

    bool changed = false;
    if (host.state().gc_binding_deferred()) {
        // The bind is completed HERE rather than at bind time so the import
        // reads the file the game left behind before the launcher stamps
        // over it -- and only once the authoritative inventory has been
        // adopted, so what the import merges into is the server's
        // inventory rather than a stale local TSV.
        if (host.state().current_player() == nullptr) {
            return;
        }
        if (!backendAdopted && host.inventory().ready()) {
            return;  // the adopt is still coming
        }
        changed = host.state().activate_gc_inventory_binding();
    } else {
        changed = host.state().sync_inventory_from_gc();
    }

    if (!changed) {
        return;
    }
    // Adopt-then-emit, exactly like adopt_backend_sync: a page that reads
    // inventory/list the instant it sees this must see the new items.
    if (bridge) {
        bridge->emit("inventory.changed");
    }
    // The import ended in persist_state(), whose hook has already asked for
    // the push. Asking again coalesces into the same request and keeps the
    // ordering of this function readable.
    queue_backend_push();
}

// Asks for a backend push without performing one.
void WebViewHost::Impl::queue_deferred_persist()
{
    if (hwnd == nullptr) {
        return;
    }
    if (deferredPersistPosted.exchange(true)) {
        return;  // one is already queued and will write the latest state
    }
    if (!PostMessageW(hwnd, WM_DEFERRED_PERSIST, 0, 0)) {
        deferredPersistPosted.store(false);
    }
}

void WebViewHost::Impl::queue_backend_push()
{
    // pushStop is also the teardown latch for the persist hook, which stays
    // installed for the lifetime of this object -- see WM_DESTROY.
    if (pushStop.load() || pushGuard.load() || hwnd == nullptr) {
        return;
    }
    if (pushRequestPosted.exchange(true)) {
        return;  // one is already queued and will read the latest state
    }
    if (!PostMessageW(hwnd, WM_BACKEND_PUSH_REQUEST, 0, 0)) {
        pushRequestPosted.store(false);
    }
}

void WebViewHost::Impl::request_backend_push()
{
    if (signingIn.load()) {
        // The sign-in that is running owns ClientState, and the request
        // that arrives from inside it (the first-run migration) must not be
        // thrown away. The tick re-raises it.
        pushDeferred.store(true);
        return;
    }
    if (pushGuard.load() || !backendAdopted) {
        return;
    }
    if (!host.inventory().ready()) {
        return;
    }
    if (pass_link_now_ms() < armoryHoldUntilMs.load()) {
        // 10 Nov 2026: the game's Armory or pass page is buying (see
        // armoryHoldUntilMs). Held, not dropped, exactly like the quick
        // open below: the tick re-raises pushDeferred, so ONE save goes out
        // within a second or so of the last buy, and its answer carries the
        // fresh voucher for everything bought.
        pushDeferred.store(true);
        return;
    }
    if (host.inventory().bulk_mint_run_active()) {
        // 18 Oct 2026: a quick open or an auto trade-up is minting on the
        // host. Everything it changes is already stored there, and a save
        // snapshotted mid-run never matches a host that is minting under
        // it (MISSING + DEAD, then a full reload, every time). Held, not
        // dropped: the tick re-raises pushDeferred, so ONE push goes out
        // within a second of the run ending.
        pushDeferred.store(true);
        return;
    }
    const unsigned long long steamId = host.inventory().status().steamId64;
    if (steamId == 0) {
        return;
    }
    // Only the Steam-authenticated profile syncs with the backend: pushing
    // one account's inventory under another's identity is corruption, not
    // a stale read.
    if (host.state().active_player_email() != "steam:" + std::to_string(steamId)) {
        return;
    }

    // D7: every pushed item must carry its idempotency uid or the
    // server-side dedupe cannot tell a re-send from a new item -- which is
    // how one inventory became three thousand rows once.
    host.state().ensure_client_uids();

    auto push = std::make_unique<BackendPush>();
    push->steamId = steamId;
    push->items = host.state().active_inventory_snapshot();
    push->defaultEquips = host.state().active_default_equips_snapshot();
    push->walletBalanceCents = host.state().active_wallet_balance();
    {
        std::lock_guard<std::mutex> lock(pushMutex);
        pendingPush = std::move(push);  // single slot: the latest state wins
    }
    pushWake.notify_all();
}

// Tells the game about items that changed.
void WebViewHost::Impl::start_backend_push_worker()
{
    if (pushThread.joinable()) {
        return;
    }
    pushThread = spawn_guarded_thread("backend-push", [this]() {
        while (!pushStop.load()) {
            std::unique_ptr<BackendPush> job;
            {
                std::unique_lock<std::mutex> lock(pushMutex);
                pushWake.wait(lock, [this]() {
                    return pushStop.load() || pendingPush != nullptr;
                });
                if (pushStop.load()) {
                    return;
                }
                job = std::move(pendingPush);
            }
            if (!job) {
                continue;
            }
            std::vector<std::pair<int, long long>> assignedIds;
            bool inventoryReplaced = false;
            std::vector<InventoryItem> restoredRows;
            std::vector<std::pair<int, long long>> deadRows;
            // The no-change fingerprint inside makes a redundant push free,
            // and a push that DOES land advances the manager's own
            // inventoryVersion -- so the ten-second poll cannot read our
            // own write back as a remote change and adopt over us.
            if (!host.inventory().sync_player_inventory(job->items, job->defaultEquips,
                                                        job->walletBalanceCents,
                                                        assignedIds, inventoryReplaced,
                                                        &restoredRows, &deadRows)) {
                continue;
            }
            // A save the host answered with a new inventory voucher has
            // to reach inventory.txt even when nothing else changed: the
            // game re-publishes its cache to the server under it.
            const bool voucherChanged = host.inventory().take_voucher_changed();
            if (!inventoryReplaced && assignedIds.empty() && restoredRows.empty() && deadRows.empty()
                && !voucherChanged) {
                continue;  // nothing for the window thread to apply
            }
            auto result = std::make_unique<BackendPushResult>();
            result->steamId = job->steamId;
            result->inventoryReplaced = inventoryReplaced;
            result->voucherChanged = voucherChanged;
            result->assignedIds = std::move(assignedIds);
            result->restoredRows = std::move(restoredRows);
            result->deadRows = std::move(deadRows);
            if (inventoryReplaced) {
                result->items = std::move(job->items);
                result->defaultEquips = std::move(job->defaultEquips);
            }
            if (hwnd == nullptr ||
                !PostMessageW(hwnd, WM_BACKEND_PUSH_DONE, 0,
                              reinterpret_cast<LPARAM>(result.get()))) {
                continue;  // the window is gone; the unique_ptr frees it
            }
            result.release();  // the handler owns it now
        }
    });
}

void WebViewHost::Impl::apply_backend_push(BackendPushResult& result)
{
    // The signed-in account may have changed while the save was in flight.
    if (host.state().active_player_email() != "steam:" + std::to_string(result.steamId)) {
        return;
    }
    // The writes below persist, and every persist asks for a push. Without
    // this the launcher would push its own answer straight back at the
    // server. GraphicalClient called this dbSyncGuard_.
    pushGuard.store(true);
    if (result.inventoryReplaced) {
        host.state().adopt_db_inventory(std::move(result.items),
                                        std::move(result.defaultEquips));
    } else {
        host.state().update_db_item_ids(result.assignedIds);
    }
    if (!result.restoredRows.empty()) {
        // M27 (F18): onto the CURRENT state, ref by ref -- see the struct.
        host.state().adopt_host_rows(result.restoredRows);
    }
    if (!result.deadRows.empty()) {
        host.state().remove_dead_rows(result.deadRows);  // M31
    }
    if (result.voucherChanged) {
        host.state().refresh_gc_inventory_file();
    }
    pushGuard.store(false);

    // Requests raised while the guard was up were dropped; ask once now so
    // a real change made in that window is not lost. Free when there was
    // none -- the fingerprint short-circuits it.
    queue_backend_push();

    if (bridge) {
        bridge->emit("inventory.changed");
    }
}

}  // namespace cs

#endif  // CS_HAVE_WEBVIEW2
