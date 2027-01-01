#pragma once

// ---------------------------------------------------------------------------
// What every file in src/bridge shares.
//
// The bridge is the list of commands the launcher's pages can ask the C++ side for. Each feature has
// its own file here, named after it, with one register_..._commands() function that adds that feature's
// commands. bridge_commands.cpp calls them all, in order.
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "csgo_project/bridge_commands.hpp"
#include "csgo_project/clip_maker.hpp"
#include "csgo_project/demo_list.hpp"
#include "csgo_project/warmup_routines.hpp"
#include "csgo_project/demo_download_job.hpp"
#include "csgo_project/discord_link_host.hpp"
#include "csgo_project/discord_link_rules.hpp"
#include "csgo_project/member_perks.hpp"
#include "csgo_project/player_socials.hpp"
#include "csgo_project/video_upload.hpp"
#include "csgo_project/team_logo.hpp"
#include "csgo_project/fill_alert.hpp"
#include "csgo_project/idle_nudge.hpp"
#include "csgo_project/server_ping.hpp"
#include "csgo_project/app_host.hpp"
#include "csgo_project/bridge_dispatcher.hpp"
#include "csgo_project/season_pass.hpp"
#include "csgo_project/inventory_grants.hpp"
#include "csgo_project/inventory_manager.hpp"
#include "csgo_project/weapon_charms.hpp"
#include "csgo_project/shop_tools.hpp"
#include "csgo_project/team_bridge_commands.hpp"
#include "csgo_project/team_logo_files.hpp"
#include "csgo_project/launcher_log.hpp"
#include "base_item_catalog.hpp"
#include "csgo_project/inventory_price_cache.hpp"
#include "csgo_project/inventory_pricing.hpp"
#include "csgo_project/item_images.hpp"
#include "csgo_project/item_preview.hpp"
#include "csgo_project/source_assets.hpp"
#include "csgo_project/auction_client.hpp"
#include "csgo_project/cup_client.hpp"
#include "csgo_project/duel_client.hpp"
#include "csgo_project/tradeup.hpp"
#include "sound_player.hpp"
#include "locale_defaults.hpp"
#include "csgo_project/game_launch.hpp"
#include "csgo_project/http_client.hpp"
#include "csgo_project/json.hpp"
#include "csgo_project/elo_calculator.hpp"
#include "csgo_project/leaderboard.hpp"
#include "csgo_project/match_history.hpp"
#include "csgo_project/matchmaking_session.hpp"
#include "csgo_project/launcher_activity.hpp"
#include "csgo_project/steam_avatars.hpp"
#include "csgo_project/update_manifest.hpp"
#include "csgo_project/models.hpp"
#include "csgo_project/season.hpp"
#include "csgo_project/season_rewards.hpp"
#include <algorithm>
#include <iterator>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <chrono>
#include <cmath>
#include <ctime>
#include <exception>
#include <fstream>
#include <future>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <mutex>
#include <random>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace cs {
namespace bridge {

using Thread = BridgeDispatcher::Thread;
using Responder = BridgeDispatcher::Responder;

// ---------------------------------------------------------------------------
// TTL cache + single flight for expensive read commands.
//
// Every page of this launcher opens with a Background command that leaves the
// machine -- friends/list and shop/catalog hit the community backend under its
// one mutex, profile/view makes up to five round trips, the Elo commands each
// carry a 3-5s HTTP timeout. None of that data changes second to second, but
// every page OPEN paid for it again, which is the whole difference between a
// tab that appears and a tab that loads.
//
// The contract, shared by every user of this class:
//
//   serve() answers from a reply younger than the TTL -- key it by whatever
//   makes replies distinct (the account, a steamId, a limit; "" when there is
//   only one answer). fetch_mutex() is the single-flight gate: take it, serve()
//   again (the winner may have just refilled the cache while you waited), and
//   only then do the real work. store() ONLY the final successful reply --
//   failures and early-outs are never cached, so the next caller retries.
//
//   STALENESS IS HANDLED BY EVENTS, NOT BY THE TTL. register_bridge_commands
//   wires an emit-observer that drops the relevant caches the moment the
//   launcher announces a change (inventory.changed, social.changed, ...), so
//   an event-triggered re-read never sees the pre-change reply. The TTL is
//   only the ceiling for changes nothing announces.
// ---------------------------------------------------------------------------
class CommandCache {
public:
    explicit CommandCache(std::chrono::milliseconds ttl) : ttl_(ttl) {}

    /** Answers `responder` from a fresh cached reply. True when it did. */
    bool serve(const Responder& responder, const std::string& key)
    {
        json::Value reply;
        {
            // Copy out under the lock, answer outside it: ok() walks the
            // logger and the transport, and neither belongs under a lock an
            // emit-observer also takes.
            std::lock_guard<std::mutex> lock(mutex_);
            const auto found = entries_.find(key);
            if (found == entries_.end() ||
                std::chrono::steady_clock::now() - found->second.storedAt >= ttl_) {
                return false;
            }
            reply = found->second.value;
        }
        responder.ok(std::move(reply));
        return true;
    }

    void store(const std::string& key, const json::Value& value)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (entries_.size() >= kMaxEntries && entries_.find(key) == entries_.end()) {
            // Bounded the blunt way. Only profile/view keys by player, and a
            // session that has viewed 64 distinct profiles can afford to
            // re-fetch the next one.
            entries_.clear();
        }
        entries_[key] = Entry{value, std::chrono::steady_clock::now()};
    }

    void invalidate()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        entries_.clear();
    }

    /** The single-flight gate. Held for the duration of one real fetch. */
    std::mutex& fetch_mutex() { return fetchMutex_; }

private:
    struct Entry {
        json::Value value;
        std::chrono::steady_clock::time_point storedAt;
    };
    static constexpr std::size_t kMaxEntries = 64;

    const std::chrono::milliseconds ttl_;
    std::mutex mutex_;
    std::mutex fetchMutex_;
    std::unordered_map<std::string, Entry> entries_;
};

// Who may make highlight clips, asked of the host (7 Oct 2026): the owners'
// switch ("members", "everyone" or "off", see member_perks.hpp) and whether
// this account holds a membership. A host from before the switch does not
// say, and that is "members", as it always was. When the host cannot be
// reached nobody is a member and the switch reads "members".
struct ClipRule {
    std::string mode = "members";
    bool member = false;
    std::string role = "player";
    // 19 Nov 2026, free and paid limits (member_perks.hpp). A host from
    // before them does not send any, and then nothing is locked.
    int freeClips = 1;
    bool lockReplay = false;
    int replayHours = 24;
    bool lockStats = false;
    bool lockCoach = false;
};

// Everything the command files work with. Built once by register_bridge_commands(). The launcher's
// objects outlive the dispatcher; the caches are shared by the handlers that keep a copy.
struct BridgeContext {
    BridgeDispatcher& dispatcher;
    AppHost& host;
    WindowOps& window;
    GameProcess& game;
    MatchmakingSession& matchmaking;
    InventoryPricing& pricing;
    InventoryPriceCache& prices;
    ItemImageResolver& images;
    SoundPlayer& sounds;
    SessionOps& session;
    StartupTrace& startup;
    const HostIdentity& identity;

    std::shared_ptr<CommandCache> friendsCache;
    std::shared_ptr<CommandCache> shopCache;
    std::shared_ptr<CommandCache> eloProfileCache;
    std::shared_ptr<CommandCache> matchesCache;
    std::shared_ptr<CommandCache> leaderboardCache;
    std::shared_ptr<CommandCache> ratingsCache;
    std::shared_ptr<CommandCache> profileCache;
    std::shared_ptr<CommandCache> newsCache;
    std::shared_ptr<CommandCache> seasonRewardsCache;
};

// In bridge_shared.cpp.
const CurrencyDefinition& display_currency();
json::Value currency_json(const CurrencyDefinition& currency);
void set_money(json::Value& target, const char* key, long long cents,
               const CurrencyDefinition& currency);
bool valid_request_key(const std::string& key);
std::string purchase_unit_uid(const std::string& requestKey, unsigned long long steamId,
                              long long defIndex, unsigned long long flashId, long long quantity,
                              long long unitIndex);
bool is_sticker_container(std::string_view name);
bool is_weapon_case(std::string_view name);
std::string sanitize_field_value(std::string value);
unsigned long long parse_steam_id(const std::string& text);
json::Value season_numbers_json(const std::vector<int>& seasons);
// Sets "ladder" on a rating block, for the next rank bar.
void set_rank_ladder(json::Value& target);
std::string stats_mode_param(const json::Value& params);

// In bridge_commands.cpp.
const char* backend_mode_name(InventoryManager::BackendMode mode);

// In match_join.cpp.
void report_launch_failure(const std::string& steamId, bool forMatch, const std::string& message);
void join_server_in_game(AppHost& host, GameProcess& game, const std::string& connect,
                         const std::string& name, Responder responder);

// In clips_commands.cpp.
ClipRule ask_clip_rule(AppHost& host, unsigned long long steamId64);
int clip_limit_for(const ClipRule& rule, bool staff);
std::function<std::vector<std::map<std::string, std::string>>()> server_baselines_asker(
    AppHost& host, unsigned long long steamId64, const std::string& map, long long endedAt);
bool clip_request_from_demo(AppHost& host, const json::Value& params, clips::Request& request, std::string& why);

// In clip_uploads_commands.cpp.
video_upload::HostAccess video_host_access(AppHost& host);

// In matchmaking_commands.cpp.
const char* username_refusal(AppHost& host);

// One per feature file.
void register_missions_commands(BridgeContext& context);
void register_rating_commands(BridgeContext& context);
void register_game_launch_commands(BridgeContext& context);
void register_game_problem_commands(BridgeContext& context);  // 22 Dec 2026, game_problem_commands.cpp
void register_clips_commands(BridgeContext& context);
void register_clip_uploads_commands(BridgeContext& context);
void register_montage_commands(BridgeContext& context);
void register_demos_commands(BridgeContext& context);
void register_warmup_commands(BridgeContext& context);
void register_friends_commands(BridgeContext& context);
void register_matchmaking_commands(BridgeContext& context);
void register_server_list_commands(BridgeContext& context);
void register_party_commands(BridgeContext& context);
void register_match_history_commands(BridgeContext& context);
void register_profile_commands(BridgeContext& context);
void register_inventory_commands(BridgeContext& context);
void register_item_preview_commands(BridgeContext& context);
void register_skin_database_commands(BridgeContext& context);
void register_loadouts_commands(BridgeContext& context);
void register_match_drops_commands(BridgeContext& context);
void register_sticker_studio_commands(BridgeContext& context);
void register_charms_commands(BridgeContext& context);
void register_inventory_clear_commands(BridgeContext& context);
void register_trading_commands(BridgeContext& context);
void register_sign_in_commands(BridgeContext& context);
void register_join_commands(BridgeContext& context);  // join in the launcher, 27 Dec 2026
void register_important_messages_commands(BridgeContext& context);  // important staff messages, 27 Dec 2026
void register_settings_commands(BridgeContext& context);
void register_pass_commands(BridgeContext& context);
void register_shop_commands(BridgeContext& context);
void register_discord_commands(BridgeContext& context);
void register_update_commands(BridgeContext& context);
void register_news_commands(BridgeContext& context);
void register_tradeup_commands(BridgeContext& context);
void register_auction_commands(BridgeContext& context);
void register_cup_commands(BridgeContext& context);
void register_duels_commands(BridgeContext& context);
void register_quick_sell_commands(BridgeContext& context);
void register_quick_open_commands(BridgeContext& context);

}  // namespace bridge
}  // namespace cs
