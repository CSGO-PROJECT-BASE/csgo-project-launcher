// ---------------------------------------------------------------------------
// MATCH BONUSES ON THE HOST (4 Nov 2026).
//
// The owner's ask: players want cases and skins more easily, but they should
// still have to play for them. So, on top of the normal end of match drops
// the game servers give, the host gives these when a map result arrives:
//
//   FIRST WIN OF THE DAY  the first map a player wins each UK day: one case
//                         from the medium price band and one skin from a
//                         better tier (purple, pink or red).
//   PLAY STREAK           a finished map on 7 UK days in a row: a big case
//                         bundle on day 7 (expensive and medium cases), then
//                         the count starts again. Missing a day starts it
//                         again too.
//   PARTY BONUS           a player who queued with at least one friend who is
//                         in the same match: one extra case (medium band),
//                         every map.
//   WELCOME BACK          a player whose last finished map was 7 or more days
//                         ago: 500 pounds of wallet money on their first map
//                         back.
//
// None of these count towards the game servers' daily drop limit: that limit
// is the servers' own, kept by the website, and these never go through it.
//
// THE GUARD: match_bonuses has one row per (player, kind, ref). A row is
// claimed (INSERT IGNORE) before anything is given, so a result the game
// server sends twice gives each bonus once. If the giving fails, the claim
// is taken back, so the next qualifying map tries again.
//
// The cases come from the season rewards' price bands (the same pool the
// friend-code and Case Watch rewards use). The skins come from the item
// catalog: guns only, no knives or gloves, from any collection.
//
// The Play page reads where each player stands with "bonus_status" (see
// bonus_status_locked below), through InventoryManager::progression_request.
// ---------------------------------------------------------------------------

#include "csgo_project/inventory_manager.hpp"

#include "csgo_project/inventory_grants.hpp"
#include "csgo_project/inventory_pricing.hpp"
#include "csgo_project/launcher_log.hpp"
#include "csgo_project/missions.hpp"

#include "item_catalog.hpp"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <random>
#include <sstream>

namespace cs {

namespace {

// The numbers, in one place.
constexpr int kStreakDays = 7;
constexpr int kStreakExpensiveCases = 2;
constexpr int kStreakMediumCases = 3;
constexpr long long kWelcomeBackAwaySeconds = 7LL * 86400;
// 500 pounds, in the wallet's unit (US cents) at the launcher's pound rate
// (0.80): 50,000 pence / 0.80 = 62,500 cents.
constexpr long long kWelcomeBackCents = 62500;
// 18 Nov 2026: the "come and play" bonus. A player who presses Join on the
// launcher's pop-up (after 30 minutes in the launcher without playing), gets
// into a match from that search and finishes it gets 2 medium cases, at most
// once a UK day, so it brings people into the queue without becoming a case
// farm.
constexpr int kComeAndPlayCases = 2;
constexpr int kComeAndPlayPerDay = 1;
// The first win's skin: purple most of the time, pink sometimes, red rarely.
constexpr int kBetterSkinRestricted = 80;
constexpr int kBetterSkinClassified = 17;
constexpr int kBetterSkinCovert = 3;
// What the bonuses' items are filed as: a match drop (origin 1), because that
// is what they are -- they arrive at the end of a match -- and so they show
// on the Home page's big drops and the Discord top drops like any other.
constexpr int kBonusItemOrigin = 1;

long long now_s()
{
    return static_cast<long long>(std::time(nullptr));
}

long long cell_ll(const DbRow& row, std::size_t index)
{
    return index < row.columns.size() && row.columns[index] ? std::strtoll(row.columns[index]->c_str(), nullptr, 10)
                                                            : 0;
}

std::string cell_str(const DbRow& row, std::size_t index)
{
    return index < row.columns.size() && row.columns[index] ? *row.columns[index] : std::string();
}

std::string flat(std::string value)
{
    for (char& c : value) {
        if (c == '\t' || c == '\n' || c == '\r') {
            c = ' ';
        }
    }
    return value.empty() ? std::string("<empty>") : value;
}

long long uk_day_start(long long now)
{
    return mission_period_start(MissionPeriod::Daily, now);
}

// The start of the UK day before the one that starts at `dayStart` (a day
// can be 23 or 25 hours long around the clock change, so it is asked, not
// worked out as minus 86400).
long long uk_previous_day_start(long long dayStart)
{
    return uk_day_start(dayStart - 1);
}

// Guns with a finish, by rarity, from the item catalog. Built once.
struct BetterSkins {
    std::vector<std::string> restricted;
    std::vector<std::string> classified;
    std::vector<std::string> covert;
};

const BetterSkins& better_skins()
{
    static const BetterSkins skins = [] {
        BetterSkins out;
        for (const ItemCatalogEntry& entry : ITEM_CATALOG) {
            // Guns only: def index 1 to 64 (knives are 500 and up, gloves
            // 5000 and up), with a paint kit, outside the containers list.
            if (entry.itemType != InventoryItemType::Skin || entry.paintKitId <= 0 || entry.defIndex < 1 ||
                entry.defIndex > 64 || entry.collection == "Cases" || entry.name.empty() ||
                entry.name.find(" | ") == std::string_view::npos) {
                continue;
            }
            switch (entry.rarity) {
                case RarityTier::Restricted:
                    out.restricted.emplace_back(entry.name);
                    break;
                case RarityTier::Classified:
                    out.classified.emplace_back(entry.name);
                    break;
                case RarityTier::Covert:
                    out.covert.emplace_back(entry.name);
                    break;
                default:
                    break;
            }
        }
        return out;
    }();
    return skins;
}

}  // namespace

// ---------------------------------------------------------------------------
// Setup
// ---------------------------------------------------------------------------

// True when the bonuses can be given.
bool InventoryManager::bonuses_ready_locked()
{
    if (bonusSchemaReady_) {
        return true;
    }
    // host_mode(), not ready(): ready() needs a Steam identity, and the
    // community host has none since 8 Nov 2026 (21 Nov 2026 fix).
    if (!host_mode()) {
        return false;
    }
    const bool made =
        database_.execute("CREATE TABLE IF NOT EXISTS match_bonuses ("
                          " steam_id BIGINT UNSIGNED NOT NULL,"
                          " kind VARCHAR(16) NOT NULL,"
                          " ref VARCHAR(190) NOT NULL,"
                          " detail VARCHAR(255) NOT NULL DEFAULT '',"
                          " created_at BIGINT NOT NULL DEFAULT 0,"
                          " PRIMARY KEY (steam_id, kind, ref),"
                          " KEY ix_match_bonuses_time (steam_id, created_at)"
                          ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci") &&
        database_.execute("CREATE TABLE IF NOT EXISTS player_streaks ("
                          " steam_id BIGINT UNSIGNED NOT NULL,"
                          " last_day BIGINT NOT NULL DEFAULT 0,"
                          " days INT NOT NULL DEFAULT 0,"
                          " updated_at BIGINT NOT NULL DEFAULT 0,"
                          " PRIMARY KEY (steam_id)"
                          ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci");
    if (!made) {
        log_error("bonus", "Match bonus tables could not be made: " + database_.last_error());
        return false;
    }
    bonusSchemaReady_ = true;
    return true;
}

// ---------------------------------------------------------------------------
// Giving
// ---------------------------------------------------------------------------

std::string InventoryManager::give_bonus_case_locked(unsigned long long steamId64, const std::string& band,
                                                     long long* dbItemIdOut)
{
    if (dbItemIdOut) {
        *dbItemIdOut = 0;
    }
    const long long now = now_s();
    if (bonusCasesAt_ == 0 || now - bonusCasesAt_ > 3600) {
        if (!sheetPriceLookup_) {
            return std::string();  // early start-up
        }
        std::vector<SeasonRewardBand> bands;
        if (!repository_->get_season_reward_bands(bands) || bands.empty()) {
            log_error("bonus", "Match bonus cases are waiting: no season reward price bands are set.");
            return std::string();
        }
        const SeasonRewardPool pool = build_reward_pool(bands);
        bonusCases_ = pool.byBand;
        bonusCasesAt_ = now;
    }
    const auto found = bonusCases_.find(band);
    if (found == bonusCases_.end() || found->second.empty()) {
        log_error("bonus", "Match bonus case skipped: the " + band + " case band is empty.");
        return std::string();
    }
    std::mt19937 rng(std::random_device{}());
    std::uniform_int_distribution<std::size_t> pick(0, found->second.size() - 1);
    const std::string caseName = found->second[pick(rng)];
    GrantSpec spec;
    spec.catalogName = caseName;
    spec.quantity = 1;
    std::vector<InventoryItem> items;
    std::string error;
    int version = 0;
    bool ok = build_grant_items(spec, items, error) && !items.empty();
    if (ok) {
        for (InventoryItem& item : items) {
            item.origin = kBonusItemOrigin;
        }
        ok = repository_->upsert_player(steamId64, std::string(), version) &&
             spawn_or_pay_locked(steamId64, items, version);
        if (!ok) {
            bonusNotStored_ = true;
            error = repository_->last_error();
        }
    }
    if (!ok) {
        log_error("bonus", "The bonus case \"" + caseName + "\" for " + std::to_string(steamId64) +
                               " could not be created: " + error);
        return std::string();
    }
    if (dbItemIdOut) {
        *dbItemIdOut = items.front().dbItemId;
    }
    return caseName;
}

// Gives the bonus skin of a full week.
std::string InventoryManager::give_bonus_skin_locked(unsigned long long steamId64)
{
    const BetterSkins& skins = better_skins();
    std::mt19937 rng(std::random_device{}());
    std::uniform_int_distribution<int> roll(1, kBetterSkinRestricted + kBetterSkinClassified + kBetterSkinCovert);
    const int r = roll(rng);
    const std::vector<std::string>* tier = r <= kBetterSkinCovert ? &skins.covert
                                          : r <= kBetterSkinCovert + kBetterSkinClassified ? &skins.classified
                                                                                           : &skins.restricted;
    // An empty tier (it should never be) falls back to the next one down.
    if (tier->empty()) tier = &skins.classified;
    if (tier->empty()) tier = &skins.restricted;
    if (tier->empty()) {
        log_error("bonus", "First win skin skipped: the item catalog has no guns to pick from.");
        return std::string();
    }
    std::uniform_int_distribution<std::size_t> pick(0, tier->size() - 1);
    const std::string skinName = (*tier)[pick(rng)];
    GrantSpec spec;
    spec.catalogName = skinName;
    spec.quantity = 1;
    std::vector<InventoryItem> items;
    std::string error;
    int version = 0;
    bool ok = build_grant_items(spec, items, error) && !items.empty();
    if (ok) {
        for (InventoryItem& item : items) {
            item.origin = kBonusItemOrigin;
        }
        ok = repository_->upsert_player(steamId64, std::string(), version) &&
             spawn_or_pay_locked(steamId64, items, version);
        if (!ok) {
            bonusNotStored_ = true;
            error = repository_->last_error();
        }
    }
    if (!ok) {
        log_error("bonus", "The first win skin \"" + skinName + "\" for " + std::to_string(steamId64) +
                               " could not be created: " + error);
        return std::string();
    }
    return skinName;
}

// Host only: every bonus each player of one finished map has earned, each given
// once (the match_bonuses table is the guard). `matchId` is the lobby id,
// `matchKey` the lobby plus the map number.
bool InventoryManager::grant_match_bonuses(const std::string& matchId, const std::string& matchKey, long long when,
                                           const std::vector<MatchBonusLine>& players)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (matchId.empty() || matchKey.empty()) {
        return true;
    }
    if (!bonuses_ready_locked()) {
        return false;
    }
    bonusNotStored_ = false;
    const long long now = now_s();
    if (when <= 0 || when > now + 3600) {
        when = now;
    }
    const long long today = uk_day_start(when);
    const long long yesterday = uk_previous_day_start(today);

    // Claims one bonus; true when this call is the one that got it.
    const auto claim = [this, now](unsigned long long steamId, const char* kind, const std::string& ref) {
        if (!database_.execute("INSERT IGNORE INTO match_bonuses (steam_id, kind, ref, created_at) VALUES (?,?,?,?)",
                               {steamId, std::string(kind), ref.substr(0, 190), now})) {
            log_error("bonus", std::string("Could not claim the ") + kind + " bonus for " + std::to_string(steamId) +
                                   ": " + database_.last_error());
            bonusNotStored_ = true;
            return false;
        }
        return database_.affected_rows() > 0;
    };
    const auto release = [this](unsigned long long steamId, const char* kind, const std::string& ref) {
        database_.execute("DELETE FROM match_bonuses WHERE steam_id = ? AND kind = ? AND ref = ?",
                          {steamId, std::string(kind), ref.substr(0, 190)});
    };
    const auto note = [this](unsigned long long steamId, const char* kind, const std::string& ref,
                             const std::string& detail) {
        database_.execute("UPDATE match_bonuses SET detail = ? WHERE steam_id = ? AND kind = ? AND ref = ?",
                          {detail.substr(0, 255), steamId, std::string(kind), ref.substr(0, 190)});
    };

    for (const MatchBonusLine& player : players) {
        // A player who left before the end gets no bonus, like no XP.
        if (player.steamId == 0 || player.disconnected) {
            continue;
        }
        const unsigned long long id = player.steamId;
        bool changed = false;

        // ---- welcome back: the last finished map was a week or more ago ----
        {
            std::vector<DbRow> rows;
            long long previous = 0;
            if (database_.query("SELECT MAX(timestamp) FROM elo_history WHERE steam_id = ?"
                                " AND LEFT(match_id, ?) <> ?",
                                {id, static_cast<long long>(matchId.size()), matchId}, rows) &&
                !rows.empty()) {
                previous = cell_ll(rows.front(), 0);
            }
            if (previous > 0 && when - previous >= kWelcomeBackAwaySeconds && claim(id, "welcome_back", matchId)) {
                long long balanceAfter = 0;
                bool already = false;
                std::string error;
                if (repository_->credit_wallet_cents(id, kWelcomeBackCents, "welcome_back",
                                                     "welcome_back:" + std::to_string(id) + ":" + matchId, 0,
                                                     "Welcome back reward", balanceAfter, already, error)) {
                    note(id, "welcome_back", matchId, "500 pounds");
                    log_info("bonus", std::to_string(id) + " got the welcome back reward.");
                    changed = true;
                } else {
                    release(id, "welcome_back", matchId);
                    bonusNotStored_ = true;
                    log_error("bonus", "Welcome back reward for " + std::to_string(id) + " not paid: " + error);
                }
            }
        }

        // ---- first win of the day -----------------------------------------
        if (player.won) {
            const std::string ref = std::to_string(today);
            if (claim(id, "first_win", ref)) {
                const std::string caseName = give_bonus_case_locked(id, "medium");
                const std::string skinName = give_bonus_skin_locked(id);
                if (caseName.empty() && skinName.empty()) {
                    release(id, "first_win", ref);
                } else {
                    std::string detail = caseName;
                    if (!skinName.empty()) detail += (detail.empty() ? "" : " and ") + skinName;
                    note(id, "first_win", ref, detail);
                    log_info("bonus", std::to_string(id) + " first win of the day: " + detail);
                    changed = true;
                }
            }
        }

        // ---- the play streak ----------------------------------------------
        {
            std::vector<DbRow> rows;
            long long lastDay = 0;
            int days = 0;
            if (!database_.query("SELECT last_day, days FROM player_streaks WHERE steam_id = ?", {id}, rows)) {
                bonusNotStored_ = true;
                lastDay = today;  // not known, so left alone: it used to start again at day 1
            } else if (!rows.empty()) {
                lastDay = cell_ll(rows.front(), 0);
                days = static_cast<int>(cell_ll(rows.front(), 1));
            }
            if (lastDay != today) {
                days = lastDay == yesterday ? days + 1 : 1;
                if (days >= kStreakDays) {
                    const std::string ref = std::to_string(today);
                    if (claim(id, "streak", ref)) {
                        std::vector<std::string> given;
                        for (int i = 0; i < kStreakExpensiveCases; ++i) {
                            const std::string name = give_bonus_case_locked(id, "expensive");
                            if (!name.empty()) given.push_back(name);
                        }
                        for (int i = 0; i < kStreakMediumCases; ++i) {
                            const std::string name = give_bonus_case_locked(id, "medium");
                            if (!name.empty()) given.push_back(name);
                        }
                        if (given.empty()) {
                            release(id, "streak", ref);
                            days = kStreakDays - 1;  // try again on tomorrow's map rather than lose the streak
                        } else {
                            note(id, "streak", ref, std::to_string(given.size()) + " cases");
                            log_info("bonus", std::to_string(id) + " finished a " + std::to_string(kStreakDays) +
                                                  " day streak: " + std::to_string(given.size()) + " cases.");
                            changed = true;
                            days = 0;  // the next day starts a new streak at 1
                        }
                    }
                }
                database_.execute("INSERT INTO player_streaks (steam_id, last_day, days, updated_at) VALUES (?,?,?,?)"
                                  " ON DUPLICATE KEY UPDATE last_day = VALUES(last_day), days = VALUES(days),"
                                  " updated_at = VALUES(updated_at)",
                                  {id, today, static_cast<long long>(days), now});
            }
        }

        // ---- come and play (18 Nov 2026) ----------------------------------
        if (player.comeAndPlay) {
            std::vector<DbRow> rows;
            long long givenToday = 0;
            if (database_.query("SELECT COUNT(*) FROM match_bonuses WHERE steam_id = ? AND kind = 'come_and_play'"
                                " AND created_at >= ?",
                                {id, today}, rows) &&
                !rows.empty()) {
                givenToday = cell_ll(rows.front(), 0);
            }
            if (givenToday < kComeAndPlayPerDay && claim(id, "come_and_play", matchId)) {
                int given = 0;
                for (int i = 0; i < kComeAndPlayCases; ++i) {
                    if (!give_bonus_case_locked(id, "medium").empty()) ++given;
                }
                if (given == 0) {
                    release(id, "come_and_play", matchId);
                } else {
                    note(id, "come_and_play", matchId, std::to_string(given) + " cases");
                    log_info("bonus", std::to_string(id) + " came to play from the pop-up: " + std::to_string(given) +
                                          " cases.");
                    changed = true;
                }
            }
        }

        // ---- party bonus --------------------------------------------------
        if (player.inParty && claim(id, "party", matchKey)) {
            const std::string caseName = give_bonus_case_locked(id, "medium");
            if (caseName.empty()) {
                release(id, "party", matchKey);
            } else {
                note(id, "party", matchKey, caseName);
                changed = true;
            }
        }

        if (changed && eventBroadcaster_) {
            eventBroadcaster_("inv.update", "{\"steamId\":\"" + std::to_string(id) + "\"}");
        }
    }
    return !bonusNotStored_;
}

// ---------------------------------------------------------------------------
// The best drops of a day, for the Discord bot's 9am post
// ---------------------------------------------------------------------------

// Host only (4 Nov 2026): the `limit` most valuable end of match drops (bonus
// drops included) between `from` and `to`, dearest first, for the Discord bot's
// daily post.
json::Value InventoryManager::top_drops_between(long long from, long long to, int limit)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    const long long now = now_s();
    if (topDropsCachedAt_ != 0 && topDropsCacheFrom_ == from && now - topDropsCachedAt_ < 600) {
        return topDropsCache_;
    }
    json::Value out = json::Value::array();
    if (!host_mode() || !itemPriceLookup_ || from >= to) {
        return out;
    }
    // Every drop since `from`, newest first, a page at a time (a day is a few
    // pages at most); those after `to` are skipped, and the sheet prices the rest.
    std::vector<InventoryRepository::RecentDrop> priced;
    unsigned long long before = 0;
    for (int page = 0; page < 20; ++page) {
        std::vector<InventoryRepository::RecentDrop> rows;
        if (!repository_->recent_drops(from, 0, false, 1000, rows, before)) {
            log_error("bonus", "Top drops lookup failed: " + repository_->last_error());
            return out;
        }
        for (InventoryRepository::RecentDrop& row : rows) {
            before = row.historyId;
            if (row.droppedAt >= to) {
                continue;
            }
            row.priceCents = itemPriceLookup_(row.item);
            if (row.priceCents > 0) {
                priced.push_back(std::move(row));
            }
        }
        if (rows.size() < 1000 || before == 0) {
            break;
        }
    }
    std::sort(priced.begin(), priced.end(),
              [](const InventoryRepository::RecentDrop& a, const InventoryRepository::RecentDrop& b) {
                  return a.priceCents > b.priceCents;
              });
    const CurrencyDefinition* gbp = find_currency("GBP");
    for (std::size_t i = 0; i < priced.size() && static_cast<int>(i) < limit; ++i) {
        const InventoryRepository::RecentDrop& drop = priced[i];
        json::Value entry = json::Value::object();
        entry.set("player", drop.ownerName);
        entry.set("item", drop.item.itemName);
        entry.set("statTrak", drop.item.statTrakCount >= 0);
        entry.set("float", static_cast<double>(drop.item.floatValue));
        entry.set("priceCents", drop.priceCents);
        entry.set("price", gbp != nullptr ? format_currency_value(drop.priceCents, *gbp) : std::string());
        out.push_back(std::move(entry));
    }
    topDropsCache_ = out;
    topDropsCacheFrom_ = from;
    topDropsCachedAt_ = now;
    return out;
}

// ---------------------------------------------------------------------------
// Where a player stands, for the Play page's bar
// ---------------------------------------------------------------------------

// How far a player is with today's and this week's bonus.
std::string InventoryManager::bonus_status_locked(unsigned long long steamId64)
{
    if (!bonuses_ready_locked()) {
        return "ok=0\nerror=Bonuses are not available on this host right now.\n";
    }
    const long long now = now_s();
    const long long today = uk_day_start(now);
    const long long yesterday = uk_previous_day_start(today);
    // Tomorrow's start: the first moment past today that is a new UK day.
    const long long tomorrow = uk_day_start(today + 26 * 3600) > today ? uk_day_start(today + 26 * 3600)
                                                                       : today + 86400;
    std::ostringstream out;
    out << "ok=1\n";

    std::vector<DbRow> rows;
    bool firstWinDone = false;
    if (database_.query("SELECT detail FROM match_bonuses WHERE steam_id = ? AND kind = 'first_win' AND ref = ?",
                        {steamId64, std::to_string(today)}, rows)) {
        firstWinDone = !rows.empty();
    }
    out << "firstWinReady=" << (firstWinDone ? 0 : 1) << '\n';

    rows.clear();
    long long lastDay = 0;
    int days = 0;
    if (database_.query("SELECT last_day, days FROM player_streaks WHERE steam_id = ?", {steamId64}, rows) &&
        !rows.empty()) {
        lastDay = cell_ll(rows.front(), 0);
        days = static_cast<int>(cell_ll(rows.front(), 1));
    }
    const bool playedToday = lastDay == today;
    // A streak whose last day is older than yesterday is already broken.
    const int streak = (playedToday || lastDay == yesterday) ? days : 0;
    // A finished streak resets to 0 on its seventh day: say so that day.
    bool streakDoneToday = false;
    rows.clear();
    if (database_.query("SELECT 1 FROM match_bonuses WHERE steam_id = ? AND kind = 'streak' AND ref = ?",
                        {steamId64, std::to_string(today)}, rows)) {
        streakDoneToday = !rows.empty();
    }
    out << "streakDays=" << streak << '\n'
        << "streakTarget=" << kStreakDays << '\n'
        << "streakPlayedToday=" << (playedToday ? 1 : 0) << '\n'
        << "streakDoneToday=" << (streakDoneToday ? 1 : 0) << '\n'
        << "streakCases=" << (kStreakExpensiveCases + kStreakMediumCases) << '\n';

    rows.clear();
    long long last = 0;
    if (database_.query("SELECT MAX(timestamp) FROM elo_history WHERE steam_id = ?", {steamId64}, rows) &&
        !rows.empty()) {
        last = cell_ll(rows.front(), 0);
    }
    out << "welcomeBack=" << (last > 0 && now - last >= kWelcomeBackAwaySeconds ? 1 : 0) << '\n'
        << "welcomeBackCents=" << kWelcomeBackCents << '\n'
        << "partyBonus=1\n"
        << "dayEndsAt=" << tomorrow << '\n';

    // The newest bonuses (last 6 hours), for "you just got..." on the bar.
    rows.clear();
    if (database_.query("SELECT kind, detail, created_at FROM match_bonuses WHERE steam_id = ? AND created_at >= ?"
                        " ORDER BY created_at DESC LIMIT 5",
                        {steamId64, now - 6 * 3600}, rows)) {
        for (const DbRow& row : rows) {
            out << "recent=" << flat(cell_str(row, 0)) << '\t' << flat(cell_str(row, 1)) << '\t' << cell_ll(row, 2)
                << '\n';
        }
    }
    return out.str();
}

// ---------------------------------------------------------------------------
// SOCIAL POST REWARD (18 Nov 2026)
//
// The owner's ask: a player who posts on social media with #csgoproject
// gets, once a day, 24 hours of Supporter and 5 cases (1 expensive, 2 mid,
// 2 cheap). Paying Supporters and Supporter+ can post too and get the cases.
// The project needs players, and daily posts spread the word.
//
// The Discord bot (cogs/social_rewards.py) checks the post and then asks for
// the cases here. The day of Supporter is the website's job (the bot asks the
// database API for it), because the website is where every part of the
// project already asks who is a Supporter.
//
// THE GUARD is the same table the match bonuses use: match_bonuses has one row
// per (player, "social", "day:<start of the UK day>"). It is claimed before
// anything is given, so a second claim the same day is refused by the
// database. The row's detail keeps which post was claimed and the new cases'
// item ids ("post=<ref>;ids=1,2,3,4,5"), so:
//   * the bot sending the same claim twice (a lost answer) gets "replay"
//     instead of a second lot of cases, and
//   * staff pressing Remove under the post can take back the cases the
//     player has not opened, traded or put away yet.
// ---------------------------------------------------------------------------

namespace {

constexpr const char* kSocialKind = "social";
// The bundle, in one place: price band and how many from it.
const std::pair<const char*, int> kSocialCases[] = {{"expensive", 1}, {"medium", 2}, {"cheap", 2}};

std::pair<int, std::string> social_refuse(int status, const std::string& error)
{
    json::Value out = json::Value::object();
    out.set("ok", false);
    out.set("error", error);
    return std::make_pair(status, out.serialize());
}

// The bot's reference for one post: "social-<site>-<post id>". Letters,
// digits, - and _ only, 8 to 64 long. Empty when it is not that.
std::string social_post_ref(const std::string& raw)
{
    if (raw.size() < 8 || raw.size() > 64) {
        return std::string();
    }
    for (const char c : raw) {
        const bool fine = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
                          c == '_';
        if (!fine) {
            return std::string();
        }
    }
    return raw;
}

// "post=<ref>;ids=1,2,3" -> the post ref and the ids.
void read_social_detail(const std::string& detail, std::string& postOut, std::vector<long long>& idsOut)
{
    postOut.clear();
    idsOut.clear();
    std::istringstream parts(detail);
    std::string part;
    while (std::getline(parts, part, ';')) {
        if (part.rfind("post=", 0) == 0) {
            postOut = part.substr(5);
        } else if (part.rfind("ids=", 0) == 0) {
            std::istringstream ids(part.substr(4));
            std::string id;
            while (std::getline(ids, id, ',')) {
                const long long value = std::strtoll(id.c_str(), nullptr, 10);
                if (value > 0) {
                    idsOut.push_back(value);
                }
            }
        }
    }
}

}  // namespace

// Who the bot means: the Steam id it sends (only ever one proven with the
// launcher's Connect Discord button), or else the Discord account the host
// saved from that same button. 0 with `errorOut` set when nobody fits.
unsigned long long InventoryManager::social_reward_target_locked(const json::Value& request, int& statusOut,
                                                                 std::string& errorOut)
{
    statusOut = 200;
    errorOut.clear();
    unsigned long long target = std::strtoull(request["steamId"].as_string().c_str(), nullptr, 10);
    const std::string discordText = request["discordId"].as_string();
    if (target == 0 && !discordText.empty()) {
        const unsigned long long discordId = std::strtoull(discordText.c_str(), nullptr, 10);
        std::vector<DbRow> rows;
        if (discordId == 0 ||
            !database_.query("SELECT steam_id FROM player_discord WHERE discord_user_id = ? AND unlinked_at = 0",
                             {discordId}, rows)) {
            statusOut = 503;
            errorOut = "The Discord link could not be read: " + database_.last_error();
            return 0;
        }
        if (rows.size() > 1) {
            statusOut = 409;
            errorOut = "That Discord account is connected to more than one launcher account.";
            return 0;
        }
        if (rows.size() == 1) {
            target = std::strtoull(cell_str(rows.front(), 0).c_str(), nullptr, 10);
        }
    }
    if (target == 0) {
        statusOut = 404;
        errorOut = "That Discord account is not connected to a launcher account.";
        return 0;
    }
    bool exists = false;
    if (!repository_->player_exists(target, exists)) {
        statusOut = 503;
        errorOut = "Player lookup failed: " + repository_->last_error();
        return 0;
    }
    if (!exists) {
        statusOut = 404;
        errorOut = "That player has no launcher account.";
        return 0;
    }
    return target;
}

// Social post reward for the Discord bot (18 Nov 2026), POST /v1/bot/social-
// reward.
std::pair<int, std::string> InventoryManager::handle_bot_social_reward(const std::string& body)
{
#ifndef CS_ADMIN_BUILD
    (void)body;
    return {404, "{\"ok\":false,\"error\":\"not_found\"}"};
#else
    std::string parseError;
    const json::Value request = json::parse(body, parseError);
    const std::string post = social_post_ref(request["ref"].as_string());
    if (post.empty()) {
        return social_refuse(400, "ref must be the post's reference: 8 to 64 letters, digits, - or _.");
    }

    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        return social_refuse(503, "This launcher does not host the inventory service.");
    }
    if (!bonuses_ready_locked()) {
        return social_refuse(503, "The host's bonus tables are not ready yet. Try again in a minute.");
    }
    int status = 200;
    std::string targetError;
    const unsigned long long target = social_reward_target_locked(request, status, targetError);
    if (target == 0) {
        return social_refuse(status, targetError);
    }

    const long long now = now_s();
    const std::string dayRef = "day:" + std::to_string(uk_day_start(now));

    // Already claimed today? The same post is a replay, any other is refused.
    const auto earlier = [&]() -> std::pair<int, std::string> {
        std::vector<DbRow> rows;
        if (!database_.query("SELECT detail FROM match_bonuses WHERE steam_id = ? AND kind = ? AND ref = ?",
                             {target, std::string(kSocialKind), dayRef}, rows)) {
            return social_refuse(503, "The claims could not be read: " + database_.last_error());
        }
        if (rows.empty()) {
            return std::make_pair(0, std::string());
        }
        std::string claimedPost;
        std::vector<long long> ids;
        read_social_detail(cell_str(rows.front(), 0), claimedPost, ids);
        if (claimedPost == post) {
            json::Value out = json::Value::object();
            out.set("ok", true);
            out.set("replay", true);
            out.set("steamId", std::to_string(target));
            out.set("given", static_cast<long long>(ids.size()));
            return std::make_pair(200, out.serialize());
        }
        return social_refuse(409, "already_today");
    };
    {
        const std::pair<int, std::string> answer = earlier();
        if (answer.first != 0) {
            return answer;
        }
    }
    if (!database_.execute("INSERT IGNORE INTO match_bonuses (steam_id, kind, ref, detail, created_at) VALUES (?,?,?,?,?)",
                           {target, std::string(kSocialKind), dayRef, "post=" + post + ";ids=", now})) {
        return social_refuse(503, "The claim could not be saved: " + database_.last_error());
    }
    if (database_.affected_rows() == 0) {
        // Claimed a moment ago by another request.
        const std::pair<int, std::string> answer = earlier();
        return answer.first != 0 ? answer : social_refuse(409, "already_today");
    }

    std::vector<long long> ids;
    json::Value names = json::Value::array();
    int wanted = 0;
    for (const auto& [band, count] : kSocialCases) {
        for (int i = 0; i < count; ++i) {
            ++wanted;
            long long dbItemId = 0;
            const std::string name = give_bonus_case_locked(target, band, &dbItemId);
            if (!name.empty()) {
                names.push_back(name);
                if (dbItemId > 0) {
                    ids.push_back(dbItemId);
                }
            }
        }
    }
    const int given = static_cast<int>(names.size());
    if (given == 0) {
        // Nothing could be made (most likely the season reward price bands
        // are empty). Take the claim back so the player can try again.
        database_.execute("DELETE FROM match_bonuses WHERE steam_id = ? AND kind = ? AND ref = ?",
                          {target, std::string(kSocialKind), dayRef});
        return social_refuse(503, "No cases could be made. Check the season reward price bands in the admin "
                                  "launcher (Season rewards).");
    }
    std::string idList;
    for (const long long id : ids) {
        idList += (idList.empty() ? "" : ",") + std::to_string(id);
    }
    database_.execute("UPDATE match_bonuses SET detail = ? WHERE steam_id = ? AND kind = ? AND ref = ?",
                      {("post=" + post + ";ids=" + idList).substr(0, 255), target, std::string(kSocialKind), dayRef});
    repository_->audit_admin_action(0, "social_reward", target,
                                    std::to_string(given) + " cases for post " + post);
    log_info("bonus", "Social post reward to " + std::to_string(target) + ": " + std::to_string(given) + " of " +
                          std::to_string(wanted) + " cases (" + post + ")");
    if (eventBroadcaster_) {
        eventBroadcaster_("inv.update", "{\"steamId\":\"" + std::to_string(target) + "\"}");
    }
    json::Value out = json::Value::object();
    out.set("ok", true);
    out.set("replay", false);
    out.set("steamId", std::to_string(target));
    out.set("given", static_cast<long long>(given));
    out.set("missing", static_cast<long long>(wanted - given));
    out.set("cases", names);
    return std::make_pair(200, out.serialize());
#endif
}

// Staff pressed Remove under a claimed post (18 Nov 2026), POST /v1/bot/social-
// reward/take-back: deletes whichever of that claim's cases the player still has
// unopened. Same body as above.
std::pair<int, std::string> InventoryManager::handle_bot_social_take_back(const std::string& body)
{
#ifndef CS_ADMIN_BUILD
    (void)body;
    return {404, "{\"ok\":false,\"error\":\"not_found\"}"};
#else
    std::string parseError;
    const json::Value request = json::parse(body, parseError);
    const std::string post = social_post_ref(request["ref"].as_string());
    if (post.empty()) {
        return social_refuse(400, "ref must be the post's reference.");
    }

    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        return social_refuse(503, "This launcher does not host the inventory service.");
    }
    if (!bonuses_ready_locked()) {
        return social_refuse(503, "The host's bonus tables are not ready yet. Try again in a minute.");
    }
    int status = 200;
    std::string targetError;
    const unsigned long long target = social_reward_target_locked(request, status, targetError);
    if (target == 0) {
        return social_refuse(status, targetError);
    }

    std::vector<DbRow> rows;
    if (!database_.query("SELECT ref, detail FROM match_bonuses WHERE steam_id = ? AND kind = ? AND detail LIKE ?",
                         {target, std::string(kSocialKind), "post=" + post + ";%"}, rows)) {
        return social_refuse(503, "The claims could not be read: " + database_.last_error());
    }
    json::Value out = json::Value::object();
    out.set("ok", true);
    out.set("steamId", std::to_string(target));
    if (rows.empty()) {
        out.set("found", false);
        out.set("removed", 0LL);
        return std::make_pair(200, out.serialize());
    }
    const std::string dayRef = cell_str(rows.front(), 0);
    std::string claimedPost;
    std::vector<long long> given;
    read_social_detail(cell_str(rows.front(), 1), claimedPost, given);

    // Only the cases still in this player's hands and unopened. One the
    // player opened, traded or sold is gone already and is left alone.
    std::vector<long long> stillHeld;
    if (!given.empty()) {
        std::string marks;
        std::vector<DbValue> params;
        for (const long long id : given) {
            marks += marks.empty() ? "?" : ",?";
            params.emplace_back(id);
        }
        params.emplace_back(target);
        std::vector<DbRow> live;
        if (!database_.query("SELECT ii.item_id FROM item_instances ii"
                             " LEFT JOIN inventories inv ON inv.item_id = ii.item_id"
                             " WHERE ii.item_id IN (" + marks + ") AND ii.owner_steam_id = ? AND ii.deleted = 0"
                             " AND (inv.storage_unit_id IS NULL OR inv.storage_unit_id = 0)",
                             params, live)) {
            return social_refuse(503, "The cases could not be checked: " + database_.last_error());
        }
        for (const DbRow& row : live) {
            stillHeld.push_back(cell_ll(row, 0));
        }
    }
    int removed = 0;
    std::string problem;
    if (!stillHeld.empty()) {
        int version = 0;
        if (!repository_->delete_items(target, stillHeld, "social_take_back", removed, version, problem)) {
            // Most likely one of them is in a pending trade right now.
            removed = 0;
        }
    }
    database_.execute("UPDATE match_bonuses SET detail = ? WHERE steam_id = ? AND kind = ? AND ref = ?",
                      {("post=" + post + ";taken=" + std::to_string(removed)).substr(0, 255), target,
                       std::string(kSocialKind), dayRef});
    repository_->audit_admin_action(0, "social_take_back", target,
                                    std::to_string(removed) + " of " + std::to_string(given.size()) +
                                        " cases taken back for post " + post);
    log_info("bonus", "Social post reward taken back from " + std::to_string(target) + ": " +
                          std::to_string(removed) + " of " + std::to_string(given.size()) + " cases (" + post + ")");
    if (removed > 0 && eventBroadcaster_) {
        eventBroadcaster_("inv.update", "{\"steamId\":\"" + std::to_string(target) + "\"}");
    }
    out.set("found", true);
    out.set("given", static_cast<long long>(given.size()));
    out.set("removed", static_cast<long long>(removed));
    if (!problem.empty()) {
        out.set("problem", problem);
    }
    return std::make_pair(200, out.serialize());
#endif
}


}  // namespace cs
