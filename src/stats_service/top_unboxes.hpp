// ---------------------------------------------------------------------------
// The best unboxes of one day, for the Discord bot's "Best unboxes of the day"
// (19 Dec 2026).
//
// This was one statement over mint_events, with a join to the item of every
// case opened that day. The table has no index that starts with created_at, so
// it read every record there is, hit the 3.5 second limit each time, and the
// Discord post never had the list.
//
// created_at goes up with mint_id, so the day is one stretch of the primary
// key. That stretch is found in a few dozen single row reads, read in parts
// small enough to stay far from the limit, and only the items of the rarest
// unboxes are looked up. The answer is the same.
// ---------------------------------------------------------------------------
#pragma once

#include "csgo_project/database_manager.hpp"

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace cs {

struct TopUnbox {
    std::string player;
    std::string item;
    long long rarity = 0;
    bool statTrak = false;
    double floatValue = 0.0;
};

// False when the database did not answer; out is then empty. `query` is
// DatabaseManager::query.
inline bool top_unboxes_of_day(
    const std::function<bool(const std::string&, const std::vector<DbValue>&, std::vector<DbRow>&)>& query,
    long long from, long long to, std::size_t howMany, std::vector<TopUnbox>& out, long long idsAtATime = 50000)
{
    out.clear();
    // Two launchers opening cases at once can be written a moment out of
    // order, so a little is read on both sides. created_at still decides.
    constexpr long long kSpareSeconds = 600;
    const auto number = [](const DbRow& row, std::size_t column) {
        return column < row.columns.size() ? std::strtoll(row.columns[column].value_or("0").c_str(), nullptr, 10) : 0LL;
    };

    std::vector<DbRow> rows;
    if (!query("SELECT COALESCE(MAX(mint_id), 0) FROM mint_events", {}, rows) || rows.empty()) {
        return false;
    }
    const long long end = number(rows[0], 0) + 1;

    // The first record made at or after a time, looking from `low` up.
    const auto first_at = [&](long long at, long long low, long long& idOut) {
        long long high = end;
        while (low < high) {
            const long long middle = low + (high - low) / 2;
            rows.clear();
            if (!query("SELECT mint_id, created_at FROM mint_events WHERE mint_id >= ? ORDER BY mint_id LIMIT 1",
                       {middle}, rows)) {
                return false;
            }
            if (rows.empty() || number(rows[0], 1) >= at) {
                high = middle;
            } else {
                low = number(rows[0], 0) + 1;
            }
        }
        idOut = low;
        return true;
    };
    long long firstId = 0;
    long long lastId = 0;
    if (!first_at(from - kSpareSeconds, 1, firstId) || !first_at(to + kSpareSeconds, firstId, lastId)) {
        return false;
    }

    // Which rarities there are in each part, rarest first.
    std::map<long long, std::vector<long long>, std::greater<long long>> partsByRarity;
    for (long long part = firstId; part < lastId; part += idsAtATime) {
        rows.clear();
        if (!query("SELECT top_rarity, COUNT(*) FROM mint_events"
                   " WHERE mint_id >= ? AND mint_id < ? AND kind = 'unbox' AND odds_profile = 'base'"
                   " AND created_at >= ? AND created_at < ? GROUP BY top_rarity",
                   {part, std::min(part + idsAtATime, lastId), from, to}, rows)) {
            return false;
        }
        for (const DbRow& row : rows) {
            partsByRarity[number(row, 0)].push_back(part);
        }
    }

    for (const auto& [rarity, parts] : partsByRarity) {
        if (out.size() >= howMany) {
            break;
        }
        std::vector<TopUnbox> found;
        for (const long long part : parts) {
            rows.clear();
            if (!query("SELECT COALESCE(NULLIF(p.display_name, ''), p.persona_name, ''), d.display_name,"
                       " i.stattrak_count, i.float_value"
                       " FROM mint_events m"
                       " JOIN item_instances i ON i.client_uid = m.client_uid"
                       " JOIN item_definitions d ON d.definition_id = i.definition_id"
                       " LEFT JOIN players p ON p.steam_id = m.steam_id"
                       " WHERE m.mint_id >= ? AND m.mint_id < ? AND m.kind = 'unbox' AND m.odds_profile = 'base'"
                       " AND m.created_at >= ? AND m.created_at < ? AND m.top_rarity = ?"
                       " ORDER BY (i.stattrak_count >= 0) DESC, i.float_value ASC"
                       " LIMIT " + std::to_string(howMany),
                       {part, std::min(part + idsAtATime, lastId), from, to, rarity}, rows)) {
                out.clear();
                return false;
            }
            for (const DbRow& row : rows) {
                if (row.columns.size() < 4) {
                    continue;
                }
                TopUnbox unbox;
                unbox.player = row.columns[0].value_or("");
                unbox.item = row.columns[1].value_or("");
                unbox.rarity = rarity;
                unbox.statTrak = number(row, 2) >= 0;
                unbox.floatValue = std::strtod(row.columns[3].value_or("0").c_str(), nullptr);
                found.push_back(std::move(unbox));
            }
        }
        std::stable_sort(found.begin(), found.end(), [](const TopUnbox& a, const TopUnbox& b) {
            return a.statTrak != b.statTrak ? a.statTrak : a.floatValue < b.floatValue;
        });
        for (TopUnbox& unbox : found) {
            if (out.size() < howMany) {
                out.push_back(std::move(unbox));
            }
        }
    }
    return true;
}

}  // namespace cs
