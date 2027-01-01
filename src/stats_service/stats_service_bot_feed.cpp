// ---------------------------------------------------------------------------
// The summary and the feed the Discord bot reads.
//
// Split out of stats_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "stats_service_internal.hpp"
#include "top_unboxes.hpp"

namespace cs {

// Yesterday's numbers for the Discord bot.
std::string StatsService::build_summary_locked(long long now)
{
    const long long offset = uk_offset_seconds(now);
    const long long todayStart = ((now + offset) / kDay) * kDay - offset;
    const long long from = todayStart - kDay;
    const long long to = todayStart;
    std::vector<DbRow> rows;

    json::Value out = json::Value::object();
    out.set("ok", true);
    out.set("dayStart", from);

    long long peak = 0;
    if (database_.query("SELECT COALESCE(MAX(online),0), COALESCE(SUM(searching),0), COALESCE(SUM(in_match),0),"
                        " COALESCE(SUM(servers_full),0) FROM stats_minute WHERE minute_at >= ? AND minute_at < ?",
                        {from, to}, rows) && !rows.empty()) {
        peak = to_ll(rows[0].columns[0]);
        const long long searching = to_ll(rows[0].columns[1]);
        const long long playing = to_ll(rows[0].columns[2]);
        out.set("searchingPercent", searching + playing > 0 ? (100.0 * static_cast<double>(searching) /
                                                               static_cast<double>(searching + playing)) : 0.0);
        out.set("fullServerMinutes", to_ll(rows[0].columns[3]));
    }
    out.set("peakOnline", peak);

    rows.clear();
    {
        const long long summaryDay = ((from + uk_offset_seconds(from)) / kDay) * kDay;
        if (database_.query("SELECT COUNT(*) FROM stats_player_day WHERE day_at = ?", {summaryDay}, rows) &&
            !rows.empty()) {
            out.set("uniquePlayers", to_ll(rows[0].columns[0]));
        }
    }

    rows.clear();
    if (database_.query("SELECT COUNT(DISTINCT install_id) FROM stats_install WHERE event = 'finish' AND kind = 'install'"
                        " AND at >= ? AND at < ?", {from, to}, rows) && !rows.empty()) {
        out.set("installsFinished", to_ll(rows[0].columns[0]));
    }
    rows.clear();
    if (database_.query("SELECT COUNT(*) FROM (SELECT MIN(timestamp) AS first_at FROM elo_history GROUP BY steam_id) t"
                        " WHERE first_at >= ? AND first_at < ?", {from, to}, rows) && !rows.empty()) {
        out.set("firstMatches", to_ll(rows[0].columns[0]));
    }
    rows.clear();
    std::vector<int> waits;
    if (database_.query("SELECT wait_seconds FROM stats_search WHERE outcome = 'match_found' AND ended_at >= ? AND ended_at < ?",
                        {from, to}, rows)) {
        for (const DbRow& row : rows) {
            waits.push_back(static_cast<int>(to_ll(row.columns[0])));
        }
    }
    const auto [median, p90] = median_and_p90(waits);
    out.set("medianWaitSeconds", median);
    out.set("p90WaitSeconds", p90);
    StatsMinute latest;
    {
        std::lock_guard<std::mutex> lock(bufferMutex_);
        latest = latest_;
    }
    out.set("onlineNow", latest.online);
    return out.serialize();
}

std::string StatsService::build_bot_feed_locked(
    long long now, const std::vector<std::pair<std::string, std::string>>& teamsSearchingNow,
    const json::Value& topDropsYesterday)
{
    // Everything the Discord bot posts by itself, in one answer, so the bot
    // asks once a minute and nothing else. Only figures and names that are
    // already public in the launcher, plus each player's country, which the
    // bot turns into a continent role the player can switch off.
    json::Value root = json::Value::object();
    root.set("ok", true);
    root.set("generatedAt", now);
    std::vector<DbRow> rows;

    // 1. Right now.
    {
        StatsMinute m;
        {
            std::lock_guard<std::mutex> lock(bufferMutex_);
            m = latest_;
        }
        json::Value n = json::Value::object();
        n.set("minuteAt", m.minuteAt);
        n.set("online", static_cast<long long>(m.online));
        n.set("searching", static_cast<long long>(m.searching));
        n.set("inMatch", static_cast<long long>(m.inMatch));
        n.set("serversBusy", static_cast<long long>(m.serversBusy));
        n.set("serversTotal", static_cast<long long>(m.serversTotal));
        json::Value searchingTeams = json::Value::array();
        for (const auto& [teamId, teamName] : teamsSearchingNow) {
            json::Value t = json::Value::object();
            t.set("teamId", teamId);
            t.set("name", teamName);
            searchingTeams.push_back(t);
        }
        n.set("teamsSearching", searchingTeams);
        root.set("now", n);
    }

    // Friend and creator codes staff should look at (20 Dec 2026): for a staff
    // channel only, never a public one. The last seven days; the bot keeps the
    // ids it has posted. kind: many (from the 10th paid player in 30 days,
    // with that inviter's list), part_pc (the PC matches in part), no_pc (the
    // reward waits, the PC is not known yet).
    {
        json::Value alerts = json::Value::array();
        rows.clear();
        if (database_.query("SELECT a.alert_id, a.kind, a.inviter_steam_id,"
                            " COALESCE(NULLIF(i.display_name, ''), i.persona_name, ''), a.new_steam_id,"
                            " COALESCE(NULLIF(n.display_name, ''), n.persona_name, ''), a.creator, a.paid_count,"
                            " a.created_at FROM referral_alerts a"
                            " LEFT JOIN players i ON i.steam_id = a.inviter_steam_id"
                            " LEFT JOIN players n ON n.steam_id = a.new_steam_id"
                            " WHERE a.created_at >= ? AND a.kind IN ('many', 'part_pc', 'no_pc')"
                            " ORDER BY a.alert_id DESC LIMIT 50",
                            {now - 7 * kDay}, rows)) {
            for (const DbRow& row : rows) {
                json::Value alert = json::Value::object();
                alert.set("id", text_of(row.columns[0]));
                alert.set("kind", text_of(row.columns[1]));
                alert.set("inviterId", text_of(row.columns[2]));
                alert.set("inviterName", text_of(row.columns[3]));
                alert.set("newId", text_of(row.columns[4]));
                alert.set("newName", text_of(row.columns[5]));
                alert.set("creator", to_ll(row.columns[6]) != 0);
                alert.set("paidCount", to_ll(row.columns[7]));
                alert.set("at", to_ll(row.columns[8]));
                if (text_of(row.columns[1]) == "many") {
                    json::Value players = json::Value::array();
                    std::vector<DbRow> paid;
                    if (database_.query("SELECT w.new_steam_id, COALESCE(NULLIF(p.display_name, ''), p.persona_name, '')"
                                        " FROM referral_rewards w LEFT JOIN players p ON p.steam_id = w.new_steam_id"
                                        " WHERE w.inviter_steam_id = ? AND w.paid_at >= ? AND w.paid_at <= ?"
                                        " ORDER BY w.paid_at DESC LIMIT 40",
                                        {static_cast<unsigned long long>(to_ll(row.columns[2])), to_ll(row.columns[8]) - 30 * kDay,
                                         to_ll(row.columns[8]) + 60},
                                        paid)) {
                        for (const DbRow& one : paid) {
                            json::Value player = json::Value::object();
                            player.set("steamId", text_of(one.columns[0]));
                            player.set("name", text_of(one.columns[1]));
                            players.push_back(player);
                        }
                    }
                    alert.set("players", players);
                }
                alerts.push_back(alert);
            }
        }
        root.set("referralAlerts", alerts);
    }

    // 2. League teams: members and the hours the managers painted. Read
    // fresh every time (small tables) so a new member is seen within a
    // minute. teamsKnown is false when the tables could not be read, so the
    // bot never mistakes a database hiccup for "every team disbanded".
    {
        bool known = true;
        std::map<std::string, json::Value> members;       // team id -> list
        std::map<std::string, json::Value> availability;  // team id -> list
        rows.clear();
        if (database_.query("SELECT m.team_id, m.steam_id, m.role, m.joined_at,"
                            " COALESCE(NULLIF(p.display_name, ''), p.persona_name, '')"
                            " FROM team_members m LEFT JOIN players p ON p.steam_id = m.steam_id"
                            " ORDER BY m.team_id, m.joined_at",
                            {}, rows)) {
            for (const DbRow& row : rows) {
                json::Value member = json::Value::object();
                member.set("steamId", text_of(row.columns[1]));
                member.set("role", text_of(row.columns[2]));
                member.set("joinedAt", to_ll(row.columns[3]));
                member.set("name", text_of(row.columns[4]));
                const auto slot = members.try_emplace(text_of(row.columns[0]), json::Value::array()).first;
                slot->second.push_back(member);
            }
        } else {
            known = false;
        }
        rows.clear();
        if (database_.query("SELECT team_id, day_of_week, start_minute, end_minute FROM team_availability"
                            " ORDER BY team_id, day_of_week, start_minute",
                            {}, rows)) {
            for (const DbRow& row : rows) {
                json::Value block = json::Value::object();
                block.set("day", to_ll(row.columns[1]));      // 0 = Sunday, UTC
                block.set("start", to_ll(row.columns[2]));    // minutes from 00:00 UTC
                block.set("end", to_ll(row.columns[3]));
                const auto slot = availability.try_emplace(text_of(row.columns[0]), json::Value::array()).first;
                slot->second.push_back(block);
            }
        } else {
            known = false;
        }
        json::Value teams = json::Value::array();
        rows.clear();
        if (database_.query("SELECT team_id, name, tag FROM teams WHERE disbanded_at = 0 ORDER BY team_id", {}, rows)) {
            for (const DbRow& row : rows) {
                const std::string teamId = text_of(row.columns[0]);
                json::Value team = json::Value::object();
                team.set("teamId", teamId);
                team.set("name", text_of(row.columns[1]));
                team.set("tag", text_of(row.columns[2]));
                const auto foundMembers = members.find(teamId);
                team.set("members", foundMembers == members.end() ? json::Value::array() : foundMembers->second);
                const auto foundHours = availability.find(teamId);
                team.set("availability", foundHours == availability.end() ? json::Value::array() : foundHours->second);
                teams.push_back(team);
            }
        } else {
            known = false;
        }
        root.set("teamsKnown", known);
        root.set("teams", teams);
    }

    // 3. The slow parts, reused for 10 minutes.
    if (botFeedSlowCache_.empty() || now - botFeedSlowCachedAt_ >= 600) {
        json::Value slow = json::Value::object();

        // Yesterday (the UK day that has just ended).
        {
            const long long offset = uk_offset_seconds(now);
            const long long todayStart = ((now + offset) / kDay) * kDay - offset;
            const long long from = todayStart - kDay;
            const long long to = todayStart;
            json::Value y = json::Value::object();
            y.set("dayStart", from);
            rows.clear();
            if (database_.query("SELECT COALESCE(MAX(online),0) FROM stats_minute WHERE minute_at >= ? AND minute_at < ?",
                                {from, to}, rows) && !rows.empty()) {
                y.set("peakOnline", to_ll(rows[0].columns[0]));
            }
            rows.clear();
            const long long summaryDay = ((from + uk_offset_seconds(from)) / kDay) * kDay;
            if (database_.query("SELECT COUNT(*) FROM stats_player_day WHERE day_at = ?", {summaryDay}, rows) &&
                !rows.empty()) {
                y.set("uniquePlayers", to_ll(rows[0].columns[0]));
            }
            rows.clear();
            if (database_.query("SELECT COUNT(DISTINCT match_id) FROM elo_history WHERE timestamp >= ? AND timestamp < ?",
                                {from, to}, rows) && !rows.empty()) {
                y.set("matches", to_ll(rows[0].columns[0]));
            }
            rows.clear();
            if (database_.query("SELECT COUNT(*) FROM players WHERE created_at >= ? AND created_at < ?",
                                {from, to}, rows) && !rows.empty()) {
                y.set("newPlayers", to_ll(rows[0].columns[0]));
            }
            // The five best unboxes: rarest first (99 = knife or gloves),
            // then StatTrak, then the lowest float. Boosted staff rolls are
            // left out. Yesterday does not change, so a good answer is kept
            // for the day, once anything still being written at midnight is in.
            if (botFeedUnboxesDay_ != from) {
                std::vector<TopUnbox> best;
                const bool answered = top_unboxes_of_day(
                    [this](const std::string& sql, const std::vector<DbValue>& values, std::vector<DbRow>& out) {
                        return database_.query(sql, values, out);
                    },
                    from, to, 5, best);
                botFeedUnboxes_ = json::Value::array();
                for (const TopUnbox& unbox : best) {
                    json::Value u = json::Value::object();
                    u.set("player", unbox.player);
                    u.set("item", unbox.item);
                    u.set("rarity", unbox.rarity);
                    u.set("statTrak", unbox.statTrak);
                    u.set("float", unbox.floatValue);
                    botFeedUnboxes_.push_back(u);
                }
                if (answered && now >= to + 600) {
                    botFeedUnboxesDay_ = from;
                }
            }
            y.set("topUnboxes", botFeedUnboxes_);
            // 4 Nov 2026: the best end of match drops (the inventory's
            // answer, worked out before this service's lock was taken).
            y.set("topDrops", topDropsYesterday.is_array() ? topDropsYesterday : json::Value::array());
            slow.set("yesterday", y);
        }

        // Usual players online by hour of the week, UK time, Monday first,
        // from the last 28 days (the same sum as the dashboard's peak grid).
        {
            std::array<std::array<double, 24>, 7> sum{};
            std::array<std::array<int, 24>, 7> samples{};
            rows.clear();
            if (database_.query("SELECT hour_at, avg_online FROM stats_hourly WHERE hour_at >= ?", {now - 28 * kDay},
                                rows)) {
                for (const DbRow& row : rows) {
                    const long long at = to_ll(row.columns[0]);
                    const long long local = at + uk_offset_seconds(at);
                    const std::size_t weekday = static_cast<std::size_t>(((local / kDay) + 3) % 7);  // 0 = Monday
                    const std::size_t hour = static_cast<std::size_t>((local % kDay) / 3600);
                    sum[weekday][hour] += to_double(row.columns[1]);
                    ++samples[weekday][hour];
                }
            }
            json::Value grid = json::Value::array();
            for (std::size_t d = 0; d < 7; ++d) {
                json::Value line = json::Value::array();
                for (std::size_t h = 0; h < 24; ++h) {
                    line.push_back(samples[d][h] > 0 ? sum[d][h] / samples[d][h] : 0.0);
                }
                grid.push_back(line);
            }
            slow.set("hoursMondayFirstUk", grid);
        }

        // Country of every player seen in the last 60 days (the two letters
        // their Windows is set to; never an address).
        {
            json::Value countries = json::Value::object();
            rows.clear();
            if (database_.query("SELECT steam_id, country FROM players WHERE country <> '' AND last_seen_at >= ?"
                                " ORDER BY last_seen_at DESC LIMIT 5000",
                                {now - 60 * kDay}, rows)) {
                for (const DbRow& row : rows) {
                    countries.set(text_of(row.columns[0]), text_of(row.columns[1]));
                }
            }
            slow.set("countries", countries);
        }

        // Each player's usual ping to our game servers: the middle of their
        // play sessions in the last 30 days. Our servers are in Germany, so a
        // low ping proves a player is in Europe even when their Windows is
        // still set to United States (11 Dec 2026: EU players were getting
        // the North America role). The bot uses it to correct the region.
        {
            std::map<std::string, std::vector<long long>> pingsOf;
            rows.clear();
            if (database_.query("SELECT steam_id, ping_ms FROM stats_play_session WHERE ended_at >= ? AND ping_ms >= 0",
                                {now - 30 * kDay}, rows)) {
                for (const DbRow& row : rows) {
                    pingsOf[text_of(row.columns[0])].push_back(to_ll(row.columns[1]));
                }
            }
            json::Value pings = json::Value::object();
            for (auto& [steamId, list] : pingsOf) {
                std::sort(list.begin(), list.end());
                pings.set(steamId, list[list.size() / 2]);
            }
            slow.set("pings", pings);
        }
        botFeedSlowCache_ = slow.serialize();
        botFeedSlowCachedAt_ = now;
    }
    // The cached part is JSON text already: joined in as text, not parsed.
    std::string out = root.serialize();
    if (!out.empty() && out.back() == '}' && botFeedSlowCache_.size() > 2) {
        out.pop_back();
        out += "," + botFeedSlowCache_.substr(1);
    }
    return out;
}

}  // namespace cs
