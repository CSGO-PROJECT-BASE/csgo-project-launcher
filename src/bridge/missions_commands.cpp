// ---------------------------------------------------------------------------
// Missions and the creator code a player supports: "missions/...", "referral/...".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

namespace cs {
namespace bridge {

// One per feature file.
void register_missions_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;

    // -- missions -----------------------------------------------------------

    // The mission board.
    //
    // Thread::Background: this is a backend round trip (a database read on
    // the host, an HTTP call off it) and would freeze the window on the
    // caller thread. It no longer touches ClientState at all.
    //
    // THE BOARD IS THE HOST'S ANSWER. It used to be built from the profile's
    // local `wins` / `losses` counters, which nothing but the two "Simulate"
    // buttons ever moved -- a real match went to the Elo service and never
    // came back here -- and a claim added the reward to a wallet balance the
    // host refuses to take from a client (see the `save` action). So the page
    // showed 0 / 75 forever, and pressing CLAIM on anything that did get
    // there paid nothing and raised a refused_balance integrity alert.
    //
    // Now: progress is counted from elo_history on the host (the same rows
    // the profile page reads), a claim is a wallet_ledger row under a UNIQUE
    // key, and the reward is the catalog's figure unless an admin has set
    // one. See missions.hpp. This handler formats what it is told.
    // "Invite a friend" on the Missions page: this player's friend code, who
    // brought them in, and the friends they brought in. The host pays both
    // players once the new one has finished five matches.
    dispatcher.register_command("referral/view", Thread::Background,
        [&host](const json::Value&, Responder responder) {
            ReferralView view;
            std::string error;
            if (!host.inventory().referral_view(view, error)) {
                responder.fail(error.empty() ? "Your friend code is unavailable right now." : error);
                return;
            }
            json::Value result = json::Value::object();
            result.set("code", view.code);
            result.set("referredBy", view.referredBy);
            result.set("canEnterCode", view.canEnterCode);
            // The case this player received for joining with a friend's code.
            result.set("joinedCase", view.joinedCase);
            result.set("joinedCases", view.joinedCases);
            result.set("matchesNeeded", view.matchesNeeded);
            result.set("rewardCases", view.rewardCases);
            // Players who used a creator code: numbers, never names.
            result.set("creatorUsed", view.creatorUsed);
            result.set("creatorRewarded", view.creatorRewarded);
            json::Value friends = json::Value::array();
            for (const ReferralFriend& friendRow : view.friends) {
                json::Value row = json::Value::object();
                row.set("steamId", std::to_string(friendRow.steamId));
                row.set("name", friendRow.name);
                row.set("matches", friendRow.matches);
                row.set("rewarded", friendRow.rewarded);
                // The case this player received for bringing this friend in.
                row.set("caseName", friendRow.caseName);
                row.set("cases", friendRow.cases);
                row.set("refused", friendRow.refused);
                friends.push_back(row);
            }
            result.set("friends", friends);
            responder.ok(std::move(result));
        });

    dispatcher.register_command("referral/set", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            std::string error;
            if (!host.inventory().set_referrer(params["code"].as_string(), error)) {
                responder.fail(error.empty() ? "That code could not be saved." : error);
                return;
            }
            json::Value result = json::Value::object();
            result.set("message", "Saved. You will both get cases after your fifth match.");
            responder.ok(std::move(result));
        });

    dispatcher.register_command("missions/list", Thread::Background,
        [&host](const json::Value&, Responder responder) {
            json::Value result = json::Value::object();
            if (host.inventory().status().steamId64 == 0) {
                // No signed-out view to reproduce: progress with no player
                // would be zeros, and a row of zeros reads as real progress.
                result.set("signedIn", false);
                result.set("missions", json::Value::array());
                responder.ok(std::move(result));
                return;
            }

            MissionBoard board;
            std::string error;
            if (!host.inventory().missions_board(board, error)) {
                responder.fail(error.empty() ? "Missions are unavailable right now." : error);
                return;
            }

            result.set("signedIn", true);
            const CurrencyDefinition& currency = display_currency();
            if (board.walletCents >= 0) {
                set_money(result, "wallet", board.walletCents, currency);
            }
            result.set("currency", currency.code);
            // The host's own counts, so the page can say "12 played, 7 won"
            // above the bars and a player can check the bars against them.
            result.set("played", board.progress.played);
            result.set("won", board.progress.won);
            // 25 Oct 2026: false for the season that was running when the
            // season missions came in -- its counts are every match so far.
            result.set("perSeason", board.progress.seasonNumber > 0);

            // What is finished and unpaid, totalled HERE, because a total is
            // money and money is formatted in exactly one place.
            long long readyCents = 0;
            long long readyStars = 0;
            int completed = 0;
            json::Value missions = json::Value::array();
            for (const MissionBoardRow& row : board.rows) {
                const MissionDef* mission = find_mission(row.id);
                if (mission == nullptr) {
                    continue;
                }
                if (row.complete) {
                    ++completed;
                    if (!row.claimed) {
                        readyCents += row.rewardCents;
                        readyStars += row.rewardStars;
                    }
                }
                json::Value entry = json::Value::object();
                entry.set("id", row.id);
                entry.set("title", mission->title);
                entry.set("description", mission->description);
                // The page splits the board into two tracks on this flag; it
                // crosses as the word it means rather than a bare boolean.
                entry.set("track", row.winsMetric ? "win" : "play");
                // "lifetime", "daily" or "weekly", and when a repeating one
                // starts again (unix seconds; 0 for lifetime).
                entry.set("period", row.period == MissionPeriod::Daily    ? "daily"
                                    : row.period == MissionPeriod::Weekly ? "weekly"
                                                                          : "lifetime");
                entry.set("resetsAt", row.resetsAt);
                entry.set("target", row.target);
                set_money(entry, "reward", row.rewardCents, currency);
                // 6 Nov 2026: the Season Pass Stars it pays as well, as
                // the host says (0 = none; a host from before the pass says
                // none for every mission).
                entry.set("rewardStars", row.rewardStars);
                entry.set("progress", row.progress);
                entry.set("complete", row.complete);
                entry.set("claimed", row.claimed);
                // The state the card acts on. Three states, not two: not done,
                // done and owed, done and paid -- and the middle one is the
                // whole reason this page has a button.
                entry.set("claimable", row.complete && !row.claimed);
                missions.push_back(std::move(entry));
            }
            set_money(result, "ready", readyCents, currency);
            result.set("readyStars", readyStars);
            result.set("completed", completed);
            result.set("missions", std::move(missions));
            responder.ok(std::move(result));
        });

    /**
     * Pays one finished mission.
     *
     * Thread::Background for the same reason missions/list is: the host does
     * the work, and this waits on it.
     *
     * Every rule lives on the host (InventoryRepository::claim_mission) --
     * exists, finished on the host's own count, not already in the ledger --
     * rather than here, so the page cannot be the thing that decides whether
     * a reward is owed, and neither can a launcher that has edited its own
     * match count. This handler validates that an id was sent and reports
     * what happened.
     */
    dispatcher.register_command("missions/claim", Thread::Background,
        [&host, &dispatcher](const json::Value& params, Responder responder) {
            if (!params["missionId"].is_number()) {
                responder.fail("No mission to claim.");
                return;
            }
            const int missionId = static_cast<int>(params["missionId"].as_integer(0));

            long long awarded = 0;
            long long balanceAfter = -1;
            long long stars = 0;
            std::string error;
            if (!host.inventory().mission_claim(missionId, awarded, balanceAfter, error, &stars)) {
                responder.fail(error.empty() ? "That reward could not be claimed." : error);
                return;
            }

            // The launcher's own copy of the balance, so the header pill moves
            // now rather than on the next inventory sync -- and so the next
            // sync does not carry a stale figure the host would log as a
            // mismatch. On the state thread, like the shop purchase: this
            // handler is on a worker and ClientState is not.
            if (balanceAfter >= 0) {
                host.run_on_state_thread([&]() {
                    host.state().adopt_wallet_balance(balanceAfter);
                });
            }

            const CurrencyDefinition& currency = display_currency();
            json::Value result = json::Value::object();
            set_money(result, "awarded", awarded, currency);
            if (balanceAfter >= 0) {
                set_money(result, "wallet", balanceAfter, currency);
            }
            result.set("currency", currency.code);
            // The amount is formatted by the same function that formats it on
            // the card the player just pressed, so the receipt and the board
            // cannot disagree about what a reward was worth.
            result.set("stars", stars);  // 6 Nov 2026: the Season Pass Stars it paid
            result.set("message", "Claimed " + format_currency_value(awarded, currency) +
                                      (stars > 0 ? " and +" + std::to_string(stars) + " Stars" : std::string()) +
                                      ".");
            responder.ok(std::move(result));

            // The wallet moved, and it is shown in the header on every page.
            dispatcher.emit("inventory.changed");
            // ...and Stars may have: the game's pass pages hear about it on the
            // next refresh, which this schedules now (PASS_LINK_SPEC.md 4).
            host.notify_pass_changed();
        });
}

}  // namespace bridge
}  // namespace cs
