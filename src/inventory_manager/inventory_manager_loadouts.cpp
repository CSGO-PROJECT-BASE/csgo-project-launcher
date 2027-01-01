// ---------------------------------------------------------------------------
// The three loadouts a player can switch between.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

namespace cs {

// ---------------------------------------------------------------------------
// Three loadouts to switch between (30 Nov 2026) -- see loadout_sets.hpp.
// ---------------------------------------------------------------------------
bool InventoryManager::load_loadout_sets(LoadoutSetsState& stateOut, std::string& errorOut)
{
    stateOut = LoadoutSetsState{};
    errorOut.clear();
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (!ready() || status_.steamId64 == 0) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        std::vector<InventoryRepository::LoadoutSetRow> used;
        std::string equips;
        std::string defaults;
        if (!repository_->get_loadout_sets(status_.steamId64, stateOut.active, used, stateOut.pending, equips,
                                           defaults)) {
            errorOut = repository_->last_error();
            return false;
        }
        for (const auto& row : used) {
            if (row.used) {
                stateOut.used.emplace_back(row.number, row.itemCount);
            }
            if (valid_loadout_set(row.number)) {
                stateOut.names[static_cast<std::size_t>(row.number - 1)] = row.name;
            }
        }
        stateOut.pendingSnapshot.equips = decode_loadout_equips(equips);
        stateOut.pendingSnapshot.defaults = decode_loadout_defaults(defaults);
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("loadsets", own_request_header(), lines, errorOut)) {
        if (errorOut.find("Unknown action") != std::string::npos) {
            errorOut = "This community host has not been updated for the three loadouts yet.";
        }
        return false;
    }
    stateOut.active = std::atoi(line_value(lines, "active").c_str());
    if (!valid_loadout_set(stateOut.active)) {
        stateOut.active = 1;
    }
    // "used" is number:items pieces, e.g. "1:14,3:9".
    const std::string used = line_value(lines, "used");
    std::size_t at = 0;
    while (at < used.size()) {
        std::size_t end = used.find(',', at);
        if (end == std::string::npos) {
            end = used.size();
        }
        const std::string piece = used.substr(at, end - at);
        const std::size_t colon = piece.find(':');
        if (colon != std::string::npos) {
            const int number = std::atoi(piece.substr(0, colon).c_str());
            const int items = std::atoi(piece.substr(colon + 1).c_str());
            if (valid_loadout_set(number)) {
                stateOut.used.emplace_back(number, items < 0 ? 0 : items);
            }
        }
        at = end + 1;
    }
    for (int number = 1; number <= kLoadoutSetCount; ++number) {
        stateOut.names[static_cast<std::size_t>(number - 1)] =
            clean_loadout_set_name(decode_field(line_value(lines, "name" + std::to_string(number))));
    }
    stateOut.pending = line_value(lines, "pending") == "1";
    stateOut.pendingSnapshot.equips = decode_loadout_equips(decode_field(line_value(lines, "equips")));
    stateOut.pendingSnapshot.defaults = decode_loadout_defaults(decode_field(line_value(lines, "defaults")));
    return true;
}

// Changes to another of the three loadouts.
bool InventoryManager::switch_loadout_set(int to, const LoadoutSnapshot& current, LoadoutSwitchResult& resultOut,
                                          std::string& errorOut)
{
    resultOut = LoadoutSwitchResult{};
    errorOut.clear();
    if (!valid_loadout_set(to)) {
        errorOut = "There is no loadout with that number.";
        return false;
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (!ready() || status_.steamId64 == 0) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    const std::string currentEquips = encode_loadout_equips(current.equips);
    const std::string currentDefaults = encode_loadout_defaults(current.defaults);
    std::string equips;
    std::string defaults;
    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_->switch_loadout_set(status_.steamId64, to, currentEquips, currentDefaults, resultOut.active,
                                             resultOut.fresh, resultOut.apply, equips, defaults, errorOut)) {
            if (errorOut.empty()) {
                errorOut = repository_->last_error();
            }
            return false;
        }
    } else {
        std::ostringstream request;
        request << own_request_header() << "to=" << to << '\n'
                << "equips=" << encode_field(currentEquips) << '\n'
                << "defaults=" << encode_field(currentDefaults) << '\n';
        std::vector<std::string> lines;
        if (!remote_call("loadswitch", request.str(), lines, errorOut)) {
            if (errorOut.find("Unknown action") != std::string::npos) {
                errorOut = "This community host has not been updated for the three loadouts yet.";
            }
            return false;
        }
        resultOut.active = std::atoi(line_value(lines, "active").c_str());
        resultOut.fresh = line_value(lines, "fresh") == "1";
        resultOut.apply = line_value(lines, "apply") == "1";
        equips = decode_field(line_value(lines, "equips"));
        defaults = decode_field(line_value(lines, "defaults"));
    }
    if (!valid_loadout_set(resultOut.active)) {
        resultOut.active = to;
    }
    resultOut.snapshot.equips = decode_loadout_equips(equips);
    resultOut.snapshot.defaults = decode_loadout_defaults(defaults);
    return true;
}

// Gives a loadout another name.
bool InventoryManager::rename_loadout_set(int number, const std::string& name, std::string& cleanNameOut,
                                          std::string& errorOut)
{
    cleanNameOut.clear();
    errorOut.clear();
    if (!valid_loadout_set(number)) {
        errorOut = "There is no loadout with that number.";
        return false;
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (!ready() || status_.steamId64 == 0) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    const std::string clean = clean_loadout_set_name(name);
    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_->rename_loadout_set(status_.steamId64, number, clean, cleanNameOut, errorOut)) {
            if (errorOut.empty()) {
                errorOut = repository_->last_error();
            }
            return false;
        }
        return true;
    }
    std::ostringstream request;
    request << own_request_header() << "set=" << number << '\n' << "name=" << encode_field(clean) << '\n';
    std::vector<std::string> lines;
    if (!remote_call("loadname", request.str(), lines, errorOut)) {
        if (errorOut.find("Unknown action") != std::string::npos) {
            errorOut = "This community host has not been updated for loadout names yet.";
        }
        return false;
    }
    cleanNameOut = clean_loadout_set_name(decode_field(line_value(lines, "name")));
    return true;
}

bool InventoryManager::confirm_loadout_set(int number, std::string& errorOut)
{
    errorOut.clear();
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (!ready() || status_.steamId64 == 0) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_->confirm_loadout_set(status_.steamId64, number)) {
            errorOut = repository_->last_error();
            return false;
        }
        return true;
    }
    std::vector<std::string> lines;
    return remote_call("loadack", own_request_header() + "set=" + std::to_string(number) + "\n", lines, errorOut);
}

}  // namespace cs
