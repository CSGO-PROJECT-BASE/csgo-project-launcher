// Every team command for the page, player and admin. What other files may use
// from here is listed in team_bridge_commands.hpp.

#include "csgo_project/team_bridge_commands.hpp"

#include "csgo_project/app_host.hpp"
#include "csgo_project/bridge_dispatcher.hpp"
#include "csgo_project/game_launch.hpp"
#include "csgo_project/inventory_pricing.hpp"
#include "csgo_project/team_client.hpp"
#include "csgo_project/team_features_answer.hpp"
#include "locale_defaults.hpp"

#include <chrono>
#include <memory>
#include <mutex>
#include <string>

namespace cs {

namespace {

using Thread = BridgeDispatcher::Thread;
using Responder = BridgeDispatcher::Responder;

// The result the page gets when the gate is shut (or the host predates the
// route). NOT an error: an old launcher against a new host, or a player
// against a gated host, are both "there is nothing here", and a page that
// throws on that is a page that reports an outage to every player.
json::Value unavailable_features()
{
    json::Value result = json::Value::object();
    result.set("teamMode", false);
    result.set("isAdmin", false);
    result.set("available", false);
    return result;
}

/**
 * The display currency, as bridge_commands.cpp resolves it (same config key,
 * same fallback). Attached to every team reply as `money` so the page can
 * format the fees the host quotes in cents -- the launcher's rule that
 * money crosses the bridge with a way to format it.
 */
json::Value money_json()
{
    const std::map<std::string, std::string> config = read_launcher_config(controller_config_path());
    const auto found = config.find("currency");
    std::string code = found == config.end() ? std::string() : found->second;
    if (code.empty()) {
        code = default_currency_code();
    }
    const CurrencyDefinition* currency = find_currency(code);
    if (currency == nullptr) {
        currency = find_currency("USD");
    }
    json::Value value = json::Value::object();
    if (currency != nullptr) {
        value.set("code", currency->code);
        value.set("symbol", currency->symbol);
        value.set("rateFromUsd", currency->rateFromUsd);
        value.set("decimals", currency->decimals);
    } else {
        value.set("code", "USD");
        value.set("symbol", "$");
        value.set("rateFromUsd", 1.0);
        value.set("decimals", 2);
    }
    return value;
}

/**
 * One pass-through: params in, the host's JSON out. The host's own "ok" is
 * stripped (the bridge has its own ok/fail envelope) and an "available"
 * flag is added so a page can tell a gated answer from a broken one.
 */
void pass_through(AppHost& host, const std::string& action, const json::Value& params,
                  const Responder& responder, const std::string& emitOnSuccess,
                  BridgeDispatcher& dispatcher)
{
    TeamClient client(host);
    const TeamClient::Reply reply = client.call(action, params);
    if (reply.gated()) {
        responder.fail("Team mode is not available.");
        return;
    }
    if (!reply.ok) {
        responder.fail(reply.error.empty() ? "The host refused the request." : reply.error);
        return;
    }
    json::Value result = json::Value::object();
    for (const auto& member : reply.result.members()) {
        if (member.first != "ok") {
            result.set(member.first, member.second);
        }
    }
    result.set("available", true);
    result.set("money", money_json());
    responder.ok(std::move(result));
    if (!emitOnSuccess.empty()) {
        dispatcher.emit(emitOnSuccess);
    }
}

struct Passthrough {
    const char* command;
    const char* action;
    const char* emitOnSuccess;  // bridge event after a successful call, or ""
};

// Every build: the pages a player sees.
const Passthrough kPlayerCommands[] = {
    {"team/seasons", "seasons", ""},
    // Step 2: teams, joining, LFT. Mutations emit team.update locally so the
    // page re-reads at once, before (and regardless of) the host's broadcast.
    {"team/home", "home", ""},
    {"team/get", "team_get", ""},
    {"team/list", "team_list", ""},
    {"team/of", "team_of", ""},
    {"team/create", "team_create", "team.update"},
    {"team/rename", "team_rename", "team.update"},
    {"team/logo-set", "team_logo_set", "team.update"},
    {"team/logo-clear", "team_logo_clear", "team.update"},
    {"team/disband", "team_disband", "team.update"},
    {"team/transfer", "team_transfer", "team.update"},
    {"team/role", "team_role", "team.update"},
    {"team/kick", "team_kick", "team.update"},
    {"team/leave", "team_leave", "team.update"},
    {"team/claim", "team_claim", "team.update"},
    {"team/request-create", "request_create", "team.update"},
    {"team/request-cancel", "request_cancel", "team.update"},
    {"team/request-resolve", "request_resolve", "team.update"},
    {"team/invite-create", "invite_create", "team.update"},
    {"team/invite-cancel", "invite_cancel", "team.update"},
    {"team/invite-resolve", "invite_resolve", "team.update"},
    {"team/lft-set", "lft_set", "team.update"},
    {"team/lft-list", "lft_list", ""},
    {"team/player-search", "player_search", ""},
    // Step 3: matches, leaderboard, stats, availability. Team challenges and
    // booked matches were here until 24 Dec 2026 (the owner: "Gone").
    {"team/leaderboard", "leaderboard", ""},
    {"team/stats", "team_stats", ""},
    {"team/matches", "team_matches", ""},
    // 24 Dec 2026: the new league's matches, with points or why one did not count.
    {"team/league-matches", "league_matches", ""},
    {"team/match", "match_get", ""},
    {"team/availability-get", "availability_get", ""},
    {"team/availability-set", "availability_set", "team.update"},
    // League rewards (8 Oct 2026): both prize tables, for the
    // Leaderboard's and the Major's Rewards tabs.
    {"team/rewards", "rewards", ""},
    // The Major (10 Nov 2026): the bracket and times, and the captain's calendar.
    {"team/major-state", "major_state", ""},
    {"team/major-times-set", "major_times_set", "team.update"},
};

// Admin build only: the Team Mode section of the admin panel. The host
// re-authorises every one against admin_whitelist; this list only decides
// which launcher binaries carry the command at all, the same way the rest of
// the "admin/" commands are compiled out of player builds.
const Passthrough kAdminCommands[] = {
    {"admin/team-config", "admin_config", ""},
    {"admin/team-config-set", "admin_config_set", "team.update"},
    {"admin/team-wipe", "admin_wipe", "team.update"},
    {"admin/team-seasons", "admin_seasons", ""},
    {"admin/team-season-create", "admin_season_create", "team.update"},
    {"admin/team-season-update", "admin_season_update", "team.update"},
    {"admin/team-season-delete", "admin_season_delete", "team.update"},
    {"admin/team-teams", "admin_teams", ""},
    {"admin/team-action", "admin_team_action", "team.update"},
    {"admin/team-match-void", "admin_match_void", "team.update"},
    {"admin/team-points-adjust", "admin_points_adjust", "team.update"},
    // League rewards (8 Oct 2026): the Major tab's editors, the
    // "pay again" button and the ledger.
    {"admin/team-rewards-set", "admin_rewards_set", "team.update"},
    {"admin/team-rewards-pay", "admin_rewards_pay", "team.update"},
    {"admin/team-reward-grants", "admin_reward_grants", ""},
    {"admin/team-reward-grant-check", "admin_reward_grant_check", "team.update"},
    // The Major (10 Nov 2026): make it, call it off, move a match, set a winner.
    {"admin/team-major-action", "admin_major_action", "team.update"},
};

/**
 * The one cached read. `team/features` is asked by the shell on every
 * mount and by every gated page; the answer changes when an admin flips a
 * key (broadcast as team.update) or the account changes, and otherwise
 * within the TTL.
 */
class FeaturesCache {
public:
    bool serve(json::Value& out)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!valid_ || std::chrono::steady_clock::now() - storedAt_ > std::chrono::seconds(30)) {
            return false;
        }
        out = value_;
        return true;
    }
    void store(const json::Value& value)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        value_ = value;
        storedAt_ = std::chrono::steady_clock::now();
        valid_ = true;
        haveLastGood_ = true;
    }
    void invalidate()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        valid_ = false;
    }
    /**
     * The last good answer, however old (24 Dec 2026): served, marked
     * unreadable, when the host cannot be asked. Kept across team.update;
     * forgotten on a sign-in change, where it would be another account's.
     */
    bool last_good(json::Value& out)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!haveLastGood_) return false;
        out = value_;
        return true;
    }
    void forget()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        valid_ = false;
        haveLastGood_ = false;
    }

private:
    std::mutex mutex_;
    bool valid_ = false;
    bool haveLastGood_ = false;
    json::Value value_;
    std::chrono::steady_clock::time_point storedAt_{};
};

}  // namespace

// Registers every team command the pages can call.
void register_team_bridge_commands(BridgeDispatcher& dispatcher, AppHost& host, bool adminBuild)
{
    const auto featuresCache = std::make_shared<FeaturesCache>();
    dispatcher.add_emit_observer([featuresCache](const std::string& event) {
        if (event == "auth.changed") {
            featuresCache->forget();
        } else if (event == "team.update" || event == "client.status-changed") {
            featuresCache->invalidate();
        }
    });

    // The gate check. Comes from the host and only the host: there is no
    // client-side constant, and a launcher whose host says "no" (or 404s)
    // draws none of the team pages.
    dispatcher.register_command("team/features", Thread::Background,
        [&host, featuresCache](const json::Value&, Responder responder) {
            json::Value cached;
            if (featuresCache->serve(cached)) {
                responder.ok(std::move(cached));
                return;
            }
            TeamClient client(host);
            const TeamClient::Reply reply = client.call("features", json::Value::object());
            // 24 Dec 2026 (review): a real "no" is a good answer with teamMode
            // false. Anything else (no connection, a host error, a 404 while
            // the host stops or starts) is "could not be read", never "off";
            // the rules are in team_features_answer.hpp. Still answered as ok
            // so the shell keeps rendering.
            const FeaturesReply kind = classify_features_reply(reply.ok, reply.status);
            json::Value lastGood;
            const bool haveLastGood = featuresCache->last_good(lastGood);
            const FeaturesAnswer answer = features_answer(kind, haveLastGood);
            json::Value result;
            if (kind == FeaturesReply::Failed) {
                result = answer.useLastGood ? lastGood : unavailable_features();
            } else {
                result = json::Value::object();
                for (const auto& member : reply.result.members()) {
                    if (member.first != "ok") {
                        result.set(member.first, member.second);
                    }
                }
                result.set("available", true);
            }
            if (answer.unreadable) result.set("unreadable", true);
            if (answer.cache) featuresCache->store(result);
            responder.ok(std::move(result));
        });

    for (const Passthrough& entry : kPlayerCommands) {
        const std::string action = entry.action;
        const std::string emitOnSuccess = entry.emitOnSuccess;
        dispatcher.register_command(entry.command, Thread::Background,
            [&host, &dispatcher, action, emitOnSuccess](const json::Value& params, Responder responder) {
                pass_through(host, action, params, responder, emitOnSuccess, dispatcher);
            });
    }

    if (!adminBuild) {
        return;
    }
    for (const Passthrough& entry : kAdminCommands) {
        const std::string action = entry.action;
        const std::string emitOnSuccess = entry.emitOnSuccess;
        dispatcher.register_command(entry.command, Thread::Background,
            [&host, &dispatcher, action, emitOnSuccess](const json::Value& params, Responder responder) {
                pass_through(host, action, params, responder, emitOnSuccess, dispatcher);
            });
    }
}

}  // namespace cs
