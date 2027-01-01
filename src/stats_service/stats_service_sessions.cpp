// ---------------------------------------------------------------------------
// Launcher sessions, and the steps a player takes from opening the launcher to a match.
//
// Split out of stats_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "stats_service_internal.hpp"

#include "csgo_project/statistics_limits.hpp"

namespace cs {

namespace {

// A player missing from the online list for more than this has ended their
// play session. Five minutes: a launcher restart or a short drop is the same
// sitting, a trip to the shops is not.
constexpr long long kSessionGapSeconds = 5 * 60;

std::size_t activity_index(const std::string& state)
{
    for (std::size_t i = 0; i < kActivityStateCount; ++i) {
        if (state == kActivityStates[i]) {
            return i;
        }
    }
    return kActivityStateCount - 1;  // unknown
}

}  // namespace

// ---------------------------------------------------------------------------
// Play sessions
// ---------------------------------------------------------------------------

// Notes how long each player stays, from minute to minute.
void StatsService::track_sessions_locked(const StatsMinute& m)
{
    if (firstMinuteSeen_ == 0) {
        firstMinuteSeen_ = m.minuteAt;
    }
    for (const StatsPlayerMinute& p : m.players) {
        const unsigned long long steamId = std::strtoull(p.steamId.c_str(), nullptr, 10);
        if (steamId == 0) {
            continue;
        }
        OpenSession& s = openSessions_[p.steamId];
        if (s.startedAt == 0) {
            s.startedAt = m.minuteAt;
            // Already online when this host started: the real start is not
            // known, so the length is not used for the typical session.
            s.cutShort = m.minuteAt <= firstMinuteSeen_ + 60;
        }
        s.lastMinute = m.minuteAt;
        ++s.minutes[activity_index(p.state)];
        s.lastState = p.state;
        s.lastScreen = screen_for_state(p.state, p.screen);
        if (p.pingMs >= 0 && s.pings.size() < 1440) {
            s.pings.push_back(p.pingMs);
        }
        s.worstLoss = std::max(s.worstLoss, p.lossPercent);
        if (p.country.size() == 2) {
            s.country = p.country;
        }
        if (!p.installId.empty()) {
            s.installId = p.installId;
            // Which install this account signed in on, written once.
            if (linkedInstalls_.size() > 200000) {
                linkedInstalls_.clear();
            }
            const std::string key = p.installId + ":" + p.steamId;
            if (linkedInstalls_.insert(key).second &&
                !database_.execute("INSERT IGNORE INTO stats_install_player (install_id, steam_id, first_at) VALUES (?,?,?)",
                                   {p.installId, steamId, m.minuteAt})) {
                linkedInstalls_.erase(key);  // try again next minute
            }
        }
    }
    close_sessions_locked(m.minuteAt - kSessionGapSeconds, false);
}

// Writes and forgets every session last seen before `before`.
void StatsService::close_sessions_locked(long long before, bool cutShort)
{
    for (auto it = openSessions_.begin(); it != openSessions_.end();) {
        const OpenSession& s = it->second;
        if (s.lastMinute >= before) {
            ++it;
            continue;
        }
        const unsigned long long steamId = std::strtoull(it->first.c_str(), nullptr, 10);
        long long total = 0;
        for (const int minutes : s.minutes) {
            total += minutes;
        }
        std::vector<DbValue> values = {steamId, s.startedAt, s.lastMinute + 60, total};
        for (const int minutes : s.minutes) {
            values.emplace_back(static_cast<long long>(minutes));
        }
        values.emplace_back(s.lastState);
        values.emplace_back(s.lastScreen);
        values.emplace_back(s.installId);
        values.emplace_back(static_cast<long long>((s.cutShort || cutShort) ? 1 : 0));
        // The session's typical ping (the middle value of the minutes that
        // had one), its worst loss, and the player's country.
        values.emplace_back(static_cast<long long>(s.pings.empty() ? -1 : median_and_p90(s.pings).first));
        values.emplace_back(static_cast<long long>(s.worstLoss));
        values.emplace_back(s.country);
        database_.execute(
            "INSERT INTO stats_play_session (steam_id, started_at, ended_at, minutes, in_match_min, loading_min,"
            " searching_min, game_min, active_min, background_min, minimised_min, away_min, unknown_min,"
            " last_state, last_screen, install_id, cut_short, ping_ms, loss_pct, country)"
            " VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
            values);
        it = openSessions_.erase(it);
    }
}

// A launcher says which step of signing up somebody reached, without saying who.
std::string StatsService::handle_step(const std::string& body, const std::string& peerAddress)
{
    std::string parseError;
    const json::Value root = json::parse(body, parseError);
    if (!root.is_object()) {
        return "{\"ok\":false,\"error\":\"bad request\"}";
    }
    std::string installId = root["installId"].as_string();
    for (char& c : installId) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    if (installId.size() != 32 ||
        !std::all_of(installId.begin(), installId.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; })) {
        return "{\"ok\":false,\"error\":\"bad install id\"}";
    }
    const std::string step = root["step"].as_string();
    // 22 Dec 2026: and the sign-up steps around the invitation code, sent by
    // the launcher's auth/signup-step (the same list is there).
    static const char* const kSteps[] = {"update_check",       "sign_in_shown",     "discord_link_shown",
                                         "main_screen",        "signup_shown",      "get_code_pressed",
                                         "web_verify_pressed", "code_from_link",
                                         "accept_terms_shown",
                                         "code_state_code",   "code_state_check",
                                         "code_state_staff",   "code_state_fix",    "code_state_denied",
                                         "code_pasted",        "code_tried",        "code_wrong",
                                         "code_used",          "code_expired",      "code_other_account",
                                         "code_too_many",      "signed_up",
                                         // 22 Dec 2026: the screen after a new player's first 5 matches.
                                         "fm_shown_1", "fm_shown_2", "fm_shown_3", "fm_shown_4", "fm_shown_5", "fm_play_again", "fm_back_to_party",
                "fm_bots", "fm_friend", "fm_full_stats", "fm_support", "fm_close", "fm_search_refused",
                // 27 Dec 2026: join in the launcher, no code.
                "join_shown", "join_pressed", "join_in", "join_fix", "join_review", "join_denied", "join_down"};
    if (std::none_of(std::begin(kSteps), std::end(kSteps), [&step](const char* known) { return step == known; })) {
        return "{\"ok\":false,\"error\":\"unknown step\"}";
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const long long now = now_seconds();
    auto& rate = installRate_["step:" + peerAddress];
    if (now - rate.first > 3600) {
        rate = {now, 0};
    }
    if (++rate.second > statistics_limits::most(statistics_limits::kSignUpSteps, peerAddress)) {
        return "{\"ok\":false,\"error\":\"slow down\"}";
    }
    std::string error;
    if (!ensure_ready_locked(error)) {
        return "{\"ok\":false,\"error\":\"not recording\"}";
    }
    database_.execute("INSERT IGNORE INTO stats_install_step (install_id, step, first_at) VALUES (?,?,?)",
                      {installId, step, now});
    return "{\"ok\":true}";
}

}  // namespace cs
