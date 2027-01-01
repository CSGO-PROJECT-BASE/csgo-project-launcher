// ---------------------------------------------------------------------------
// The three loadouts a player can switch between: "loadout/...".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

namespace cs {
namespace bridge {

// Registers the commands for the three loadouts a player can switch between.
void register_loadouts_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;

    // THREE LOADOUTS TO SWITCH BETWEEN (30 Nov 2026) -- see loadout_sets.hpp.
    //
    // loadout/sets answers { active, sets: [{ id, used, items, name }] }:
    // which of the three is on, which have been used, how many items each one
    // that is off names (the page counts the one that is on from the
    // inventory), and the player's own name for each (empty when not named).
    //
    // loadout/rename { id, name } names one; an empty name takes the name
    // off. It answers the name as stored (trimmed, at most 24 characters).
    //
    // loadout/switch { to } switches. In order:
    //   1. the same refusals as an equip (signed in, game closed);
    //   2. what is on now is read on the state thread;
    //   3. the host keeps that under the loadout being left and hands back
    //      the one asked for;
    //   4. the launcher puts it on (state thread) and tells the host it did.
    // A loadout never used before starts as a copy of what is on, so step 4
    // has nothing to do then. If the launcher never gets to step 4 (the
    // answer was lost on the way), the host remembers, and the next
    // loadout/sets or loadout/switch finishes the job -- that is what
    // `finish_pending` below is.
    //
    // Both are Background: a host round trip.
    const auto apply_loadout_from_host = [&host, &dispatcher](int number, const LoadoutSnapshot& snapshot,
                                                              int& appliedOut, int& skippedOut) {
        ActionResult applied;
        host.run_on_state_thread([&]() {
            applied = host.state().apply_loadout_snapshot(snapshot, appliedOut, skippedOut);
        });
        if (!applied.success) {
            return false;
        }
        // Confirmed after it is on. A lost confirm only means the host hands
        // the same text back once more, which puts on what is already on.
        std::string confirmError;
        for (int attempt = 0; attempt < 2; ++attempt) {
            if (host.inventory().confirm_loadout_set(number, confirmError)) {
                break;
            }
        }
        dispatcher.emit("inventory.changed");
        return true;
    };

    dispatcher.register_command("loadout/sets", Thread::Background,
        [&host, apply_loadout_from_host](const json::Value&, Responder responder) {
            InventoryManager::LoadoutSetsState sets;
            std::string error;
            if (!host.inventory().load_loadout_sets(sets, error)) {
                responder.fail(error.empty() ? "Your loadouts could not be read." : error);
                return;
            }
            if (sets.pending) {
                // The host switched but this launcher never put it on. Do it
                // now, unless the game is open (it owns the loadout then; the
                // next ask after it closes finishes the job).
                ActionResult refusal;
                host.run_on_state_thread([&]() { refusal = host.state().loadout_change_refusal(); });
                if (refusal.success) {
                    int applied = 0;
                    int skipped = 0;
                    apply_loadout_from_host(sets.active, sets.pendingSnapshot, applied, skipped);
                }
            }
            json::Value list = json::Value::array();
            for (int number = 1; number <= kLoadoutSetCount; ++number) {
                json::Value row = json::Value::object();
                bool used = number == sets.active;
                long long items = 0;
                for (const auto& entry : sets.used) {
                    if (entry.first == number) {
                        used = true;
                        items = entry.second;
                    }
                }
                row.set("id", static_cast<long long>(number));
                row.set("used", used);
                row.set("items", items);
                row.set("name", sets.names[static_cast<std::size_t>(number - 1)]);
                list.push_back(std::move(row));
            }
            json::Value payload = json::Value::object();
            payload.set("active", static_cast<long long>(sets.active));
            payload.set("sets", std::move(list));
            responder.ok(std::move(payload));
        });

    dispatcher.register_command("loadout/rename", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            const int number = static_cast<int>(params["id"].as_integer(0));
            if (!valid_loadout_set(number)) {
                responder.fail("There is no loadout with that number.");
                return;
            }
            std::string stored;
            std::string error;
            if (!host.inventory().rename_loadout_set(number, params["name"].as_string(), stored, error)) {
                responder.fail(error.empty() ? "That loadout could not be renamed." : error);
                return;
            }
            json::Value payload = json::Value::object();
            payload.set("id", static_cast<long long>(number));
            payload.set("name", stored);
            responder.ok(std::move(payload));
        });

    dispatcher.register_command("loadout/switch", Thread::Background,
        [&host, apply_loadout_from_host](const json::Value& params, Responder responder) {
            const int to = static_cast<int>(params["to"].as_integer(0));
            if (!valid_loadout_set(to)) {
                responder.fail("There is no loadout with that number.");
                return;
            }
            ActionResult refusal;
            LoadoutSnapshot current;
            host.run_on_state_thread([&]() {
                refusal = host.state().loadout_change_refusal();
                if (refusal.success) {
                    current = host.state().loadout_snapshot();
                }
            });
            if (!refusal.success) {
                responder.fail(refusal.message);
                return;
            }
            InventoryManager::LoadoutSwitchResult result;
            std::string error;
            if (!host.inventory().switch_loadout_set(to, current, result, error)) {
                responder.fail(error.empty() ? "That loadout could not be switched to." : error);
                return;
            }
            int applied = 0;
            int skipped = 0;
            if (result.apply && !apply_loadout_from_host(result.active, result.snapshot, applied, skipped)) {
                responder.fail("That loadout could not be put on. Open the Loadout page again to retry.");
                return;
            }
            json::Value payload = json::Value::object();
            payload.set("active", static_cast<long long>(result.active));
            // fresh: never used before, so it started as a copy of what was on.
            payload.set("fresh", result.fresh);
            // changed: something was put on (false for a fresh loadout, and
            // for a press on the loadout that is already on).
            payload.set("changed", result.apply);
            // missing: items this loadout named that are no longer in the
            // inventory or are in a storage unit; those slots are stock.
            payload.set("missing", static_cast<long long>(skipped));
            responder.ok(std::move(payload));
        });
}

}  // namespace bridge
}  // namespace cs
