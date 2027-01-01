// ---------------------------------------------------------------------------
// Player reports.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

namespace cs {

// ---------------------------------------------------------------------------
// Player reports
// ---------------------------------------------------------------------------

// Saves a report about a player.
bool InventoryRepository::create_report(unsigned long long reporterSteamId, unsigned long long subjectSteamId,
                                        const std::string& reason, std::string& errorOut,
                                        const std::string& matchId)
{
    errorOut.clear();
    if (reporterSteamId == subjectSteamId) {
        errorOut = "You cannot report your own account.";
        return false;
    }
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT 1 FROM player_reports WHERE reporter_steam_id=? AND subject_steam_id=? AND resolved_at=0",
            {reporterSteamId, subjectSteamId}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    if (!rows.empty()) {
        errorOut = "You already have an open report on that player.";
        return false;
    }
    if (!database_.execute(
            "INSERT INTO player_reports (reporter_steam_id, subject_steam_id, reason, created_at, match_id)"
            " VALUES (?,?,?,?,?)",
            {reporterSteamId, subjectSteamId,
             cut_utf8_bytes(reason, 512),
             static_cast<long long>(std::time(nullptr)),
             matchId.size() > 190 ? std::string() : matchId})) {
        errorOut = database_.last_error();
        return false;
    }
    // Reported for abusive text chat (9 Dec 2026): the player's newest chat
    // messages go with the report, so staff can read what was said. The
    // report is filed either way; a failed copy is only logged.
    if (report_chat::reason_wants_chat(reason)) {
        const unsigned long long reportId = database_.last_insert_id();
        std::string chatError;
        if (!report_chat::attach_to_report(database_, reportId, subjectSteamId, chatError)) {
            log_warn("db", "Report " + std::to_string(reportId) + ": the reported player's chat could not be attached: " +
                     chatError);
        }
    }
    return true;
}

// The list of reports.
bool InventoryRepository::list_reports(std::vector<ReportRow>& reportsOut)
{
    reportsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT r.report_id, r.reporter_steam_id, COALESCE(" CS_SHOWN_NAME("pr") ",''),"
            " r.subject_steam_id, COALESCE(" CS_SHOWN_NAME("ps") ",''), r.reason, r.created_at, r.resolved_at, r.resolved_by,"
            " r.match_id,"
            " COALESCE((SELECT d.filename FROM match_demos d WHERE d.match_key = r.match_id AND r.match_id <> ''"
            "   ORDER BY d.created_at DESC LIMIT 1), ''),"
            " COALESCE((SELECT d.server_address FROM match_demos d WHERE d.match_key = r.match_id AND r.match_id <> ''"
            "   ORDER BY d.created_at DESC LIMIT 1), '') "
            "FROM player_reports r "
            "LEFT JOIN players pr ON pr.steam_id = r.reporter_steam_id "
            "LEFT JOIN players ps ON ps.steam_id = r.subject_steam_id "
            "ORDER BY (r.resolved_at=0) DESC, r.created_at DESC LIMIT 200",
            {}, rows)) {
        return false;
    }
    reportsOut.reserve(rows.size());
    for (const auto& row : rows) {
        ReportRow report;
        report.reportId = to_ull(row.columns[0]);
        report.reporterSteamId = to_ull(row.columns[1]);
        report.reporterPersona = row.columns[2].value_or("");
        // Reporter 0 is the game server itself: the automatic trolling report
        // for team kills / team damage (elo_service.cpp, player_auto_report).
        if (report.reporterSteamId == 0 && report.reporterPersona.empty()) {
            report.reporterPersona = "Game server (automatic)";
        }
        report.subjectSteamId = to_ull(row.columns[3]);
        report.subjectPersona = row.columns[4].value_or("");
        report.reason = row.columns[5].value_or("");
        report.createdAt = static_cast<std::time_t>(to_ll(row.columns[6]));
        report.resolvedAt = static_cast<std::time_t>(to_ll(row.columns[7]));
        report.resolvedBy = to_ull(row.columns[8]);
        if (row.columns.size() >= 12) {
            report.matchId = row.columns[9].value_or("");
            report.demoFile = row.columns[10].value_or("");
            report.demoServer = row.columns[11].value_or("");
        }
        reportsOut.push_back(std::move(report));
    }

    // The chat messages copied onto chat reports (9 Dec 2026). One query for
    // every listed report. A failure here leaves the list as it is: the
    // reports themselves still show.
    if (!reportsOut.empty()) {
        std::string placeholders;
        std::vector<DbValue> ids;
        ids.reserve(reportsOut.size());
        for (const ReportRow& report : reportsOut) {
            placeholders += placeholders.empty() ? "?" : ",?";
            ids.emplace_back(report.reportId);
        }
        std::vector<DbRow> chatRows;
        if (database_.query("SELECT report_id, at, name, source, team_only, match_id, map, text"
                            " FROM player_report_chat WHERE report_id IN (" + placeholders + ")"
                            " ORDER BY report_id, at, id",
                            ids, chatRows)) {
            std::unordered_map<unsigned long long, std::size_t> indexById;
            for (std::size_t i = 0; i < reportsOut.size(); ++i) {
                indexById[reportsOut[i].reportId] = i;
            }
            for (const DbRow& row : chatRows) {
                if (row.columns.size() < 8) {
                    continue;
                }
                const auto found = indexById.find(to_ull(row.columns[0]));
                if (found == indexById.end()) {
                    continue;
                }
                ReportChatLine line;
                line.at = static_cast<std::time_t>(to_ll(row.columns[1]));
                line.name = row.columns[2].value_or("");
                line.source = row.columns[3].value_or("");
                line.teamOnly = to_ll(row.columns[4]) != 0;
                line.matchId = row.columns[5].value_or("");
                line.map = row.columns[6].value_or("");
                line.text = row.columns[7].value_or("");
                reportsOut[found->second].chat.push_back(std::move(line));
            }
        }
    }
    return true;
}

// Closes a report.
bool InventoryRepository::resolve_report(unsigned long long reportId, unsigned long long resolvedBy,
                                         std::string& errorOut)
{
    errorOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT resolved_at FROM player_reports WHERE report_id=?", {reportId}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    if (rows.empty()) {
        errorOut = "That report does not exist.";
        return false;
    }
    if (to_ll(rows.front().columns[0]) != 0) {
        errorOut = "That report is already resolved.";
        return false;
    }
    if (!database_.execute(
            "UPDATE player_reports SET resolved_at=?, resolved_by=? WHERE report_id=?",
            {static_cast<long long>(std::time(nullptr)), resolvedBy, reportId})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

}  // namespace cs
