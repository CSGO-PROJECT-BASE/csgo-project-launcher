#pragma once

// Chat messages for abusive chat reports (9 Dec 2026).
//
// WHAT IT IS FOR. When a player is reported for abusive text chat, staff
// should not have to take the reporter's word for it or dig through a match
// recording. So the host keeps a short log of what players typed, and a report
// copies the reported player's last messages onto itself.
//
// WHERE THE MESSAGES COME FROM.
//  - "game": the game server plugin (chatlog.sp) sends every chat line a real
//    player sent, all chat and team chat, in small batches (plugin event
//    chat_lines, handled in elo_service.cpp).
//  - "lobby": the launcher's team chat during the map veto
//    (matchmaking_service.cpp, set_chat_recorder).
//
// HOW LONG. chat_messages is cleared after kKeepDays by the host's clear-out
// (host_upkeep.cpp). The copy a report makes (player_report_chat) stays with
// the report, so the evidence is still there when staff get to it.
//
// WHICH REPORTS. Only the ones about chat: the launcher's "Abusive text chat"
// reason, and an in-game !report whose reason talks about chat or abuse. A
// cheating report does not carry anybody's messages.
//
// Both tables are also made by InventoryRepository's schema list at connect
// and are in sql/csgo_project_schema.sql; the statements here are the
// same, for the code that may write before that has run.

#include "csgo_project/database_manager.hpp"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <string>

namespace cs {
namespace report_chat {

// Days chat_messages keeps a line before the clear-out removes it.
constexpr int kKeepDays = 7;
// How far back a report looks, and how many of the player's messages it
// copies (the newest ones).
constexpr int kLookBackDays = 3;
constexpr int kLinesPerReport = 40;
// Longest message kept, in bytes (the game's own limit is 127 characters,
// but a character can be up to four bytes).
constexpr std::size_t kMaxTextBytes = 400;

constexpr const char* kChatTableSql =
    "CREATE TABLE IF NOT EXISTS chat_messages ("
    " id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " at BIGINT NOT NULL DEFAULT 0,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " name VARCHAR(64) NOT NULL DEFAULT '',"
    " source VARCHAR(16) NOT NULL DEFAULT '',"
    " team_only TINYINT NOT NULL DEFAULT 0,"
    " match_id VARCHAR(190) NOT NULL DEFAULT '',"
    " map VARCHAR(64) NOT NULL DEFAULT '',"
    " server VARCHAR(64) NOT NULL DEFAULT '',"
    " text VARCHAR(400) NOT NULL DEFAULT '',"
    " PRIMARY KEY (id),"
    " KEY ix_chat_messages_player (steam_id, at),"
    " KEY ix_chat_messages_at (at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci";

constexpr const char* kReportChatTableSql =
    "CREATE TABLE IF NOT EXISTS player_report_chat ("
    " id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " report_id BIGINT UNSIGNED NOT NULL,"
    " at BIGINT NOT NULL DEFAULT 0,"
    " name VARCHAR(64) NOT NULL DEFAULT '',"
    " source VARCHAR(16) NOT NULL DEFAULT '',"
    " team_only TINYINT NOT NULL DEFAULT 0,"
    " match_id VARCHAR(190) NOT NULL DEFAULT '',"
    " map VARCHAR(64) NOT NULL DEFAULT '',"
    " text VARCHAR(400) NOT NULL DEFAULT '',"
    " PRIMARY KEY (id),"
    " KEY ix_player_report_chat_report (report_id, at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci";

// Cuts at a byte limit without splitting a letter in half (UTF-8).
inline std::string cut_text(const std::string& text, std::size_t maxBytes)
{
    if (text.size() <= maxBytes) {
        return text;
    }
    std::size_t end = maxBytes;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) {
        --end;
    }
    return text.substr(0, end);
}

// One line of text: no line breaks, tabs or other control characters, so a
// message can never break the admin list's one-line-per-row format.
inline std::string clean_text(const std::string& text, std::size_t maxBytes = kMaxTextBytes)
{
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7F) {
            if (!out.empty() && out.back() != ' ') {
                out.push_back(' ');
            }
            continue;
        }
        out.push_back(c);
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return cut_text(out, maxBytes);
}

// True when a report's reason is about chat, so the player's messages should
// go with it. The launcher's reason list writes "Abusive text chat" exactly
// (profile_commands.cpp, profile/report); an in-game !report is free text.
inline bool reason_wants_chat(const std::string& reason)
{
    std::string lower;
    lower.reserve(reason.size());
    for (const char c : reason) {
        lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    if (lower.find("abusive text chat") != std::string::npos) {
        return true;
    }
    if (lower.rfind("in-game report", 0) != 0) {
        return false;
    }
    static const char* const kWords[] = {"chat", "abus", "toxic", "insult", "racis", "slur", "flam", "spam"};
    return std::any_of(std::begin(kWords), std::end(kWords),
                       [&lower](const char* word) { return lower.find(word) != std::string::npos; });
}

// Copies the reported player's newest messages onto a report. False only on
// a database error (the report itself is already filed either way; a missing
// copy just means staff see "no messages found").
inline bool attach_to_report(DatabaseManager& database, unsigned long long reportId, unsigned long long subjectSteamId,
                             std::string& errorOut)
{
    errorOut.clear();
    if (reportId == 0 || subjectSteamId == 0) {
        return true;
    }
    if (!database.execute(kChatTableSql) || !database.execute(kReportChatTableSql)) {
        errorOut = database.last_error();
        return false;
    }
    const long long since = static_cast<long long>(std::time(nullptr)) - static_cast<long long>(kLookBackDays) * 86400;
    if (!database.execute(
            "INSERT INTO player_report_chat (report_id, at, name, source, team_only, match_id, map, text)"
            " SELECT ?, at, name, source, team_only, match_id, map, text FROM chat_messages"
            " WHERE steam_id = ? AND at >= ? ORDER BY at DESC, id DESC LIMIT " +
                std::to_string(kLinesPerReport),
            {reportId, subjectSteamId, since})) {
        errorOut = database.last_error();
        return false;
    }
    return true;
}

}  // namespace report_chat
}  // namespace cs
