// ---------------------------------------------------------------------------
// Creator codes and who used them.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

#include "csgo_project/cheat_refunds.hpp"

namespace cs {

namespace {

// ---------------------------------------------------------------------------
// Referrals.
//
// Every player has a friend code. A new player types a friend's or a creator's
// code in the first 14 days, before their fifth match (or at sign up). When
// the new player has finished five matches, both players are given the cases
// in referral_rewards.hpp, which also has the rules against fake accounts and
// against paying twice. The host pays as each match result arrives, whenever
// either player opens the Friends page, and every two minutes for whatever a
// stopped host left half done.
// ---------------------------------------------------------------------------
constexpr int kReferralMatchesNeeded = 5;
constexpr long long kReferralEntryWindowSeconds = 14LL * 24 * 3600;

// The matches that count: finished 5v5 and Wingman. Cup and league maps are in
// elo_history too and do not (20 Dec 2026).
#define CS_REFERRAL_MATCHES(player) \
    "(SELECT COUNT(*) FROM elo_history e WHERE e.steam_id = " player \
    " AND e.disconnected = 0 AND e.mode IN ('competitive', 'wingman'))"

// A ban that is in force now, on any of the players named.
#define CS_REFERRAL_BANNED(players) \
    "EXISTS (SELECT 1 FROM player_bans b WHERE b.steam_id IN (" players ") AND b.lifted_at = 0" \
    " AND (b.expires_at = 0 OR b.expires_at > ?) AND b.scope IN ('all', 'matchmaking'))"

const char* side_word(bool joinedSide)
{
    return joinedSide ? "joined" : "invited";
}
}  // namespace

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
int InventoryRepository::referral_matches_needed()
{
    return kReferralMatchesNeeded;
}

bool InventoryRepository::finished_match_count(unsigned long long steamId64, int& countOut)
{
    countOut = 0;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT " CS_REFERRAL_MATCHES("?"), {steamId64}, rows)) {
        return false;
    }
    if (!rows.empty() && !rows.front().columns.empty()) {
        countOut = to_int(rows.front().columns[0]);
    }
    return true;
}

// A player's own friend code, made when they first ask.
bool InventoryRepository::own_referral_code(unsigned long long steamId64, std::string& codeOut)
{
    codeOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT code FROM referral_codes WHERE steam_id=?", {steamId64}, rows)) {
        return false;
    }
    if (!rows.empty() && !rows.front().columns.empty() && rows.front().columns[0]) {
        codeOut = *rows.front().columns[0];
        return true;
    }
    // No look-alike letters or digits (no 0/O, 1/I/L): it is read aloud.
    static const char kAlphabet[] = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";
    std::random_device device;
    std::mt19937 rng(device());
    std::uniform_int_distribution<int> pick(0, static_cast<int>(sizeof(kAlphabet)) - 2);
    for (int attempt = 0; attempt < 8; ++attempt) {
        std::string code;
        for (int i = 0; i < 7; ++i) {
            code.push_back(kAlphabet[pick(rng)]);
        }
        // Never the same as a creator code: a friend code is looked up first
        // and would quietly take the creator's players.
        std::vector<DbRow> taken;
        if (database_.query("SELECT 1 FROM creator_codes WHERE code=?", {code}, taken) && !taken.empty()) {
            continue;
        }
        if (!database_.execute("INSERT IGNORE INTO referral_codes (steam_id, code, created_at) VALUES (?,?,?)",
                               {steamId64, code, static_cast<long long>(std::time(nullptr))})) {
            return false;
        }
        if (database_.affected_rows() == 1) {
            codeOut = code;
            return true;
        }
        // Either the code was taken (try another) or another request made
        // this player's code a moment ago (read it).
        rows.clear();
        if (database_.query("SELECT code FROM referral_codes WHERE steam_id=?", {steamId64}, rows) && !rows.empty() &&
            rows.front().columns[0]) {
            codeOut = *rows.front().columns[0];
            return true;
        }
    }
    return false;
}

// The reward itself: the database side of referral::Store, see
// referral_rewards.hpp for what each one has to promise.
bool InventoryRepository::due_referrals(unsigned long long steamId64, std::vector<referral::Due>& duesOut)
{
    duesOut.clear();
    std::vector<DbRow> rows;
    std::vector<DbValue> params{static_cast<long long>(std::time(nullptr))};
    std::string who;
    if (steamId64 != 0) {
        who = " AND (r.new_steam_id = ? OR r.referrer_steam_id = ?)";
        params.emplace_back(steamId64);
        params.emplace_back(steamId64);
    }
    params.emplace_back(static_cast<long long>(kReferralMatchesNeeded));
    if (!database_.query("SELECT r.new_steam_id, r.referrer_steam_id, r.via_code, r.joined_case, r.invited_case"
                         " FROM referrals r LEFT JOIN referral_rewards w ON w.new_steam_id = r.new_steam_id"
                         " WHERE r.rewarded_at = 0 AND w.new_steam_id IS NULL"
                         " AND NOT " CS_REFERRAL_BANNED("r.new_steam_id, r.referrer_steam_id")
                         + who + " AND " CS_REFERRAL_MATCHES("r.new_steam_id") " >= ?"
                         " ORDER BY r.created_at DESC LIMIT 200",
                         params, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        referral::Due due;
        due.newSteamId = to_ull(row.columns[0]);
        due.inviterSteamId = to_ull(row.columns[1]);
        due.creator = !row.columns[2].value_or("").empty();
        due.joinedPaid = !row.columns[3].value_or("").empty();
        due.invitedPaid = !row.columns[4].value_or("").empty();
        if (due.newSteamId != 0 && due.inviterSteamId != 0) {
            duesOut.push_back(due);
        }
    }
    return true;
}

// Whether the new player shares a PC with the inviter or with an earlier
// invited player. This host keeps nothing about players' PCs, so it does not
// know: fill matchOut in here if yours does.
bool InventoryRepository::referral_pc_match(const referral::Due&, referral::PcMatch& matchOut)
{
    matchOut = referral::PcMatch{};
    matchOut.known = 1;  // a known PC, shared with nobody
    return true;
}

// Decides whether an invited friend counts.
bool InventoryRepository::decide_referral(const referral::Reward& reward, const std::string& refusedWhy,
                                          long long now, bool& firstOut)
{
    firstOut = false;
    if (!database_.begin_transaction()) {
        return false;
    }
    const auto fail = [this] {
        database_.rollback();
        return false;
    };
    // The primary key is what makes it once for each new player.
    if (!database_.execute("INSERT IGNORE INTO referral_rewards (new_steam_id, inviter_steam_id, outcome, refused_why,"
                           " creator, creator_cents, money_ref, decided_at) VALUES (?,?,?,?,?,?,?,?)",
                           {reward.newSteamId, reward.inviterSteamId,
                            std::string(refusedWhy.empty() ? "paying" : "refused"), refusedWhy,
                            static_cast<long long>(reward.creator ? 1 : 0), reward.creatorCents, reward.moneyRef,
                            now})) {
        return fail();
    }
    if (database_.affected_rows() != 1) {
        database_.rollback();
        return true;
    }
    for (const referral::CaseLine& line : reward.cases) {
        if (!database_.execute("INSERT INTO referral_reward_cases (new_steam_id, side, position, receiver_steam_id,"
                               " case_name, case_uid) VALUES (?,?,?,?,?,?)",
                               {reward.newSteamId, std::string(side_word(line.joinedSide)),
                                static_cast<long long>(line.position), line.receiver, line.name, line.uid})) {
            return fail();
        }
    }
    if (!database_.commit()) {
        return fail();
    }
    firstOut = true;
    return true;
}

namespace {

constexpr const char* kRewardColumns =
    "SELECT w.new_steam_id, w.inviter_steam_id, w.creator, w.creator_cents, w.money_ref, w.money_paid";

referral::Reward reward_from(const DbRow& row)
{
    referral::Reward reward;
    reward.newSteamId = to_ull(row.columns[0]);
    reward.inviterSteamId = to_ull(row.columns[1]);
    reward.creator = to_ll(row.columns[2]) != 0;
    reward.creatorCents = to_ll(row.columns[3]);
    reward.moneyRef = row.columns[4].value_or("");
    reward.moneyPaid = to_ll(row.columns[5]) != 0;
    return reward;
}

// Which cases this reward gives.
bool load_reward_cases(DatabaseManager& database, referral::Reward& reward)
{
    std::vector<DbRow> rows;
    if (!database.query("SELECT side, position, receiver_steam_id, case_name, case_uid, item_id, state"
                        " FROM referral_reward_cases WHERE new_steam_id = ? ORDER BY side DESC, position",
                        {reward.newSteamId}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        referral::CaseLine line;
        line.joinedSide = row.columns[0].value_or("") == "joined";
        line.position = to_int(row.columns[1]);
        line.receiver = to_ull(row.columns[2]);
        line.name = row.columns[3].value_or("");
        line.uid = row.columns[4].value_or("");
        line.itemId = to_ll(row.columns[5]);
        line.state = to_int(row.columns[6]);
        reward.cases.push_back(std::move(line));
    }
    return true;
}

}  // namespace

// The invited friends whose reward is not given yet.
bool InventoryRepository::open_referral_rewards(unsigned long long steamId64,
                                                std::vector<referral::Reward>& rewardsOut)
{
    rewardsOut.clear();
    std::vector<DbValue> params{static_cast<long long>(std::time(nullptr))};
    std::string who;
    if (steamId64 != 0) {
        who = " AND (w.new_steam_id = ? OR w.inviter_steam_id = ?)";
        params.emplace_back(steamId64);
        params.emplace_back(steamId64);
    }
    std::vector<DbRow> rows;
    if (!database_.query(std::string(kRewardColumns) + " FROM referral_rewards w WHERE w.outcome = 'paying'"
                         " AND NOT " CS_REFERRAL_BANNED("w.new_steam_id, w.inviter_steam_id") + who +
                         " ORDER BY w.decided_at LIMIT 100",
                         params, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        rewardsOut.push_back(reward_from(row));
        if (!load_reward_cases(database_, rewardsOut.back())) {
            rewardsOut.clear();
            return false;
        }
    }
    return true;
}

// Fills in itemId for every case that exists already.
bool InventoryRepository::find_referral_cases(std::vector<referral::CaseLine>& cases)
{
    if (cases.empty()) {
        return true;
    }
    std::string marks;
    std::vector<DbValue> params;
    for (const referral::CaseLine& line : cases) {
        marks += marks.empty() ? "?" : ",?";
        params.emplace_back(line.uid);
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT client_uid, item_id FROM item_instances WHERE client_uid IN (" + marks + ")", params,
                         rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        for (referral::CaseLine& line : cases) {
            if (line.uid == row.columns[0].value_or("")) {
                line.itemId = to_ll(row.columns[1]);
            }
        }
    }
    return true;
}

bool InventoryRepository::mark_referral_case(unsigned long long newSteamId, const referral::CaseLine& line)
{
    return database_.execute("UPDATE referral_reward_cases SET state = ?, item_id = ?"
                             " WHERE new_steam_id = ? AND side = ? AND position = ?",
                             {static_cast<long long>(line.state), line.itemId, newSteamId,
                              std::string(side_word(line.joinedSide)), static_cast<long long>(line.position)});
}

bool InventoryRepository::mark_referral_money(unsigned long long newSteamId)
{
    return database_.execute("UPDATE referral_rewards SET money_paid = 1 WHERE new_steam_id = ?", {newSteamId});
}

// Marks a reward as given.
bool InventoryRepository::finish_referral(const referral::Reward& reward, long long now)
{
    if (!database_.begin_transaction()) {
        return false;
    }
    // joined_case and invited_case are what a launcher from before shows.
    int joined = 0;
    int invited = 0;
    for (const referral::CaseLine& line : reward.cases) {
        ++(line.joinedSide ? joined : invited);
    }
    const auto words = [](int count) { return count == 1 ? std::string("1 case") : std::to_string(count) + " cases"; };
    if (!database_.execute("UPDATE referral_rewards SET outcome = 'paid', paid_at = IF(paid_at = 0, ?, paid_at)"
                           " WHERE new_steam_id = ?",
                           {now, reward.newSteamId}) ||
        !database_.execute("UPDATE referrals SET rewarded_at = IF(rewarded_at = 0, ?, rewarded_at),"
                           " joined_case = IF(joined_case = '', ?, joined_case),"
                           " invited_case = IF(invited_case = '', ?, invited_case) WHERE new_steam_id = ?",
                           {now, words(joined), words(invited), reward.newSteamId}) ||
        !database_.commit()) {
        database_.rollback();
        return false;
    }
    return true;
}

bool InventoryRepository::referral_others_paid(const referral::Reward& reward, long long since, int& countOut)
{
    countOut = 0;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT COUNT(*) FROM referral_rewards WHERE inviter_steam_id = ? AND paid_at >= ?"
                         " AND new_steam_id <> ?",
                         {reward.inviterSteamId, since, reward.newSteamId}, rows)) {
        return false;
    }
    countOut = rows.empty() ? 0 : to_int(rows.front().columns[0]);
    return true;
}

bool InventoryRepository::add_referral_alert(const std::string& ref, const std::string& kind,
                                             const referral::Due& due, int count, long long now)
{
    return database_.execute("INSERT IGNORE INTO referral_alerts (ref, kind, inviter_steam_id, new_steam_id, creator,"
                             " paid_count, created_at) VALUES (?,?,?,?,?,?,?)",
                             {ref, kind, due.inviterSteamId, due.newSteamId,
                              static_cast<long long>(due.creator ? 1 : 0), static_cast<long long>(count), now});
}

// Staff: invites that look odd.
bool InventoryRepository::referral_alerts(long long since, std::vector<ReferralAlert>& alertsOut)
{
    alertsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT a.alert_id, a.kind, a.inviter_steam_id, COALESCE(" CS_SHOWN_NAME("i") ", ''),"
                         " a.new_steam_id, COALESCE(" CS_SHOWN_NAME("n") ", ''), a.creator, a.paid_count, a.created_at"
                         " FROM referral_alerts a LEFT JOIN players i ON i.steam_id = a.inviter_steam_id"
                         " LEFT JOIN players n ON n.steam_id = a.new_steam_id"
                         " WHERE a.created_at >= ? ORDER BY a.alert_id DESC LIMIT 100",
                         {since}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        ReferralAlert alert;
        alert.id = to_ull(row.columns[0]);
        alert.kind = row.columns[1].value_or("");
        alert.inviterSteamId = to_ull(row.columns[2]);
        alert.inviterName = row.columns[3].value_or("");
        alert.newSteamId = to_ull(row.columns[4]);
        alert.newName = row.columns[5].value_or("");
        alert.creator = to_ll(row.columns[6]) != 0;
        alert.paidCount = to_int(row.columns[7]);
        alert.createdAt = to_ll(row.columns[8]);
        alertsOut.push_back(std::move(alert));
    }
    return true;
}

// Rewards that go back because the invited player was banned.
bool InventoryRepository::referrals_to_take_back(long long now, int days, std::vector<referral::Reward>& rewardsOut)
{
    rewardsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(std::string(kRewardColumns) + ", b.ban_id, b.reason, COALESCE(a.entry_id, 0)"
                         " FROM referral_rewards w JOIN player_bans b ON b.steam_id = w.new_steam_id"
                         " LEFT JOIN watch_staff_list a ON a.ban_id = b.ban_id"
                         " WHERE w.outcome <> 'refused' AND w.taken_at = 0 AND b.lifted_at = 0"
                         " AND (b.expires_at = 0 OR b.expires_at > ?) AND b.scope IN ('all', 'matchmaking')"
                         " AND b.created_at <= w.decided_at + ? ORDER BY w.decided_at LIMIT 200",
                         {now, static_cast<long long>(days) * 86400}, rows)) {
        return false;
    }
    std::set<unsigned long long> seen;
    for (const DbRow& row : rows) {
        if (to_ull(row.columns[8]) == 0 && !is_cheating_ban_reason(row.columns[7].value_or(""))) {
            continue;
        }
        referral::Reward reward = reward_from(row);
        if (!seen.insert(reward.newSteamId).second) {
            continue;
        }
        // Which ban it was comes first: lifting that one gives them back.
        if (!database_.execute("UPDATE referral_rewards SET taken_ban_id = ? WHERE new_steam_id = ?",
                               {to_ull(row.columns[6]), reward.newSteamId}) ||
            !load_reward_cases(database_, reward)) {
            return false;
        }
        rewardsOut.push_back(std::move(reward));
    }
    return true;
}

bool InventoryRepository::item_owner(long long itemId, unsigned long long& ownerOut)
{
    ownerOut = 0;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT owner_steam_id FROM item_instances WHERE item_id = ? AND deleted = 0", {itemId},
                         rows)) {
        return false;
    }
    ownerOut = rows.empty() ? 0 : to_ull(rows.front().columns[0]);
    return true;
}

bool InventoryRepository::referral_taken_back(unsigned long long newSteamId, long long now)
{
    if (!database_.begin_transaction()) {
        return false;
    }
    // Cases the ban stopped before they were handed out count as taken, so
    // they are not handed out when a ban simply runs out.
    if (!database_.execute("UPDATE referral_reward_cases SET state = ? WHERE new_steam_id = ? AND state = ?",
                           {static_cast<long long>(referral::kTaken), newSteamId,
                            static_cast<long long>(referral::kWaiting)}) ||
        !database_.execute("UPDATE referral_rewards SET taken_at = ?, outcome = 'paid' WHERE new_steam_id = ?",
                           {now, newSteamId}) ||
        !database_.commit()) {
        database_.rollback();
        return false;
    }
    return true;
}

// Gives those rewards again when the ban was lifted.
bool InventoryRepository::restore_referrals_after_lifted_bans()
{
    std::vector<DbRow> rows;
    if (!database_.query("SELECT w.new_steam_id FROM referral_rewards w JOIN player_bans b ON b.ban_id = w.taken_ban_id"
                         " WHERE w.taken_ban_id > 0 AND b.lifted_at > 0 AND b.lifted_by > 0 LIMIT 100",
                         {}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        const unsigned long long newSteamId = to_ull(row.columns[0]);
        // A new id for each: the old one belongs to the case that was taken.
        // MD5 of it is random enough, and the same however often this runs.
        if (!database_.begin_transaction()) {
            return false;
        }
        if (!database_.execute("UPDATE referral_reward_cases SET state = ?, item_id = 0, case_uid = MD5(case_uid)"
                               " WHERE new_steam_id = ? AND state = ?",
                               {static_cast<long long>(referral::kWaiting), newSteamId,
                                static_cast<long long>(referral::kTaken)}) ||
            !database_.execute("UPDATE referral_rewards SET outcome = 'paying', taken_at = 0, taken_ban_id = 0"
                               " WHERE new_steam_id = ?",
                               {newSteamId}) ||
            !database_.commit()) {
            database_.rollback();
            return false;
        }
    }
    return true;
}

bool InventoryRepository::referral_settings(referral::Settings& settingsOut)
{
    settingsOut = referral::Settings{};
    std::vector<DbRow> rows;
    if (!database_.query("SELECT referral_reward FROM host_settings WHERE settings_id = 1", {}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        settingsOut = referral::settings_from_text(rows.front().columns[0].value_or(""));
    }
    return true;
}

// Saves the settings for inviting friends.
bool InventoryRepository::set_referral_settings(const referral::Settings& settings, unsigned long long adminSteamId,
                                                std::string& errorOut)
{
    errorOut.clear();
    referral::Settings before;
    const std::string text = referral::settings_text(referral::sane(settings));
    const long long now = static_cast<long long>(std::time(nullptr));
    if (!referral_settings(before) ||
        !database_.execute("INSERT IGNORE INTO host_settings (settings_id, admin_odds_enabled, updated_at, updated_by)"
                           " VALUES (1, 0, ?, ?)",
                           {now, adminSteamId}) ||
        !database_.execute("UPDATE host_settings SET referral_reward = ?, updated_at = ?, updated_by = ?"
                           " WHERE settings_id = 1",
                           {text, now, adminSteamId})) {
        errorOut = database_.last_error();
        return false;
    }
    audit_admin_action(adminSteamId, "referral_reward", adminSteamId,
                       "invite rewards " + referral::settings_text(before) + " -> " + text);
    return true;
}

// How many players used this player's creator codes; -1 = not a creator.
bool InventoryRepository::creator_code_uses(unsigned long long steamId64, int& usedOut)
{
    usedOut = -1;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT (SELECT COUNT(*) FROM creator_codes WHERE steam_id = ?),"
                         " (SELECT COUNT(*) FROM referrals WHERE referrer_steam_id = ? AND via_code <> '')",
                         {steamId64, steamId64}, rows)) {
        return false;
    }
    if (!rows.empty() && to_ll(rows.front().columns[0]) > 0) {
        usedOut = to_int(rows.front().columns[1]);
    }
    return true;
}

// What a player sees about inviting friends.
bool InventoryRepository::referral_view(unsigned long long steamId64, ReferralView& viewOut)
{
    viewOut = ReferralView{};
    viewOut.matchesNeeded = kReferralMatchesNeeded;
    if (steamId64 == 0 || !own_referral_code(steamId64, viewOut.code)) {
        return false;
    }

    referral::Settings settings;
    if (!referral_settings(settings)) {
        return false;
    }
    viewOut.rewardCases = settings.cases();

    // Who brought this player in, if anyone, and what this player got.
    std::vector<DbRow> rows;
    if (!database_.query("SELECT r.referrer_steam_id, COALESCE(" CS_SHOWN_NAME("p") ",''), r.joined_case,"
                         " (SELECT COUNT(*) FROM referral_reward_cases c WHERE c.new_steam_id = r.new_steam_id"
                         "  AND c.side = 'joined')"
                         " FROM referrals r LEFT JOIN players p ON p.steam_id = r.referrer_steam_id"
                         " WHERE r.new_steam_id=?",
                         {steamId64}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        viewOut.referredBy = rows.front().columns[1].value_or("");
        if (viewOut.referredBy.empty()) {
            viewOut.referredBy = "a friend";
        }
        viewOut.joinedCase = rows.front().columns[2].value_or("");
        viewOut.joinedCases = viewOut.joinedCase.empty() ? 0 : to_int(rows.front().columns[3]);
    } else {
        // May still enter a code: a new account, before its fifth match.
        rows.clear();
        long long createdAt = 0;
        if (database_.query("SELECT created_at FROM players WHERE steam_id=?", {steamId64}, rows) && !rows.empty()) {
            createdAt = to_ll(rows.front().columns[0]);
        }
        int finished = 0;
        finished_match_count(steamId64, finished);
        const long long now = static_cast<long long>(std::time(nullptr));
        // No players row yet means an account so new its launcher has not
        // finished registering (a code typed at sign up arrives this early).
        viewOut.canEnterCode = (createdAt == 0 || now - createdAt <= kReferralEntryWindowSeconds) &&
                               finished < kReferralMatchesNeeded;
    }

    // Players who used a creator code of theirs: two numbers, nothing else.
    if (!creator_code_uses(steamId64, viewOut.creatorUsed)) {
        return false;
    }
    if (viewOut.creatorUsed > 0) {
        rows.clear();
        if (!database_.query("SELECT COUNT(*) FROM referrals WHERE referrer_steam_id = ? AND via_code <> ''"
                             " AND rewarded_at > 0",
                             {steamId64}, rows)) {
            return false;
        }
        viewOut.creatorRewarded = rows.empty() ? 0 : to_int(rows.front().columns[0]);
    }

    // The friends this player brought in with their own friend code. Never the
    // ones who used a creator code: nobody is told who they are.
    rows.clear();
    // One query for the whole list, match counts included: the list is
    // shown in full (scrollable) on the Friends page, so a query per friend
    // would grow with every friend brought in.
    if (!database_.query("SELECT r.new_steam_id, COALESCE(" CS_SHOWN_NAME("p") ",''), r.rewarded_at, r.invited_case,"
                         " " CS_REFERRAL_MATCHES("r.new_steam_id") ", COALESCE(w.outcome = 'refused', 0),"
                         " (SELECT COUNT(*) FROM referral_reward_cases c WHERE c.new_steam_id = r.new_steam_id"
                         "  AND c.side = 'invited')"
                         " FROM referrals r LEFT JOIN players p ON p.steam_id = r.new_steam_id"
                         " LEFT JOIN referral_rewards w ON w.new_steam_id = r.new_steam_id"
                         " WHERE r.referrer_steam_id=? AND r.via_code = '' ORDER BY r.created_at DESC LIMIT 200",
                         {steamId64}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        ReferralFriend friendRow;
        friendRow.steamId = to_ull(row.columns[0]);
        friendRow.name = row.columns[1].value_or("");
        friendRow.rewarded = to_ll(row.columns[2]) != 0;
        friendRow.caseName = row.columns[3].value_or("");
        friendRow.matches = static_cast<int>(to_ll(row.columns[4]));
        friendRow.refused = to_ll(row.columns[5]) != 0;
        friendRow.cases = friendRow.caseName.empty() ? 0 : to_int(row.columns[6]);
        viewOut.friends.push_back(friendRow);
    }
    return true;
}

// A new player says who invited them.
bool InventoryRepository::set_referrer(unsigned long long steamId64, const std::string& rawCode, std::string& errorOut)
{
    errorOut.clear();
    std::string code;
    for (const char c : rawCode) {
        if (std::isalnum(static_cast<unsigned char>(c))) {
            code.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        }
    }
    if (code.empty() || code.size() > 16) {
        errorOut = "Type your friend's code.";
        return false;
    }
    ReferralView view;
    if (!referral_view(steamId64, view)) {
        errorOut = "Your account could not be read. Try again.";
        return false;
    }
    if (!view.referredBy.empty()) {
        errorOut = "You have already entered a friend's code.";
        return false;
    }
    if (!view.canEnterCode) {
        errorOut = "A friend's code can only be entered in your first 14 days, before your fifth match.";
        return false;
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT steam_id FROM referral_codes WHERE code=?", {code}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    std::string viaCode;
    if (rows.empty()) {
        // Not a friend code: perhaps a creator code.
        if (!database_.query("SELECT steam_id FROM creator_codes WHERE code=?", {code}, rows)) {
            errorOut = database_.last_error();
            return false;
        }
        if (rows.empty()) {
            errorOut = "That code does not belong to anyone. Check it with your friend.";
            return false;
        }
        viaCode = code;
    }
    const unsigned long long referrer = std::strtoull(rows.front().columns[0].value_or("0").c_str(), nullptr, 10);
    if (referrer == steamId64) {
        errorOut = "That is your own code.";
        return false;
    }
    // Two players cannot each claim to have brought in the other.
    rows.clear();
    if (database_.query("SELECT 1 FROM referrals WHERE new_steam_id=? AND referrer_steam_id=?", {referrer, steamId64},
                        rows) &&
        !rows.empty()) {
        errorOut = "You invited them, so they cannot have invited you.";
        return false;
    }
    if (!database_.execute("INSERT IGNORE INTO referrals (new_steam_id, referrer_steam_id, created_at, via_code)"
                           " VALUES (?,?,?,?)",
                           {steamId64, referrer, static_cast<long long>(std::time(nullptr)), viaCode})) {
        errorOut = database_.last_error();
        return false;
    }
    if (database_.affected_rows() == 0) {
        errorOut = "You have already entered a friend's code.";
        return false;
    }
    return true;
}

// Creator codes (admin): custom friend codes for video makers.
bool InventoryRepository::list_creator_codes(std::vector<CreatorCodeRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT c.code, c.steam_id, COALESCE(" CS_SHOWN_NAME("p") ",''), c.label, c.created_at,"
                         " (SELECT COUNT(*) FROM referrals r WHERE r.via_code = c.code),"
                         " (SELECT COUNT(*) FROM referrals r WHERE r.via_code = c.code AND r.rewarded_at > 0)"
                         " FROM creator_codes c LEFT JOIN players p ON p.steam_id = c.steam_id"
                         " ORDER BY c.created_at DESC LIMIT 200",
                         {}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        CreatorCodeRow entry;
        entry.code = row.columns[0].value_or("");
        entry.steamId = to_ull(row.columns[1]);
        entry.ownerName = row.columns[2].value_or("");
        entry.label = row.columns[3].value_or("");
        entry.createdAt = to_ll(row.columns[4]);
        entry.joined = to_ll(row.columns[5]);
        entry.finished = to_ll(row.columns[6]);
        rowsOut.push_back(std::move(entry));
    }
    return true;
}

// Makes a code for a content creator.
bool InventoryRepository::add_creator_code(const std::string& rawCode, unsigned long long ownerSteamId,
                                           const std::string& label, unsigned long long actorSteamId,
                                           std::string& errorOut)
{
    errorOut.clear();
    std::string code;
    for (const char c : rawCode) {
        if (std::isalnum(static_cast<unsigned char>(c))) {
            code.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        }
    }
    if (code.size() < 3 || code.size() > 16) {
        errorOut = "A creator code is 3 to 16 letters and numbers.";
        return false;
    }
    if (ownerSteamId == 0) {
        errorOut = "Say whose code it is (their Steam id).";
        return false;
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT 1 FROM referral_codes WHERE code=?", {code}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    if (!rows.empty()) {
        errorOut = "That is already somebody's friend code. Pick another.";
        return false;
    }
    if (!database_.execute("INSERT IGNORE INTO creator_codes (code, steam_id, label, created_at, created_by)"
                           " VALUES (?,?,?,?,?)",
                           {code, ownerSteamId, cut_utf8_bytes(label, 64),
                            static_cast<long long>(std::time(nullptr)), actorSteamId})) {
        errorOut = database_.last_error();
        return false;
    }
    if (database_.affected_rows() == 0) {
        errorOut = "That creator code already exists.";
        return false;
    }
    return true;
}

bool InventoryRepository::remove_creator_code(const std::string& code, std::string& errorOut)
{
    errorOut.clear();
    // Players who already used it stay linked to the creator; only new
    // players can no longer type it.
    if (!database_.execute("DELETE FROM creator_codes WHERE code=?", {code})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

}  // namespace cs
