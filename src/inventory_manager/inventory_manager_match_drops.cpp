// ---------------------------------------------------------------------------
// Match drops, given by the host (23 Dec 2026).
//
// A game server says who earned drops in a match that just ended. It names no
// items and signs in as nobody. For each player, in this order:
//
//   1. STORED. The items are rolled (match_drops.hpp), the daily limit is
//      counted, and both are written to match_drop_grants in one step. The
//      match reference and the player are its key, so a report that is sent
//      again finds the same items and rolls nothing new.
//   2. GIVEN. The items go into the inventory (or are paid for, when it is
//      full), and the row is marked given in the same step as the items.
//
// So a player gets a match's drops once, whatever happens in between: a report
// sent again, a restart of the host, a database that takes no more writes. If
// step 1 fails the game server is told to send it again, and it keeps the
// report for 7 days. If step 2 fails the row stays, and match_drops_upkeep
// tries again every two minutes until it works.
//
// The daily limit is counted in the website's own two tables (drop_claims and
// drop_daily_usage, the same database), the way its /game/claim does it, so
// !drops and the website go on showing the right number.
//
// Staff see what waits and what was refused in the admin launcher (Items, Match
// drops), so nothing can stay stuck without anybody noticing.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

#include "csgo_project/match_drops.hpp"
#include "csgo_project/missions.hpp"

namespace cs {

namespace {

constexpr long long kKeepGivenSeconds = 90LL * 86400;
constexpr std::size_t kTurnedAwayKept = 10;
enum State { kWaiting = 0, kGiven = 1, kBefore = 2 };  // kBefore: claimed by the old plugin, given nothing here

std::string send_again(const std::string& why)
{
    log_error("drops", "Match drops wait, the game server will send them again: " + why);
    return "{\"ok\":false,\"retry\":true,\"error\":\"The drops could not be stored yet. Send them again.\"}";
}

// "2026-12-23", the UK day `when` falls in.
std::string uk_date(long long when)
{
    const std::time_t noon = static_cast<std::time_t>(mission_period_start(MissionPeriod::Daily, when) + 12 * 3600);
    std::tm parts{};
#ifdef _WIN32
    gmtime_s(&parts, &noon);
#else
    gmtime_r(&noon, &parts);
#endif
    char text[16];
    std::strftime(text, sizeof(text), "%Y-%m-%d", &parts);
    return text;
}

// The same 32 letters every time for the same match, player and place.
std::string item_uid(const std::string& claimKey, unsigned long long steamId, std::size_t index)
{
    const std::string text = "matchdrop|" + claimKey + "|" + std::to_string(steamId) + "|" + std::to_string(index);
    unsigned long long h1 = 1469598103934665603ULL;
    unsigned long long h2 = 0x9E3779B97F4A7C15ULL;
    for (const unsigned char c : text) {
        h1 = (h1 ^ c) * 1099511628211ULL;
        h2 = (h2 ^ c) * 0x100000001B3ULL;
        h2 ^= h2 >> 29;
    }
    char buffer[33];
    std::snprintf(buffer, sizeof(buffer), "%016llx%016llx", h1, h2);
    return std::string(buffer, 32);
}

long long number(const DbRow& row, std::size_t index)
{
    return index < row.columns.size() && row.columns[index] ? std::strtoll(row.columns[index]->c_str(), nullptr, 10) : 0;
}

std::string text(const DbRow& row, std::size_t index)
{
    return index < row.columns.size() && row.columns[index] ? *row.columns[index] : std::string();
}

void append_drop_lines(std::ostringstream& out, const match_drops::Pools& pools,
                       const std::vector<match_drops::Drop>& drops)
{
    for (const match_drops::Drop& drop : drops) {
        char wear[24];
        std::snprintf(wear, sizeof(wear), "%.6f", static_cast<double>(drop.wear));
        out << "D\t" << drop.name << '\t' << drop.type << '\t' << drop.rarity << '\t' << wear << '\t'
            << pools.price_cents(drop) << '\n';
    }
}

}  // namespace

// Match drops. All under backendMutex_.
bool InventoryManager::match_drops_ready_locked()
{
    if (!host_mode() || !repository_) {
        return false;
    }
    if (!matchDropsTableReady_) {
        matchDropsTableReady_ =
            database_.execute("CREATE TABLE IF NOT EXISTS match_drop_grants ("
                              " grant_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
                              " claim_key VARCHAR(96) CHARACTER SET ascii COLLATE ascii_bin NOT NULL,"
                              " steam_id BIGINT UNSIGNED NOT NULL,"
                              " kind VARCHAR(12) NOT NULL,"
                              " result VARCHAR(4) NOT NULL,"
                              " role TINYINT NOT NULL DEFAULT 0,"
                              " requested INT NOT NULL DEFAULT 0,"
                              " allowed INT NOT NULL DEFAULT 0,"
                              " used_after INT NOT NULL DEFAULT 0,"
                              " day_limit INT NOT NULL DEFAULT 0,"
                              " items TEXT NOT NULL,"
                              " server VARCHAR(64) NOT NULL DEFAULT '',"
                              " staff_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
                              " state TINYINT NOT NULL DEFAULT 0,"
                              " tries INT NOT NULL DEFAULT 0,"
                              " next_try_at BIGINT NOT NULL DEFAULT 0,"
                              " created_at BIGINT NOT NULL,"
                              " given_at BIGINT NOT NULL DEFAULT 0,"
                              " PRIMARY KEY (grant_id),"
                              " UNIQUE KEY uq_match_drop_grants (claim_key, steam_id),"
                              " KEY ix_match_drop_grants_state (state, next_try_at),"
                              " KEY ix_match_drop_grants_created (created_at)"
                              ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci") &&
            // Reports from our own servers that named nobody or made no sense.
            database_.execute("CREATE TABLE IF NOT EXISTS match_drop_refused ("
                              " refused_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
                              " server VARCHAR(64) NOT NULL DEFAULT '',"
                              " reason VARCHAR(200) NOT NULL,"
                              " report TEXT NOT NULL,"
                              " created_at BIGINT NOT NULL,"
                              " PRIMARY KEY (refused_id),"
                              " KEY ix_match_drop_refused_created (created_at)"
                              ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci") &&
            // The website's own two (its scripts/membership-setup.js), for a
            // database where that has never been run.
            database_.execute("CREATE TABLE IF NOT EXISTS drop_daily_usage ("
                              " steam_id BIGINT UNSIGNED NOT NULL,"
                              " uk_date CHAR(10) NOT NULL,"
                              " drops_used INT NOT NULL DEFAULT 0,"
                              " updated_at BIGINT NOT NULL,"
                              " PRIMARY KEY (steam_id, uk_date)"
                              ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci") &&
            database_.execute("CREATE TABLE IF NOT EXISTS drop_claims ("
                              " id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
                              " claim_key VARCHAR(96) NOT NULL,"
                              " steam_id BIGINT UNSIGNED NOT NULL,"
                              " uk_date CHAR(10) NOT NULL,"
                              " role VARCHAR(20) NOT NULL DEFAULT 'player',"
                              " result VARCHAR(8) NOT NULL,"
                              " requested INT NOT NULL,"
                              " allowed INT NOT NULL,"
                              " skins INT NOT NULL DEFAULT 0,"
                              " server VARCHAR(64) NOT NULL DEFAULT '',"
                              " created_at BIGINT NOT NULL,"
                              " PRIMARY KEY (id),"
                              " UNIQUE KEY uq_drop_claims (claim_key, steam_id),"
                              " KEY ix_drop_claims_player (steam_id, uk_date)"
                              ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci");
        if (!matchDropsTableReady_) {
            log_error("drops", "The match drop tables could not be made: " + database_.last_error());
            return false;
        }
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    if (!dropPools_.ready() && now - dropPoolsTriedAt_ >= 30) {
        dropPoolsTriedAt_ = now;
        match_drops::Files files;
        std::string problem;
        if (match_drops::read_files(dropsFolder_, files, problem) &&
            dropPools_.load(files, problem)) {
            log_info("drops", "Match drops: " + dropPools_.summary() + ". " + dropPools_.lists_in_use());
        } else {
            log_error("drops", "No match drops can be rolled: " + problem + ". They wait on the game servers.");
        }
    }
    return dropPools_.ready();
}

// Rolls and stores one player's drops, or finds the ones stored before.
InventoryManager::StoredDrops InventoryManager::store_match_drops_locked(const match_drops::Report& report,
                                                                         const match_drops::Earner& player, int role,
                                                                         int dailyLimit, unsigned long long& grantIdOut)
{
    grantIdOut = 0;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT grant_id FROM match_drop_grants WHERE claim_key = ? AND steam_id = ?",
                         {report.claimKey, player.steamId}, rows)) {
        return StoredDrops::Failed;
    }
    if (!rows.empty()) {
        grantIdOut = static_cast<unsigned long long>(number(rows[0], 0));
        return StoredDrops::Known;
    }
    MemberPerks perks;
    if (!repository_->member_perks(perks)) {
        return StoredDrops::Failed;
    }
    if (!perks.extraDrops) {
        role = match_drops::kPlayer;  // member drops are switched off
    }
    const std::vector<match_drops::Drop> rolled =
        dropPools_.roll(report.kind, role, player.win, perks, match_drops::real_luck());
    const int requested = match_drops::counted_drops(rolled);
    const long long now = static_cast<long long>(std::time(nullptr));
    const bool staff = report.staffId != 0;

    // Counted for the day the match ended, so a report that arrives late does
    // not eat into another day.
    const std::string day = uk_date(report.at > now || report.at < now - 8 * 86400 ? now : report.at);
    if (!staff &&
        !database_.execute("INSERT IGNORE INTO drop_daily_usage (steam_id, uk_date, drops_used, updated_at)"
                           " VALUES (?, ?, 0, ?)",
                           {player.steamId, day, now})) {
        return StoredDrops::Failed;
    }
    if (!database_.begin_transaction()) {
        return StoredDrops::Failed;
    }
    const auto failed = [this] {
        database_.rollback();
        return StoredDrops::Failed;
    };
    int allowed = requested;
    long long used = 0;
    bool before = false;
    if (!staff) {
        // The website's /game/claim locks this same row first, so the two can
        // never both spend what is left of a player's day.
        if (!database_.query("SELECT drops_used FROM drop_daily_usage WHERE steam_id = ? AND uk_date = ? FOR UPDATE",
                             {player.steamId, day}, rows)) {
            return failed();
        }
        used = rows.empty() ? 0 : number(rows[0], 0);
        if (!database_.query("SELECT allowed FROM drop_claims WHERE claim_key = ? AND steam_id = ?",
                             {report.claimKey, player.steamId}, rows)) {
            return failed();
        }
        before = !rows.empty();
        if (!before) {
            allowed = static_cast<int>(
                std::max(0LL, std::min<long long>(requested, static_cast<long long>(dailyLimit) - used)));
            used += allowed;
            if (!database_.execute("UPDATE drop_daily_usage SET drops_used = drops_used + ?, updated_at = ?"
                                   " WHERE steam_id = ? AND uk_date = ?",
                                   {static_cast<long long>(allowed), now, player.steamId, day}) ||
                !database_.execute("INSERT INTO drop_claims (claim_key, steam_id, uk_date, role, result, requested,"
                                   " allowed, skins, server, created_at) VALUES (?,?,?,?,?,?,?,?,?,?)",
                                   {report.claimKey, player.steamId, day, std::string(match_drops::role_name(role)),
                                    std::string(player.win ? "win" : "loss"), static_cast<long long>(requested),
                                    static_cast<long long>(allowed),
                                    static_cast<long long>(static_cast<int>(rolled.size()) - requested), report.server,
                                    now})) {
                return failed();
            }
        } else {
            // An older plugin claimed this match and sent the items itself.
            allowed = 0;
            log_warn("drops", "The drops of " + std::to_string(player.steamId) + " for " + report.claimKey +
                                  " were claimed by the older server plugin, so nothing more was given. Check that they "
                                  "arrived.");
        }
    }
    const std::string items =
        before ? std::string() : match_drops::drops_to_text(match_drops::trim_to_allowed(rolled, allowed));
    if (!database_.execute("INSERT INTO match_drop_grants (claim_key, steam_id, kind, result, role, requested, allowed,"
                           " used_after, day_limit, items, server, staff_id, state, created_at)"
                           " VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                           {report.claimKey, player.steamId,
                            std::string(report.kind == match_drops::Kind::GhostHunt ? "ghosthunt" : "match"),
                            std::string(player.win ? "win" : "loss"), static_cast<long long>(role),
                            static_cast<long long>(requested), static_cast<long long>(allowed), used,
                            static_cast<long long>(staff ? 0 : dailyLimit), items, report.server, report.staffId,
                            static_cast<long long>(before ? kBefore : kWaiting), now})) {
        return failed();
    }
    grantIdOut = database_.last_insert_id();
    return database_.commit() ? StoredDrops::New : StoredDrops::Failed;
}

// Gives one stored player's drops. True when they have them.
bool InventoryManager::give_match_drops_locked(unsigned long long grantId)
{
    std::vector<DbRow> rows;
    if (!database_.query("SELECT claim_key, steam_id, items, state, tries, created_at FROM match_drop_grants"
                         " WHERE grant_id = ?",
                         {grantId}, rows) ||
        rows.empty()) {
        return false;
    }
    if (number(rows[0], 3) != kWaiting) {
        return true;
    }
    const std::string claimKey = text(rows[0], 0);
    const unsigned long long steamId = std::strtoull(text(rows[0], 1).c_str(), nullptr, 10);
    const long long tries = number(rows[0], 4);
    const long long now = static_cast<long long>(std::time(nullptr));

    std::vector<InventoryItem> items;
    for (const match_drops::Drop& drop : match_drops::drops_from_text(text(rows[0], 2))) {
        InventoryItem item;
        item.itemName = drop.name;
        item.collectionName = drop.collection;
        item.itemType = static_cast<InventoryItemType>(drop.type);
        item.rarity = static_cast<RarityTier>(drop.rarity);
        item.floatValue = drop.wear;
        item.acquiredAt = static_cast<std::time_t>(now);
        item.origin = 1;  // a drop
        item.clientUid = item_uid(claimKey, steamId, items.size());
        items.push_back(std::move(item));
    }
    bool marked = false;
    const auto mark_given = [this, grantId, now, &marked] {
        return marked = database_.execute("UPDATE match_drop_grants SET state = 1, given_at = ? WHERE grant_id = ? AND state = 0",
                                 {now, grantId});
    };
    int version = 0;
    long long paidCents = 0;
    // A player who has never opened the launcher gets a row to keep them in.
    // The second mark is for when nothing was put in: no items at all, or all
    // of them paid for (that payment has its own once-only key).
    const bool given = items.empty()
                           ? mark_given()
                           : repository_->upsert_player(steamId, std::string(), version) &&
                                 spawn_or_pay_once_locked(steamId, items, version, &paidCents, mark_given) &&
                                 (marked || mark_given());
    if (!given) {
        const std::string why = database_.last_error();
        const long long wait = std::min(3600LL, 120LL << std::min(tries, 5LL));
        database_.execute("UPDATE match_drop_grants SET tries = tries + 1, next_try_at = ? WHERE grant_id = ? AND state = 0",
                          {now + wait, grantId});
        if (tries < 3 || tries % 12 == 0) {
            log_error("drops", "The drops of " + std::to_string(steamId) + " for " + claimKey +
                                   " are stored but could not be given yet (try " + std::to_string(tries + 1) +
                                   "): " + why);
        }
        return false;
    }
    if (!items.empty() && eventBroadcaster_) {
        eventBroadcaster_("inv.update", "{\"steamId\":\"" + std::to_string(steamId) + "\"}");
    }
    log_info("drops", "Gave " + std::to_string(items.size()) + " drop(s) to " + std::to_string(steamId) + " for " +
                          claimKey + (tries > 0 ? " after " + std::to_string(tries) + " failed tries." : ".") +
                          (paidCents > 0 ? " Some did not fit in the inventory and were paid for." : ""));
    return true;
}

// Match drops (23 Dec 2026, inventory_manager_match_drops.cpp).
std::string InventoryManager::match_drops_request(const std::string& action, const std::string& body,
                                                  const std::function<std::string(unsigned long long)>& websiteRole,
                                                  const std::function<int()>& dailyLimit)
{
    if (action != "match" && action != "staff" && action != "check") {
        return std::string();
    }
    match_drops::Report report;
    std::string error;
    if (!match_drops::parse_report(body, action == "staff", report, error)) {
        log_error("drops", "A drops report from a game server could not be used: " + error + ".");
        std::string kept = body.substr(0, 4000);
        for (char& c : kept) {
            if (c != '\n' && c != '\t' && (c < ' ' || c > '~')) c = '?';
        }
        std::lock_guard<std::mutex> lock(backendMutex_);
        if (action != "check" && (match_drops_ready_locked() || matchDropsTableReady_)) {
            database_.execute("INSERT INTO match_drop_refused (server, reason, report, created_at) VALUES (?,?,?,?)",
                              {report.server, error.substr(0, 200), kept, static_cast<long long>(std::time(nullptr))});
        }
        return error_response("The host could not use this drops report: " + error + ".");
    }

    // Asked before anything is locked: the website can take seconds to answer.
    // The higher of its answer and what the game server knows, as always (the
    // server also has its hand-made lists). When the website does not answer,
    // it is not asked again for this report.
    std::vector<int> roles;
    bool websiteAnswers = true;
    for (const match_drops::Earner& player : report.players) {
        const std::string role = websiteAnswers && websiteRole ? websiteRole(player.steamId) : std::string();
        websiteAnswers = !role.empty();
        roles.push_back(std::max(player.role, match_drops::role_from_name(role)));
    }
    int limit = dailyLimit ? dailyLimit() : -1;
    if (limit < 0) {
        limit = std::atoi(kDropsDailyLimit);
    }

    if (action == "check") {
        std::lock_guard<std::mutex> lock(backendMutex_);
        if (!match_drops_ready_locked()) {
            return error_response("The host cannot give drops right now. Its log says why.");
        }
        std::vector<DbRow> rows;
        MemberPerks perks;
        if (!repository_->member_perks(perks) ||
            !database_.query("SELECT COUNT(*), COALESCE(MIN(created_at), 0) FROM match_drop_grants WHERE state = 0", {},
                             rows) ||
            rows.empty()) {
            return error_response("The host's database did not answer.");
        }
        std::ostringstream out;
        out << "ok=1\npools=" << dropPools_.summary() << "\nwaiting=" << number(rows[0], 0)
            << "\noldest=" << number(rows[0], 1) << "\nlimit=" << limit << "\nlists=" << dropPools_.lists_in_use()
            << "\n";
        append_drop_lines(out, dropPools_,
                          dropPools_.roll(report.kind, roles[0], report.players[0].win, perks, match_drops::real_luck()));
        if (report.kind == match_drops::Kind::GhostHunt) {
            for (const auto& chance : dropPools_.ghost_hunt_chances()) {
                out << "C\t" << chance.first << '\t' << static_cast<long long>(1.0 / chance.second + 0.5) << '\n';
            }
        }
        return out.str();
    }

    if (action == "staff") {
        // The game server says who typed the command; whether they may give
        // items is decided here, by the same list and the same Steam sign-in
        // as in the admin launcher.
        std::lock_guard<std::mutex> lock(backendMutex_);
        if (!match_drops_ready_locked()) {
            return send_again("the host is not ready to give drops");
        }
        AdminPermissions perms;
        bool isAdmin = false;
        bool needsProof = false;
        if (!repository_->get_admin_permissions(report.staffId, perms, isAdmin, &needsProof)) {
            return send_again(database_.last_error());
        }
        if (needsProof) {
            return error_response("Your admin rights need a Steam sign-in first. Open the newest admin launcher and "
                                  "press Sign in through Steam.");
        }
        if (!isAdmin || !perms.spawnItems) {
            log_warn("drops", std::to_string(report.staffId) + " tried to give drops from a game server without the "
                                                               "right to give items.");
            return error_response("You do not have the right to give items.");
        }
    }

    // Stored first, all of them, so that nothing is lost whatever comes next.
    std::vector<unsigned long long> grants;
    for (std::size_t index = 0; index < report.players.size(); ++index) {
        std::lock_guard<std::mutex> lock(backendMutex_);
        if (!match_drops_ready_locked()) {
            return send_again("the host is not ready to give drops");
        }
        const match_drops::Earner& player = report.players[index];
        unsigned long long grantId = 0;
        const StoredDrops stored = store_match_drops_locked(report, player, roles[index], limit, grantId);
        if (stored == StoredDrops::Failed) {
            return send_again(std::to_string(player.steamId) + " for " + report.claimKey + ": " + database_.last_error());
        }
        if (stored == StoredDrops::New && action == "staff") {
            repository_->audit_admin_action(report.staffId, "give_match_drops", player.steamId,
                                            std::string(player.win ? "win" : "loss") +
                                                (report.kind == match_drops::Kind::GhostHunt ? " Ghost Hunt" : "") +
                                                " drops from a game server (" + report.server + "), " + report.claimKey);
        }
        grants.push_back(grantId);
    }

    std::ostringstream out;
    out << "ok=1\n";
    for (const unsigned long long grantId : grants) {
        std::lock_guard<std::mutex> lock(backendMutex_);
        if (!host_mode() || !repository_) {
            return send_again("the database connection was lost");
        }
        give_match_drops_locked(grantId);  // when it fails, the row waits for match_drops_upkeep
        std::vector<DbRow> rows;
        if (!database_.query("SELECT steam_id, result, role, state, allowed, requested, used_after, day_limit,"
                             " items FROM match_drop_grants WHERE grant_id = ?",
                             {grantId}, rows) ||
            rows.empty()) {
            return send_again(database_.last_error());
        }
        const DbRow& row = rows[0];
        const long long state = number(row, 3);
        out << "P\t" << text(row, 0) << '\t' << text(row, 1) << '\t' << number(row, 2) << '\t'
            << (state == kGiven ? "given" : state == kBefore ? "before" : "waiting") << '\t' << number(row, 4) << '\t'
            << number(row, 5) << '\t' << number(row, 6) << '\t' << number(row, 7) << '\n';
        append_drop_lines(out, dropPools_, match_drops::drops_from_text(text(row, 8)));
    }
    return out.str();
}

// Gives the drops that could not be given at the time. Every two minutes.
void InventoryManager::match_drops_upkeep()
{
    const long long now = static_cast<long long>(std::time(nullptr));
    std::vector<DbRow> rows;
    {
        std::lock_guard<std::mutex> lock(backendMutex_);
        if (!match_drops_ready_locked()) {
            return;
        }
        if (!database_.query("SELECT grant_id FROM match_drop_grants WHERE state = 0 AND next_try_at <= ?"
                             " ORDER BY grant_id LIMIT 50",
                             {now}, rows)) {
            return;
        }
        // A repeat of a report this old is still caught by its drop_claims row.
        database_.execute("DELETE FROM match_drop_grants WHERE created_at < ? AND state <> 0 LIMIT 500",
                          {now - kKeepGivenSeconds});
        database_.execute("DELETE FROM match_drop_refused WHERE created_at < ? LIMIT 500", {now - kKeepGivenSeconds});
    }
    for (const DbRow& row : rows) {
        std::lock_guard<std::mutex> lock(backendMutex_);
        if (!host_mode() || !repository_) {
            return;
        }
        give_match_drops_locked(static_cast<unsigned long long>(number(row, 0)));
    }
}

// A drops report from an address that is not one of our game servers.
void InventoryManager::note_drops_turned_away(const std::string& address)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    const long long now = static_cast<long long>(std::time(nullptr));
    for (TurnedAway& known : dropsTurnedAway_) {
        if (known.address == address) {
            ++known.count;
            known.lastAt = now;
            return;
        }
    }
    if (dropsTurnedAway_.size() >= kTurnedAwayKept) {
        // The one with the fewest tries makes room, then the oldest: a real
        // server that is missing from the settings keeps sending.
        dropsTurnedAway_.erase(std::min_element(
            dropsTurnedAway_.begin(), dropsTurnedAway_.end(),
            [](const TurnedAway& a, const TurnedAway& b) {
                return a.count != b.count ? a.count < b.count : a.lastAt < b.lastAt;
            }));
    }
    dropsTurnedAway_.push_back(TurnedAway{address, 1, now});
}

#ifdef CS_ADMIN_BUILD

// Staff: what waits in match drops.
bool InventoryManager::match_drops_state_locked(const AdminPermissions& perms, std::string& jsonOut, std::string& errorOut)
{
    if (!perms.spawnItems) {
        errorOut = "Admin access denied.";
        return false;
    }
    const bool ready = match_drops_ready_locked();
    std::vector<DbRow> count;
    std::vector<DbRow> waiting;
    std::vector<DbRow> refused;
    const long long now = static_cast<long long>(std::time(nullptr));
    // What waits, and what the older plugin claimed for itself: it may or may
    // not have arrived, so staff can look.
    if (!matchDropsTableReady_ ||
        !database_.query("SELECT COUNT(*) FROM match_drop_grants WHERE state = 0", {}, count) || count.empty() ||
        !database_.query("SELECT g.steam_id, COALESCE(NULLIF(p.display_name, ''), p.persona_name, ''), g.claim_key,"
                         " g.server, g.created_at, g.tries, g.next_try_at, g.state, g.items"
                         " FROM match_drop_grants g LEFT JOIN players p ON p.steam_id = g.steam_id"
                         " WHERE g.state = 0 OR (g.state = 2 AND g.created_at > ?)"
                         " ORDER BY g.state, g.grant_id LIMIT 100",
                         {now - 30LL * 86400}, waiting) ||
        !database_.query("SELECT server, reason, report, created_at FROM match_drop_refused"
                         " ORDER BY refused_id DESC LIMIT 50",
                         {}, refused)) {
        errorOut = "The host's database did not answer.";
        return false;
    }
    json::Value out = json::Value::object();
    out.set("ready", ready);
    out.set("lists", ready ? dropPools_.lists_in_use() : std::string());
    out.set("waitingCount", number(count[0], 0));
    json::Value waitingOut = json::Value::array();
    for (const DbRow& row : waiting) {
        json::Value one = json::Value::object();
        one.set("steamId", text(row, 0));
        one.set("name", text(row, 1));
        one.set("claim", text(row, 2));
        one.set("server", text(row, 3));
        one.set("at", number(row, 4));
        one.set("tries", number(row, 5));
        one.set("nextTryAt", number(row, 6));
        one.set("claimedBefore", number(row, 7) == kBefore);
        json::Value items = json::Value::array();
        for (const match_drops::Drop& drop : match_drops::drops_from_text(text(row, 8))) {
            items.push_back(drop.name);
        }
        one.set("items", std::move(items));
        waitingOut.push_back(std::move(one));
    }
    out.set("waiting", std::move(waitingOut));
    json::Value refusedOut = json::Value::array();
    for (const DbRow& row : refused) {
        json::Value one = json::Value::object();
        one.set("server", text(row, 0));
        one.set("reason", text(row, 1));
        one.set("report", text(row, 2));
        one.set("at", number(row, 3));
        refusedOut.push_back(std::move(one));
    }
    out.set("refused", std::move(refusedOut));
    json::Value turnedAway = json::Value::array();
    for (const TurnedAway& known : dropsTurnedAway_) {
        json::Value one = json::Value::object();
        one.set("address", known.address);
        one.set("count", known.count);
        one.set("lastAt", known.lastAt);
        turnedAway.push_back(std::move(one));
    }
    out.set("turnedAway", std::move(turnedAway));
    jsonOut = out.serialize();
    return true;
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::admin_match_drops(std::string& jsonOut, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    jsonOut.clear();
    errorOut.clear();
    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_ || !repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) || !isAdmin) {
            errorOut = "Admin access denied.";
            return false;
        }
        return match_drops_state_locked(perms, jsonOut, errorOut);
    }
    std::vector<std::string> lines;
    if (!remote_call("amatchdrops", own_request_header(), lines, errorOut)) {
        return false;
    }
    jsonOut = line_value(lines, "json");
    if (jsonOut.empty()) {
        errorOut = "The host sent nothing back.";
        return false;
    }
    return true;
}

#endif  // CS_ADMIN_BUILD

}  // namespace cs
