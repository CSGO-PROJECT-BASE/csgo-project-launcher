// ---------------------------------------------------------------------------
// FPS sharing, the host's side (23 Dec 2026). POST /v1/stats/fps from
// launchers whose player said yes (fps_share.cpp). The checks are in
// fps_host_rules.hpp.
//
// UNTRACEABLE ROWS (review round 1, 23 Dec 2026). We only need to know how
// the game runs on which kind of PC, so nothing stored can lead back to an
// install or a player, us included:
//   - The install id is checked (it must be one that has signed in) and then
//     never stored. Rows carry a scrambled key made with a secret that lives
//     only in this program's memory, is replaced every week and at every host
//     start, and is never written anywhere. Once it is gone nobody can work
//     out which install a key came from.
//   - Each row's key is made from the install AND the match, so two rows of
//     the same PC do not share a key and cannot be put together.
//   - No start time: only the week. Minutes rounded to 5, free memory to 100
//     MB, the window as a rough size group. No Steam id, name or address.
//   - Card, size group and launcher version are kept only while at least 5
//     different signed-in players who could have sent the row have an
//     install sharing every one kept, as far as our other tables (PC basics,
//     sign-ins, game events, match history) can tell: fps_host::keep_mask.
//     The game file fingerprint only when 5 different players sent it this
//     week. A map with fewer than 5 matches that week loses its
//     map when the week is settled (rows of the running week still have it).
//   - The 5 rule of the totals counts players by a key made from the
//     install's player and the group (week, kind of PC, map, kind, version),
//     kept apart from the rows; all of one player's installs count once.
//   - The 40 a day limit is counted in memory only.
//
// Tables, made here the first time they are needed:
//   stats_fps_row   one row a match
//   stats_fps_pc    which scrambled PCs were in each weekly group
//   stats_fps_week  the totals kept after the rows go (groups of 5 players or more)
// ---------------------------------------------------------------------------

#include "stats_service_internal.hpp"

#include "csgo_project/statistics_limits.hpp"

#include "csgo_project/sha256.hpp"
#include "csgo_project/fps_host_rules.hpp"

#include <map>
#include <set>
#include <tuple>

namespace cs {

namespace {

const char* const kFpsTables[] = {
    "CREATE TABLE IF NOT EXISTS stats_fps_row ("
    " match_key CHAR(32) NOT NULL, week_at BIGINT NOT NULL,"
    " version VARCHAR(16) NOT NULL DEFAULT '', gc VARCHAR(12) NOT NULL DEFAULT '',"
    " kind VARCHAR(12) NOT NULL DEFAULT '', map VARCHAR(48) NOT NULL DEFAULT '', pc VARCHAR(160) NOT NULL DEFAULT '',"
    " minutes INT NOT NULL DEFAULT 0, avg_tenths INT NOT NULL DEFAULT 0, mid_tenths INT NOT NULL DEFAULT 0,"
    " low1_tenths INT NOT NULL DEFAULT 0, over33 INT NOT NULL DEFAULT 0, over100 INT NOT NULL DEFAULT 0,"
    " frozen INT NOT NULL DEFAULT 0, size_group VARCHAR(16) NOT NULL DEFAULT '',"
    " changed TINYINT NOT NULL DEFAULT 0, battery TINYINT NOT NULL DEFAULT 0, held TINYINT NOT NULL DEFAULT 0,"
    " free_mb INT NOT NULL DEFAULT 0, settings VARCHAR(200) NOT NULL DEFAULT '',"
    " settled TINYINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (match_key), KEY ix_stats_fps_row_week (week_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS stats_fps_pc ("
    " week_at BIGINT NOT NULL, pc VARCHAR(160) NOT NULL DEFAULT '', map VARCHAR(48) NOT NULL DEFAULT '',"
    " kind VARCHAR(12) NOT NULL DEFAULT '', version VARCHAR(16) NOT NULL DEFAULT '',"
    " secret_no BIGINT NOT NULL, pc_key CHAR(32) NOT NULL, orig_tag CHAR(32) NOT NULL,"
    " PRIMARY KEY (week_at, pc, map, kind, version, secret_no, pc_key)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Weekly totals. pc as in the rows. Middle figures are tenths of an FPS;
    // stutters in 10 minutes = over33 * 600 / seconds.
    "CREATE TABLE IF NOT EXISTS stats_fps_week ("
    " week_at BIGINT NOT NULL, pc VARCHAR(160) NOT NULL DEFAULT '', map VARCHAR(48) NOT NULL DEFAULT '',"
    " kind VARCHAR(12) NOT NULL DEFAULT '', version VARCHAR(16) NOT NULL DEFAULT '',"
    " pcs INT NOT NULL DEFAULT 0, matches INT NOT NULL DEFAULT 0, mid_avg_tenths INT NOT NULL DEFAULT 0,"
    " mid_low1_tenths INT NOT NULL DEFAULT 0, over33 BIGINT NOT NULL DEFAULT 0, seconds BIGINT NOT NULL DEFAULT 0,"
    " held INT NOT NULL DEFAULT 0, PRIMARY KEY (week_at, pc, map, kind, version)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
};

constexpr int kMostADay = 40;

long long middle(std::vector<long long> values)
{
    if (values.empty()) {
        return 0;
    }
    std::sort(values.begin(), values.end());
    return values[values.size() / 2];
}

std::string cell(const DbRow& r, std::size_t i)
{
    return i < r.columns.size() && r.columns[i] ? *r.columns[i] : std::string();
}

}  // namespace

bool StatsService::ensure_fps_tables_locked()
{
    if (fpsTablesReady_) {
        return true;
    }
    for (const char* statement : kFpsTables) {
        if (!database_.execute(statement, {})) {
            return false;
        }
    }
    fpsTablesReady_ = true;
    return true;
}

// A new secret each week and at each host start, in memory only. The old one
// is wiped, so the keys made with it can never be worked back.
bool StatsService::fps_secret_locked(long long week)
{
    if (!fpsSecret_.empty() && fpsSecretWeek_ == week) {
        return true;
    }
    std::fill(fpsSecret_.begin(), fpsSecret_.end(), std::uint8_t{0});
    fpsSecret_ = hashing::random_bytes(32);
    const std::vector<std::uint8_t> number = hashing::random_bytes(6);
    if (fpsSecret_.size() != 32 || number.size() != 6) {
        fpsSecret_.clear();
        return false;
    }
    long long secretNo = 0;
    for (const std::uint8_t byte : number) {
        secretNo = (secretNo << 8) | byte;
    }
    fpsSecretNo_ = secretNo;
    fpsSecretWeek_ = week;
    fpsDaily_.clear();
    fpsGcSeen_.clear();
    return true;
}

std::string StatsService::fps_key_locked(const std::string& text)
{
    hashing::Digest digest{};
    if (fpsSecret_.empty() || !hashing::hmac_sha256(fpsSecret_, text, digest)) {
        return std::string();
    }
    return hashing::to_hex(digest).substr(0, 32);
}

// What our other tables say about each install: its graphics card and
// screen (stats_install_pc), its latest launcher version (stats_game_event,
// last 30 days) and the accounts that signed in on it (stats_install_player).
// Refreshed at most once an hour; in memory only.
bool StatsService::fps_facts_locked(long long now)
{
    if (fpsFacts_.at != 0 && now - fpsFacts_.at < 3600) {
        return true;
    }
    FpsFacts fresh;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT install_id, graphics, screen FROM stats_install_pc", {}, rows)) {
        return false;
    }
    for (const DbRow& r : rows) {
        fps_host::PcFacts& f = fresh.installs[cell(r, 0)];
        f.card = cell(r, 1);
        f.group = fps_host::size_group_of_screen(cell(r, 2));
    }
    rows.clear();
    if (!database_.query("SELECT install_id, version FROM stats_game_event WHERE at > ? AND install_id <> ''"
                         " ORDER BY at ASC",
                         {now - 30 * kDay}, rows)) {
        return false;
    }
    for (const DbRow& r : rows) {
        fresh.installs[cell(r, 0)].version = cell(r, 1);
    }
    rows.clear();
    if (!database_.query("SELECT install_id, steam_id FROM stats_install_player", {}, rows)) {
        return false;
    }
    for (const DbRow& r : rows) {
        const unsigned long long steamId = std::strtoull(cell(r, 1).c_str(), nullptr, 10);
        fresh.bySteam[steamId].push_back(cell(r, 0));
        // Signed in, even with nothing else known. The install's player for
        // counting is the lowest one that signed in on it, so all of one
        // player's installs count once.
        fps_host::PcFacts& f = fresh.installs[cell(r, 0)];
        if (steamId != 0 && (f.player == 0 || steamId < f.player)) {
            f.player = steamId;
        }
    }
    fresh.at = now;
    fpsFacts_ = std::move(fresh);
    return true;
}

// Who played which 5v5 or Wingman match between from and to.
bool StatsService::fps_history_locked(long long from, long long to, FpsHistory& out)
{
    out = FpsHistory();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT match_id, steam_id, map_name, mode, timestamp FROM elo_history"
                         " WHERE timestamp >= ? AND timestamp < ?",
                         {from, to}, rows)) {
        return false;
    }
    for (const DbRow& r : rows) {
        FpsHistory::Played p;
        p.matchId = cell(r, 0);
        p.steamId = std::strtoull(cell(r, 1).c_str(), nullptr, 10);
        p.mapFamily = fps_host::map_family(cell(r, 2));
        p.kind = cell(r, 3) == "wingman" ? "wingman" : "5v5";
        p.at = std::atoll(cell(r, 4).c_str());
        out.played.push_back(std::move(p));
    }
    // Which installs were on in that time. Our weekly record of who was on
    // narrows the players further, so the rule only counts these (review,
    // 23 Dec 2026).
    rows.clear();
    if (!database_.query("SELECT DISTINCT install_id FROM stats_game_event WHERE at >= ? AND at < ?", {from, to},
                         rows)) {
        return false;
    }
    for (const DbRow& r : rows) {
        out.active.insert(cell(r, 0));
    }
    rows.clear();
    if (!database_.query("SELECT DISTINCT install_id FROM stats_play_session WHERE started_at >= ? AND started_at < ?",
                         {from, to}, rows)) {
        return false;
    }
    for (const DbRow& r : rows) {
        out.active.insert(cell(r, 0));
    }
    out.from = from;
    out.to = to;
    return true;
}

long long StatsService::fps_history_matches(const FpsHistory& history, const std::string& kind,
                                            const std::string& mapFamily)
{
    std::set<std::string> matches;
    for (const FpsHistory::Played& p : history.played) {
        if (p.kind == kind && p.mapFamily == mapFamily) {
            matches.insert(p.matchId);
        }
    }
    return static_cast<long long>(matches.size());
}

// The installs that could have sent a 5v5 or Wingman row: those of the
// players in that kind of match (on that map, when the map is kept) that
// were on in the same time.
std::vector<fps_host::PcFacts> StatsService::fps_candidates_locked(const FpsHistory& history,
                                                                   const std::string& kind,
                                                                   const std::string& mapFamily)
{
    // One candidate per player and install, so the rule can count players.
    std::set<std::pair<unsigned long long, std::string>> pairs;
    for (const FpsHistory::Played& p : history.played) {
        if (p.kind != kind || (!mapFamily.empty() && p.mapFamily != mapFamily)) {
            continue;
        }
        const auto found = fpsFacts_.bySteam.find(p.steamId);
        if (found != fpsFacts_.bySteam.end()) {
            for (const std::string& id : found->second) {
                if (history.active.count(id) != 0) {  // only installs that were on then
                    pairs.insert({p.steamId, id});
                }
            }
        }
    }
    std::vector<fps_host::PcFacts> out;
    for (const auto& [player, id] : pairs) {
        const auto f = fpsFacts_.installs.find(id);
        fps_host::PcFacts facts = f == fpsFacts_.installs.end() ? fps_host::PcFacts() : f->second;
        facts.player = player;
        out.push_back(std::move(facts));
    }
    return out;
}

// When a week is over: a map with fewer than 5 matches that week comes off
// its rows, and card, size group and version are checked again against that
// week's players (fps_host::settle_week and keep_mask). Only ever takes
// things off. The PC counts follow, so the 5 PC rule still holds.
void StatsService::settle_fps_weeks_locked(long long now)
{
    if (!fps_facts_locked(now)) {
        return;
    }
    std::vector<DbRow> weeks;
    if (!database_.query("SELECT DISTINCT week_at FROM stats_fps_row WHERE settled = 0 AND week_at < ?",
                         {fps_host::week_of(now)}, weeks)) {
        return;
    }
    for (const DbRow& w : weeks) {
        const long long week = std::atoll(cell(w, 0).c_str());
        FpsHistory history;
        if (!fps_history_locked(week - kDay, week + fps_host::kWeekSeconds, history)) {
            return;  // try again tomorrow
        }
        std::vector<DbRow> rows;
        if (!database_.query("SELECT match_key, kind, map, pc, version, size_group FROM stats_fps_row"
                             " WHERE week_at = ? AND settled = 0",
                             {week}, rows)) {
            return;
        }
        std::vector<fps_host::SettleRow> settle;
        for (const DbRow& r : rows) {
            settle.push_back(fps_host::SettleRow{cell(r, 1), cell(r, 2)});
        }
        // Worked out once per kind and map, not once per row (review round 3:
        // 2.5 s for 1,010 rows while holding the numbers lock).
        std::map<std::pair<std::string, std::string>, long long> matchesFor;
        fps_host::settle_week(settle, [&](const std::string& kind, const std::string& family) {
            const auto key = std::make_pair(kind, family);
            auto found = matchesFor.find(key);
            if (found == matchesFor.end()) {
                found = matchesFor.emplace(key, fps_history_matches(history, kind, family)).first;
            }
            return found->second;
        });
        std::map<std::pair<std::string, std::string>, std::vector<fps_host::PcFacts>> candidatesFor;
        const auto candidates = [&](const std::string& kind,
                                    const std::string& family) -> const std::vector<fps_host::PcFacts>& {
            const auto key = std::make_pair(kind, family);
            auto found = candidatesFor.find(key);
            if (found == candidatesFor.end()) {
                found = candidatesFor.emplace(key, fps_candidates_locked(history, kind, family)).first;
            }
            return found->second;
        };
        // All of a week's changes are saved in one go.
        const bool inTransaction = database_.begin_transaction();
        // Original group -> the most taken off among its rows (for the PC counts).
        using GroupKey = std::tuple<std::string, std::string, std::string, std::string>;  // pc, map, kind, version
        std::map<GroupKey, GroupKey> groupTo;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const std::string kind = cell(rows[i], 1);
            std::string map = settle[i].map;
            // The map also needs 5 different players on it who were on that
            // week, not only 5 matches (the same few could play them all).
            if (!map.empty() &&
                fps_host::players_in(candidates(kind, fps_host::map_family(map))) < fps_host::kSamePlayersAtLeast) {
                map.clear();
            }
            // Fewer than 5 different players of this kind that week: the row goes.
            if (fps_host::players_in(candidates(kind, std::string())) < fps_host::kSamePlayersAtLeast) {
                database_.execute("DELETE FROM stats_fps_row WHERE match_key = ?", {cell(rows[i], 0)});
                // Its PC count keeps nothing but the kind.
                groupTo[GroupKey{cell(rows[i], 3), cell(rows[i], 2), kind, cell(rows[i], 4)}] =
                    GroupKey{std::string(), std::string(), kind, std::string()};
                continue;
            }
            fps_host::PcFacts facts{cell(rows[i], 3), cell(rows[i], 5), cell(rows[i], 4)};
            const fps_host::MapAndMask chosen = fps_host::choose_map_and_mask(
                facts, !map.empty(), map.empty() ? candidates(kind, std::string()) : candidates(kind, fps_host::map_family(map)),
                candidates(kind, std::string()));
            if (!chosen.keepMap) {
                map.clear();
            }
            facts = fps_host::apply_mask(facts, chosen.mask);
            if (!database_.execute("UPDATE stats_fps_row SET map = ?, pc = ?, version = ?, size_group = ?, settled = 1"
                                   " WHERE match_key = ?",
                                   {map, facts.card, facts.version, facts.group, cell(rows[i], 0)})) {
                if (inTransaction) {
                    database_.rollback();
                }
                return;
            }
            const GroupKey from{cell(rows[i], 3), cell(rows[i], 2), kind, cell(rows[i], 4)};
            const GroupKey to{facts.card, map, kind, facts.version};
            auto found = groupTo.find(from);
            if (found == groupTo.end()) {
                groupTo[from] = to;
            } else {
                // Keep the broadest: a field taken off for any row goes for the group.
                auto& [pc0, map0, kind0, version0] = found->second;
                if (std::get<0>(to).empty()) pc0.clear();
                if (std::get<1>(to).empty()) map0.clear();
                if (std::get<3>(to).empty()) version0.clear();
            }
        }
        for (const auto& [from, to] : groupTo) {
            database_.execute("UPDATE stats_fps_pc SET pc = ?, map = ?, version = ? WHERE week_at = ? AND pc = ?"
                              " AND map = ? AND kind = ? AND version = ?",
                              {std::get<0>(to), std::get<1>(to), std::get<3>(to), week, std::get<0>(from),
                               std::get<1>(from), std::get<2>(from), std::get<3>(from)});
        }
        if (inTransaction && !database_.commit()) {
            return;
        }
    }
}

std::string StatsService::handle_fps(const std::string& body, const std::string& peerAddress)
{
    // Not collecting (legal_fps=0): nothing is looked at or saved, whatever a
    // launcher that is still open sends (review round 1).
    if (!settings_.legalFps) {
        return "{\"ok\":false,\"error\":\"not collecting\"}";
    }
    std::string parseError;
    const json::Value root = json::parse(body, parseError);
    fps_host::Row row;
    std::string why;
    if (!parseError.empty() ||
        !fps_host::check_fps(root, clean_install_id(root["installId"].as_string()), row, why)) {
        json::Value out = json::Value::object();
        out.set("ok", false);
        out.set("error", why.empty() ? std::string("bad request") : why);
        return out.serialize();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!rate_ok_locked("fps:" + peerAddress, statistics_limits::most(statistics_limits::kFpsReports, peerAddress))) {
        return "{\"ok\":false,\"error\":\"slow down\"}";
    }
    std::string error;
    if (!ensure_ready_locked(error) || !ensure_fps_tables_locked()) {
        return "{\"ok\":false,\"error\":\"not recording\"}";
    }
    // A real install that has signed in (no made-up PCs). Checked, never kept.
    std::vector<DbRow> rows;
    if (!database_.query("SELECT 1 FROM stats_install_player WHERE install_id = ? LIMIT 1", {row.installId}, rows)) {
        return "{\"ok\":false,\"error\":\"not stored\"}";
    }
    if (rows.empty()) {
        return "{\"ok\":false,\"error\":\"unknown install\"}";
    }
    const long long now = now_seconds();
    const long long week = fps_host::week_of(now);
    if (!fps_secret_locked(week)) {
        return "{\"ok\":false,\"error\":\"not stored\"}";
    }
    // 40 a day from one install, counted in memory only.
    const std::string dayKey = fps_key_locked("day|" + row.installId);
    auto& daily = fpsDaily_[dayKey];
    if (daily.first != now / kDay) {
        daily = {now / kDay, 0};
    }
    if (dayKey.empty() || daily.second >= kMostADay) {
        return "{\"ok\":false,\"error\":\"slow down\"}";
    }
    ++daily.second;
    if (fpsDaily_.size() > 20000) {
        fpsDaily_.clear();
    }
    // What the row may say about the PC (fps_host::keep_mask), checked against
    // the installs that could have sent it.
    if (!fps_facts_locked(now)) {
        return "{\"ok\":false,\"error\":\"not stored\"}";
    }
    fps_host::PcFacts facts;
    {
        const auto own = fpsFacts_.installs.find(row.installId);
        if (own != fpsFacts_.installs.end()) {
            facts.card = own->second.card;
        }
        facts.group = fps_host::size_group(row.width, row.height);
        facts.version = row.version;
    }
    // Only 5v5 and Wingman reach here (check_fps refuses every other kind).
    std::string map = row.map;
    {
        // The last 7 days of matches and installs that were on (refreshed
        // every 10 minutes).
        if (fpsHistory_.at == 0 || now - fpsHistory_.at > 600) {
            FpsHistory fresh;
            if (fps_history_locked(now - 7 * kDay, now + 1, fresh)) {
                fresh.at = now;
                fpsHistory_ = std::move(fresh);
            }
        }
        // Fewer than 5 different players of this kind lately: even without a
        // map the row would narrow to them, so it is not kept at all.
        const std::vector<fps_host::PcFacts> anyMap = fps_candidates_locked(fpsHistory_, row.kind, std::string());
        if (fps_host::players_in(anyMap) < fps_host::kSamePlayersAtLeast) {
            return "{\"ok\":true,\"kept\":false}";
        }
        // The map stays only with 5 matches on it and 5 different players
        // on it who were on (the same few could play all 5 matches).
        const std::vector<fps_host::PcFacts> onMap =
            map.empty() ? anyMap : fps_candidates_locked(fpsHistory_, row.kind, fps_host::map_family(map));
        const bool mapAllowed =
            !map.empty() &&
            fps_history_matches(fpsHistory_, row.kind, fps_host::map_family(map)) >= fps_host::kSettleAtLeast &&
            fps_host::players_in(onMap) >= fps_host::kSamePlayersAtLeast;
        const fps_host::MapAndMask chosen = fps_host::choose_map_and_mask(facts, mapAllowed, onMap, anyMap);
        if (!chosen.keepMap) {
            map.clear();
        }
        facts = fps_host::apply_mask(facts, chosen.mask);
    }
    const std::string pc = facts.card;
    // Who to count this row as: the install's player, so one player with
    // several installs is one (the install itself only if none is known).
    std::string counted = row.installId;
    {
        const auto own = fpsFacts_.installs.find(row.installId);
        if (own != fpsFacts_.installs.end() && own->second.player != 0) {
            counted = "player " + std::to_string(own->second.player);
        }
    }
    std::string gc;
    if (!row.gc.empty()) {
        std::set<std::string>& seen = fpsGcSeen_[row.gc];
        seen.insert(fps_key_locked("gc|" + counted));
        if (static_cast<long long>(seen.size()) >= fps_host::kSamePlayersAtLeast) {
            gc = row.gc;
        }
        if (fpsGcSeen_.size() > 500) {
            fpsGcSeen_.clear();
        }
    }
    // Sent twice (a renewal): the same install and match give the same key
    // this week, and the longer one stays. MariaDB sets columns left to right,
    // so "minutes" must stay the last one.
    const std::string matchKey = fps_key_locked("match|" + row.installId + "|" + std::to_string(row.startedAt));
    if (matchKey.empty()) {
        return "{\"ok\":false,\"error\":\"not stored\"}";
    }
    const long long minutes = fps_host::rounded_minutes(row.seconds);
    const bool stored = database_.execute(
        "INSERT INTO stats_fps_row (match_key, week_at, version, gc, kind, map, pc, minutes, avg_tenths, mid_tenths,"
        " low1_tenths, over33, over100, frozen, size_group, changed, battery, held, free_mb, settings)"
        " VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)"
        " ON DUPLICATE KEY UPDATE"
        " avg_tenths = IF(VALUES(minutes) >= minutes, VALUES(avg_tenths), avg_tenths),"
        " mid_tenths = IF(VALUES(minutes) >= minutes, VALUES(mid_tenths), mid_tenths),"
        " low1_tenths = IF(VALUES(minutes) >= minutes, VALUES(low1_tenths), low1_tenths),"
        " over33 = IF(VALUES(minutes) >= minutes, VALUES(over33), over33),"
        " over100 = IF(VALUES(minutes) >= minutes, VALUES(over100), over100),"
        " frozen = IF(VALUES(minutes) >= minutes, VALUES(frozen), frozen),"
        " changed = IF(VALUES(minutes) >= minutes, VALUES(changed), changed),"
        " battery = IF(VALUES(minutes) >= minutes, VALUES(battery), battery),"
        " held = IF(VALUES(minutes) >= minutes, VALUES(held), held),"
        " free_mb = IF(VALUES(minutes) >= minutes, VALUES(free_mb), free_mb),"
        " settings = IF(VALUES(minutes) >= minutes, VALUES(settings), settings),"
        " minutes = GREATEST(VALUES(minutes), minutes)",
        {matchKey, week, facts.version, gc, row.kind, map, pc, minutes, row.avg, row.mid, row.low1,
         row.over33, row.over100, row.frozen, facts.group, static_cast<long long>(row.changed ? 1 : 0),
         static_cast<long long>(row.battery ? 1 : 0), static_cast<long long>(row.held ? 1 : 0),
         fps_host::rounded_free_mb(row.freeMb), row.settings});
    if (!stored) {
        return "{\"ok\":false,\"error\":\"not stored\"}";
    }
    // For the 5 PC rule: this PC in this group, by a key of its own per group.
    if (!row.changed) {
        const std::string group = std::to_string(week) + "|" + pc + "|" + map + "|" + row.kind + "|" + facts.version;
        // Counted per player (see counted), so the 5 rule of the totals is
        // 5 different players too.
        const std::string pcKey = fps_key_locked("group|" + counted + "|" + group);
        // Which group it was first counted in, scrambled, so groups merged at
        // the week's settling never count one PC twice.
        const std::string origTag = fps_key_locked("orig|" + group);
        database_.execute("INSERT IGNORE INTO stats_fps_pc (week_at, pc, map, kind, version, secret_no, pc_key, orig_tag)"
                          " VALUES (?,?,?,?,?,?,?,?)",
                          {week, pc, map, row.kind, facts.version, fpsSecretNo_, pcKey, origTag});
    }
    return "{\"ok\":true}";
}

// Once a day from prune_locked. Rows go a whole week at a time (so a week is
// totalled once, with all its matches), and never live 90 days: see
// fps_host::clear_before. Before they go they are added to stats_fps_week.
// Matches with a setting changed on the way are left out of the totals, as
// the estimate leaves them out; held matches are counted in "held".
void StatsService::prune_fps_locked(long long now)
{
    if (!ensure_fps_tables_locked()) {
        return;
    }
    settle_fps_weeks_locked(now);
    const long long cutoff = fps_host::clear_before(now);
    std::vector<DbRow> rows;
    if (!database_.query("SELECT week_at, pc, map, kind, version, avg_tenths, low1_tenths, over33, minutes, held"
                         " FROM stats_fps_row WHERE week_at < ? AND changed = 0",
                         {cutoff}, rows)) {
        return;  // nothing deleted unless the totals could be read
    }
    std::vector<DbRow> pcRows;
    // PCs per original group and secret: a lower bound, never one PC twice.
    if (!database_.query("SELECT week_at, pc, map, kind, version, orig_tag, secret_no, COUNT(*) FROM stats_fps_pc"
                         " WHERE week_at < ? GROUP BY week_at, pc, map, kind, version, orig_tag, secret_no",
                         {cutoff}, pcRows)) {
        return;
    }
    struct Group {
        std::vector<long long> pcsPerSecret;
        long long matches = 0;
        std::vector<long long> avg;
        std::vector<long long> low1;
        long long over33 = 0;
        long long seconds = 0;
        long long held = 0;
    };
    using Key = std::tuple<long long, std::string, std::string, std::string, std::string>;
    std::map<Key, Group> groups;
    for (const DbRow& r : rows) {
        Group& g = groups[Key{std::atoll(cell(r, 0).c_str()), cell(r, 1), cell(r, 2), cell(r, 3), cell(r, 4)}];
        ++g.matches;
        g.avg.push_back(std::atoll(cell(r, 5).c_str()));
        g.low1.push_back(std::atoll(cell(r, 6).c_str()));
        g.over33 += std::atoll(cell(r, 7).c_str());
        g.seconds += std::atoll(cell(r, 8).c_str()) * 60;
        g.held += std::atoll(cell(r, 9).c_str()) != 0 ? 1 : 0;
    }
    for (const DbRow& r : pcRows) {
        const Key key{std::atoll(cell(r, 0).c_str()), cell(r, 1), cell(r, 2), cell(r, 3), cell(r, 4)};
        const auto found = groups.find(key);
        if (found != groups.end()) {
            found->second.pcsPerSecret.push_back(std::atoll(cell(r, 7).c_str()));
        }
    }
    for (const auto& [key, g] : groups) {
        const long long pcs = fps_host::sure_pc_count(g.pcsPerSecret);
        if (pcs < 5) {
            continue;  // too few players to keep without pointing at someone
        }
        const auto& [week, pc, map, kind, version] = key;
        if (!database_.execute("REPLACE INTO stats_fps_week (week_at, pc, map, kind, version, pcs, matches,"
                               " mid_avg_tenths, mid_low1_tenths, over33, seconds, held)"
                               " VALUES (?,?,?,?,?,?,?,?,?,?,?,?)",
                               {week, pc, map, kind, version, pcs, g.matches, middle(g.avg), middle(g.low1),
                                g.over33, g.seconds, g.held})) {
            return;  // try again tomorrow; nothing is deleted
        }
    }
    database_.execute("DELETE FROM stats_fps_row WHERE week_at < ?", {cutoff});
    database_.execute("DELETE FROM stats_fps_pc WHERE week_at < ?", {cutoff});
}

}  // namespace cs
