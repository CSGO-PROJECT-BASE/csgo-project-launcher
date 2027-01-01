// ---------------------------------------------------------------------------
// Important staff messages pop-up (27 Dec 2026). See message_important_rules.hpp.
//
// Host: keeps how many unread important messages each player has, from the
// Discord bot's unread counts, and adds important=N to the launcher's
// messages_unread answer (inventory_manager_messages.cpp calls in here).
// Launcher: messages_important asks the host the same quick lock-free way as
// the unread count.
//
// One small table, made here the first time it is needed:
//   player_message_important  steam_id, important, updated_at
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

#include "csgo_project/message_important_rules.hpp"

namespace cs {

namespace {

const char* const kImportantTable =
    "CREATE TABLE IF NOT EXISTS player_message_important ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " important INT NOT NULL DEFAULT 0,"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci";

}  // namespace

// Requires backendMutex_. Called after the unread counts of the same body were
// saved. Every player in the body is written, so a missing "important" (0)
// clears an older number once the message is read.
bool InventoryManager::save_important_locked(const std::string& body)
{
#ifndef CS_ADMIN_BUILD
    (void)body;
    return true;
#else
    static bool tableMade = false;
    if (!tableMade) {
        if (!database_.execute(kImportantTable)) {
            return false;
        }
        tableMade = true;
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    for (const auto& [steamId, important] : message_important::parse_important(body)) {
        if (!database_.execute("REPLACE INTO player_message_important (steam_id, important, updated_at) VALUES (?,?,?)",
                               {steamId, important, now})) {
            return false;
        }
    }
    return true;
#endif
}

// Requires backendMutex_. 0 when nothing was ever sent (or no table yet).
long long InventoryManager::important_count_locked(unsigned long long steamId64)
{
#ifndef CS_ADMIN_BUILD
    (void)steamId64;
    return 0;
#else
    std::vector<DbRow> rows;
    if (!database_.query("SELECT important FROM player_message_important WHERE steam_id=?", {steamId64}, rows) ||
        rows.empty()) {
        return 0;
    }
    const long long important = std::atoll(rows.front().columns[0].value_or("0").c_str());
    return important < 0 ? 0 : important;
#endif
}

// Launcher side. The same quick read as messages_unread; an older host sends
// no important line, which reads as 0.
bool InventoryManager::messages_important(int& importantOut, bool& openOut, std::string& errorOut)
{
    importantOut = 0;
    openOut = false;
    errorOut.clear();
    std::vector<std::string> lines;
    switch (remote_read("messages_unread", std::string(), lines, errorOut)) {
    case 1:
        break;
    case 0:
        return false;
    default:
        errorOut = "The launcher is not connected to the community server yet.";
        return false;
    }
    openOut = line_value(lines, "open") == "1";
    const int important = std::atoi(line_value(lines, "important").c_str());
    importantOut = !openOut || important < 0 ? 0 : (important > 99 ? 99 : important);
    return true;
}

}  // namespace cs
