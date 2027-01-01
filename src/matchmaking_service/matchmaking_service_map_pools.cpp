// ---------------------------------------------------------------------------
// The map pools the Admin page edits.
//
// Split out of matchmaking_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "matchmaking_service_internal.hpp"

namespace cs {

// The map pools the admin Map Pool page saves (8 Oct 2026), kept in
// csgo_project_map_pools.cfg beside the host so they survive a restart.
void MatchmakingService::load_map_pools_locked()
{
    if (stateDirectory_.empty()) {
        return;
    }
    std::ifstream file(stateDirectory_ / "csgo_project_map_pools.cfg");
    if (!file.is_open()) {
        return;  // nothing saved yet: the defaults (and the cfg) stand
    }
    std::ostringstream contents;
    contents << file.rdbuf();
    const auto values = parse_kv_lines(contents.str());
    const auto apply = [&values, this](const char* key, bool wingman, std::vector<std::string>& pool) {
        const auto found = values.find(key);
        if (found == values.end()) {
            return;
        }
        // A map that is no longer offered is dropped rather than the whole
        // line being thrown away; a line left with too few maps is ignored.
        std::vector<std::string> maps;
        for (const std::string& name : split_pool(found->second)) {
            if (pool_choice_allowed(name, wingman) ||
                std::find(pool.begin(), pool.end(), name) != pool.end()) {
                maps.push_back(name);
            } else {
                log(std::string("MM: map pools file - ") + name + " is not a map the " + key +
                    " pool can have, so it was left out.");
            }
        }
        if (maps.size() < kMinPoolMaps || maps.size() > kMaxPoolMaps) {
            log(std::string("MM: map pools file - the ") + key + " line has " + std::to_string(maps.size()) +
                " usable maps, so the built-in pool is used instead.");
            return;
        }
        pool = maps;
    };
    apply("competitive", false, mapPool_);
    apply("league", false, leagueMapPool_);
    apply("wingman", true, wingmanMapPool_);
    if (const auto found = values.find("saved_at"); found != values.end()) {
        mapPoolsSavedAt_ = std::strtoll(found->second.c_str(), nullptr, 10);
    }
    if (const auto found = values.find("saved_by"); found != values.end()) {
        mapPoolsSavedBy_ = found->second;
    }
    log("MM: map pools - 5v5 [" + join_pool(mapPool_) + "], League [" + join_pool(leagueMapPool_) +
        "], Wingman [" + join_pool(wingmanMapPool_) + "].");
}

// Saves the map pools.
void MatchmakingService::save_map_pools_locked() const
{
    if (stateDirectory_.empty()) {
        return;
    }
    // Same as the ban file: written beside the real one, then moved over it.
    const std::filesystem::path finalPath = stateDirectory_ / "csgo_project_map_pools.cfg";
    const std::filesystem::path tempPath = stateDirectory_ / "csgo_project_map_pools.cfg.new";
    const auto write_to = [this](const std::filesystem::path& target) {
        std::ofstream file(target, std::ios::trunc);
        if (!file.is_open()) {
            return false;
        }
        file << "# Saved by the admin launcher's Map Pool page. Change the pools there rather than here.\n"
             << "# These win over the wingman_maps= line in csgo_project_matchmaking.cfg.\n"
             << "competitive=" << join_pool(mapPool_) << '\n'
             << "league=" << join_pool(leagueMapPool_) << '\n'
             << "wingman=" << join_pool(wingmanMapPool_) << '\n'
             << "saved_at=" << mapPoolsSavedAt_ << '\n'
             << "saved_by=" << mapPoolsSavedBy_ << '\n';
        file.flush();
        return static_cast<bool>(file);
    };
    std::error_code moveError;
    if (write_to(tempPath)) {
        std::filesystem::rename(tempPath, finalPath, moveError);
        if (!moveError) {
            return;
        }
    }
    write_to(finalPath);
}

// The map pools as text.
std::string MatchmakingService::map_pools_reply_locked() const
{
    std::string full;
    std::string wingman;
    for (const PoolChoice& choice : kPoolChoices) {
        if (choice.full) {
            full += (full.empty() ? "" : ",") + std::string(choice.name);
        }
        if (choice.wingman) {
            wingman += (wingman.empty() ? "" : ",") + std::string(choice.name);
        }
    }
    std::ostringstream out;
    out << "ok=1\n"
        << "competitive=" << join_pool(mapPool_) << '\n'
        << "league=" << join_pool(leagueMapPool_) << '\n'
        << "wingman=" << join_pool(wingmanMapPool_) << '\n'
        << "choicesFull=" << full << '\n'
        << "choicesWingman=" << wingman << '\n'
        << "minMaps=" << kMinPoolMaps << '\n'
        << "maxMaps=" << kMaxPoolMaps << '\n'
        << "wingmanEnabled=" << (wingmanEnabled_ ? 1 : 0) << '\n'
        << "savedAt=" << mapPoolsSavedAt_ << '\n'
        << "savedBy=" << mapPoolsSavedBy_ << '\n';
    return out.str();
}

}  // namespace cs
