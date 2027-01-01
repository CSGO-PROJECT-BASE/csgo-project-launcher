// The team service: its door, settings, seasons and timer. What other files
// may use from here is listed in team_service.hpp.

#include "csgo_project/team_service.hpp"
#include "csgo_project/secret_compare.hpp"

#include "csgo_project/launcher_log.hpp"
#include "csgo_project/team_config.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <exception>

namespace cs {

namespace {

constexpr int kTickSeconds = 15;
constexpr long long kMaintainIntervalSeconds = 10;
constexpr long long kPruneIntervalSeconds = 3600;
constexpr long long kNotificationRetentionSeconds = 30LL * 86400LL;

unsigned long long id_of(const json::Value& value)
{
    if (value.is_string()) {
        return std::strtoull(value.as_string().c_str(), nullptr, 10);
    }
    if (value.is_number()) {
        return static_cast<unsigned long long>(value.as_integer(0));
    }
    return 0;
}

long long time_of(const json::Value& value)
{
    if (value.is_string()) {
        return std::strtoll(value.as_string().c_str(), nullptr, 10);
    }
    return value.as_integer(0);
}

std::string trimmed(std::string text)
{
    while (!text.empty() && (text.back() == ' ' || text.back() == '\n' || text.back() == '\r' ||
                             text.back() == '\t')) {
        text.pop_back();
    }
    std::size_t lead = 0;
    while (lead < text.size() && (text[lead] == ' ' || text[lead] == '\t')) {
        ++lead;
    }
    return text.substr(lead);
}

/** "Season 7" -> 7; anything else -> 0. */
int season_number_of(const std::string& name)
{
    const std::string prefix = "Season ";
    if (name.rfind(prefix, 0) != 0) {
        return 0;
    }
    char* end = nullptr;
    const long long parsed = std::strtoll(name.c_str() + prefix.size(), &end, 10);
    if (end == nullptr || *end != '\0' || parsed <= 0) {
        return 0;
    }
    return static_cast<int>(parsed);
}

}  // namespace

// ---------------------------------------------------------------------------
// Config view
// ---------------------------------------------------------------------------

bool TeamService::Config::b(const std::string& key) const
{
    return i(key) != 0;
}

long long TeamService::Config::i(const std::string& key) const
{
    const auto it = values.find(key);
    if (it != values.end() && !it->second.empty()) {
        return std::strtoll(it->second.c_str(), nullptr, 10);
    }
    if (const team_config::KeyDef* def = team_config::find(key)) {
        return std::strtoll(def->defaultValue, nullptr, 10);
    }
    return 0;
}

std::string TeamService::Config::s(const std::string& key) const
{
    const auto it = values.find(key);
    if (it != values.end()) {
        return it->second;
    }
    if (const team_config::KeyDef* def = team_config::find(key)) {
        return def->defaultValue;
    }
    return std::string();
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

TeamService::~TeamService()
{
    stop();
}

void TeamService::configure(const std::filesystem::path& configDirectory)
{
    std::lock_guard<std::mutex> lock(mutex_);
    DatabaseSettings settings = load_database_settings(configDirectory / "csgo_project_db.cfg");
    apiToken_ = settings.apiToken;
    league_.configure(settings, configDirectory / "league_waiting.json");
    repository_.configure(std::move(settings));
}

void TeamService::set_logger(Logger logger)
{
    std::lock_guard<std::mutex> lock(mutex_);
    league_.set_logger(logger);
    logger_ = std::move(logger);
}

void TeamService::set_broadcaster(Broadcaster broadcaster)
{
    std::lock_guard<std::mutex> lock(mutex_);
    broadcaster_ = std::move(broadcaster);
}

void TeamService::log(const std::string& line) const
{
    if (logger_) {
        logger_("[team] " + line);
    } else {
        log_info("team", line);
    }
}

void TeamService::start()
{
    if (running_.exchange(true)) {
        return;
    }
    league_.start();
    tickThread_ = std::thread([this] { tick_loop(); });
}

void TeamService::stop()
{
    if (!running_.exchange(false)) {
        return;
    }
    {
        // Taking the lock before the notify closes the gap between the tick
        // thread testing running_ and going to sleep: it is either still
        // inside maintain (and sees false on its next test) or already
        // waiting (and is woken). Without this a stop() could sit through
        // one whole tick interval.
        std::lock_guard<std::mutex> lock(mutex_);
    }
    tickWake_.notify_all();
    if (tickThread_.joinable()) {
        tickThread_.join();
    }
    league_.stop();
}

// The team service's own thread: ends seasons, starts planned matches, pays
// rewards.
void TeamService::tick_loop()
{
    std::unique_lock<std::mutex> lock(mutex_);
    while (running_.load()) {
        const long long now = static_cast<long long>(std::time(nullptr));
        std::string error;
        // A bare std::thread: a throw out of here would be std::terminate for
        // the whole host. One failed tick is logged; the next one retries.
        try {
            // 10 Nov 2026 (round 2): what matchmaking holds for the Major, read
            // with the lock let go (matchmaking calls into this service while
            // holding its own lock, so never the other way round under mutex_).
            {
                lock.unlock();
                MajorLiveProvider live;
                {
                    std::lock_guard<std::mutex> providerLock(providerMutex_);
                    live = majorLiveProvider_;
                }
                MajorLiveView view;
                bool got = false;
                if (live) {
                    try {
                        view = live();
                        got = true;
                    } catch (...) {
                    }
                }
                lock.lock();
                if (got) {
                    majorLive_ = std::move(view);
                    majorLiveAt_ = static_cast<long long>(std::time(nullptr));
                }
            }
            if (!running_.load()) {
                break;
            }
            if (repository_.ensure_connected(error)) {
                maintain_locked(now);
            }
            // 10 Nov 2026 (round 2): searches the Major wants switched over to
            // their match, sent with the lock let go for the same reason.
            if (!pendingMajorRetags_.empty()) {
                std::vector<MajorRetag> due;
                due.swap(pendingMajorRetags_);
                MajorRetagHandler retag;
                {
                    std::lock_guard<std::mutex> providerLock(providerMutex_);
                    retag = majorRetagHandler_;
                }
                if (retag) {
                    lock.unlock();
                    std::vector<std::string> switched;
                    for (const MajorRetag& one : due) {
                        try {
                            if (retag(one.teamId, one.opponentTeamId, one.majorKey, one.bestOf, one.seed)) {
                                switched.push_back(one.teamId + " -> " + one.majorKey);
                            }
                        } catch (...) {
                        }
                    }
                    lock.lock();
                    for (const std::string& line : switched) {
                        log("Major: a team already searching was switched to its Major match (" + line + ")");
                    }
                }
            }
            // 7 Oct 2026: anything maintenance wants the launchers told is
            // sent with the lock let go, like everywhere else (BroadcastLock).
            if (!pendingBroadcasts_.empty()) {
                std::vector<std::pair<std::string, std::string>> due;
                due.swap(pendingBroadcasts_);
                const Broadcaster broadcaster = broadcaster_;
                if (broadcaster) {
                    lock.unlock();
                    try {
                        for (const auto& message : due) {
                            broadcaster(message.first, message.second);
                        }
                    } catch (...) {
                    }
                    lock.lock();
                }
            }
        } catch (const std::exception& exception) {
            log(std::string("Team maintenance tick failed: ") + exception.what());
        } catch (...) {
            log("Team maintenance tick failed.");
        }
        tickWake_.wait_for(lock, std::chrono::seconds(kTickSeconds), [this] { return !running_.load(); });
    }
}

// ---------------------------------------------------------------------------
// Replies
// ---------------------------------------------------------------------------

TeamHttpReply TeamService::ok(json::Value result) const
{
    result.set("ok", true);
    TeamHttpReply reply;
    reply.status = 200;
    reply.body = result.serialize();
    return reply;
}

TeamHttpReply TeamService::fail(int status, const std::string& message) const
{
    json::Value result = json::Value::object();
    result.set("ok", false);
    result.set("error", message);
    TeamHttpReply reply;
    reply.status = status;
    reply.body = result.serialize();
    return reply;
}

TeamHttpReply TeamService::not_found() const
{
    // The coordinator's own not-found body, byte for byte: a gated caller
    // must not be able to tell this route from one that does not exist.
    TeamHttpReply reply;
    reply.status = 404;
    reply.body = "{\"ok\":false,\"error\":\"not_found\"}";
    return reply;
}

void TeamService::broadcast_locked(const std::string& scope, const json::Value& extra)
{
    if (!broadcaster_) {
        return;
    }
    json::Value payload = extra.is_object() ? extra : json::Value::object();
    payload.set("scope", scope);
    // 7 Oct 2026: noted here, sent when the lock is let go (BroadcastLock).
    pendingBroadcasts_.emplace_back("team.update", payload.serialize());
}

TeamService::BroadcastLock::BroadcastLock(TeamService& service)
    : owner(service)
{
    owner.mutex_.lock();
}

TeamService::BroadcastLock::~BroadcastLock()
{
    std::vector<std::pair<std::string, std::string>> due;
    due.swap(owner.pendingBroadcasts_);
    const Broadcaster broadcaster = due.empty() ? Broadcaster() : owner.broadcaster_;
    owner.mutex_.unlock();
    if (!broadcaster) {
        return;
    }
    // A destructor must not throw; a message that cannot be sent only means
    // a launcher waits for its next ordinary refresh.
    try {
        for (const auto& message : due) {
            broadcaster(message.first, message.second);
        }
    } catch (...) {
    }
}

// ---------------------------------------------------------------------------
// Authorisation and the gate
// ---------------------------------------------------------------------------

bool TeamService::load_config_locked(Config& configOut)
{
    if (!repository_.load_config(configOut.values)) {
        return false;
    }
    // 8 Oct 2026: team_ranked_min_matches became team_reward_min_matches (it
    // gates the season prize now, not the ranking). A host whose table still
    // holds the old key keeps the number it set.
    const auto old = configOut.values.find("team_ranked_min_matches");
    if (old != configOut.values.end() && !configOut.values.count("team_reward_min_matches")) {
        configOut.values["team_reward_min_matches"] = old->second;
    }
    return true;
}

bool TeamService::gate_passes(const Config& config, const TeamAdminFlags& admin) const
{
    if (config.b("team_mode_enabled")) {
        return true;
    }
    return config.b("team_mode_admin_preview") && admin.isAdmin;
}

// Identity + gate. Fills `callerOut`; on failure `replyOut` is the answer.
bool TeamService::authorise(const json::Value& root, Access access, Caller& callerOut, TeamHttpReply& replyOut)
{
    callerOut = Caller{};
    callerOut.now = static_cast<long long>(std::time(nullptr));

    if (apiToken_.empty()) {
        replyOut = fail(503, "Team service disabled (no api_token configured on the host).");
        return false;
    }
    if (!secret_matches(root["token"].as_string(), apiToken_)) {
        replyOut = fail(401, "Invalid access token.");
        return false;
    }
    std::string connectError;
    if (!repository_.ensure_connected(connectError)) {
        replyOut = fail(503, connectError);
        return false;
    }

    callerOut.steamId = id_of(root["steam"]);
    if (callerOut.steamId == 0) {
        replyOut = fail(401, "No player identity on the request.");
        return false;
    }
    std::string storedToken;
    if (!repository_.get_player_auth_token(callerOut.steamId, storedToken)) {
        replyOut = fail(503, "Identity lookup failed: " + repository_.last_error());
        return false;
    }
    const std::string presented = root["ptoken"].as_string();
    if (storedToken.empty() || presented.empty() || presented != storedToken) {
        replyOut = fail(401, "Identity token mismatch - load the inventory first to register this launcher.");
        return false;
    }
    if (!repository_.get_admin_flags(callerOut.steamId, callerOut.admin)) {
        replyOut = fail(503, "Admin lookup failed: " + repository_.last_error());
        return false;
    }
    if (!repository_.is_player_banned(callerOut.steamId, callerOut.now, callerOut.banned)) {
        replyOut = fail(503, "Ban lookup failed: " + repository_.last_error());
        return false;
    }
    if (!load_config_locked(callerOut.config)) {
        replyOut = fail(503, "Config read failed: " + repository_.last_error());
        return false;
    }
    callerOut.params = root["p"].is_object() ? root["p"] : json::Value::object();

    if (access == Access::Identity) {
        // Identified, nothing more: `features` decides for itself what this
        // caller may be told.
        return true;
    }

    if (access == Access::ControlPlane) {
        // The gate's own controls: admins with the item/season authority,
        // whatever the gate says -- this is how it gets turned on.
        if (!callerOut.admin.isAdmin || !callerOut.admin.spawnItems) {
            replyOut = not_found();
            return false;
        }
        return true;
    }

    if (!gate_passes(callerOut.config, callerOut.admin)) {
        replyOut = not_found();
        return false;
    }
    if (callerOut.banned) {
        replyOut = fail(403, "This account is banned.");
        return false;
    }
    repository_.touch_last_seen(callerOut.steamId, callerOut.now);
    return true;
}

// ---------------------------------------------------------------------------
// Dispatch
// ---------------------------------------------------------------------------

// Every team request comes in here and goes to the right function.
TeamHttpReply TeamService::handle(const std::string& action, const std::string& body)
{
    std::string parseError;
    const json::Value root = json::parse(body.empty() ? "{}" : body, parseError);
    if (!parseError.empty() || !root.is_object()) {
        return fail(400, "The request body could not be read.");
    }

    // Anything that reaches back into matchmaking is read BEFORE mutex_ is
    // taken: matchmaking calls on_team_lobby while holding its own lock, so
    // a call the other way from under mutex_ would be the classic cycle.
    int teamsSearching = 0;
    std::vector<std::pair<std::string, std::string>> mapPool;
    {
        TeamsSearchingProvider searching;
        MapPoolProvider pool;
        {
            std::lock_guard<std::mutex> lock(providerMutex_);
            searching = teamsSearchingProvider_;
            pool = mapPoolProvider_;
        }
        if (searching) teamsSearching = searching();
        if (pool) mapPool = pool();
    }

    BroadcastLock lock(*this);  // 7 Oct 2026: was a plain lock; this one sends the broadcasts after unlocking

    // Control plane first: reachable to admins regardless of the gate.
    const bool controlPlane = action == "admin_config" || action == "admin_config_set" ||
                              action == "admin_wipe";
    // `features` authenticates like everything else but answers for everyone:
    // "no" is a valid answer and is what a gated launcher renders nothing on.
    Caller caller;
    TeamHttpReply refusal;
    if (action == "features") {
        if (!authorise(root, Access::Identity, caller, refusal)) {
            return refusal;
        }
        return act_features(caller);
    }

    if (!authorise(root, controlPlane ? Access::ControlPlane : Access::Gated, caller, refusal)) {
        return refusal;
    }
    caller.teamsSearching = teamsSearching;
    caller.mapPool = std::move(mapPool);
    // Every other "admin_" action is behind the gate AND needs the admin's
    // item/season authority. A player who guesses the name gets the same
    // 404 the gate gives, not a different sentence to learn from.
    if (action.rfind("admin_", 0) == 0 && !controlPlane &&
        (!caller.admin.isAdmin || !caller.admin.spawnItems)) {
        return not_found();
    }

    // Lazy maintenance: a season boundary is OBSERVED as well as ticked, so a
    // host whose tick thread is not running still rolls over on the next read.
    if (caller.now - lastMaintainedAt_ >= kMaintainIntervalSeconds) {
        maintain_locked(caller.now);
    }

    if (action == "admin_config") return act_admin_config(caller);
    if (action == "admin_config_set") return act_admin_config_set(caller);
    if (action == "admin_wipe") return act_admin_wipe(caller);
    if (action == "admin_seasons") return act_admin_seasons(caller);
    if (action == "admin_season_create") return act_admin_season_create(caller);
    if (action == "admin_season_update") return act_admin_season_update(caller);
    if (action == "admin_season_delete") return act_admin_season_delete(caller);
    if (action == "seasons") return act_seasons(caller);

    // Step 2: teams, joining, LFT.
    if (action == "home") return act_home(caller);
    if (action == "team_get") return act_team_get(caller);
    if (action == "team_list") return act_team_list(caller);
    if (action == "team_of") return act_team_of(caller);
    if (action == "team_create") return act_team_create(caller);
    if (action == "team_rename") return act_team_rename(caller);
    if (action == "team_logo_set") return act_team_logo_set(caller);
    if (action == "team_logo_clear") return act_team_logo_clear(caller);
    if (action == "team_disband") return act_team_disband(caller);
    if (action == "team_transfer") return act_team_transfer(caller);
    if (action == "team_role") return act_team_role(caller);
    if (action == "team_kick") return act_team_kick(caller);
    if (action == "team_leave") return act_team_leave(caller);
    if (action == "team_claim") return act_team_claim(caller);
    if (action == "request_create") return act_request_create(caller);
    if (action == "request_cancel") return act_request_cancel(caller);
    if (action == "request_resolve") return act_request_resolve(caller);
    if (action == "invite_create") return act_invite_create(caller);
    if (action == "invite_cancel") return act_invite_cancel(caller);
    if (action == "invite_resolve") return act_invite_resolve(caller);
    if (action == "lft_set") return act_lft_set(caller);
    if (action == "lft_list") return act_lft_list(caller);
    if (action == "player_search") return act_player_search(caller);
    if (action == "admin_teams") return act_admin_teams(caller);
    if (action == "admin_team_action") return act_admin_team_action(caller);

    // Step 3: matches, leaderboard, stats, availability.
    if (action == "leaderboard") return act_leaderboard(caller);
    if (action == "team_stats") return act_team_stats(caller);
    if (action == "team_matches") return act_team_matches(caller);
    if (action == "league_matches") return act_league_matches(caller);
    if (action == "match_get") return act_match_get(caller);
    if (action == "availability_get") return act_availability_get(caller);
    if (action == "availability_set") return act_availability_set(caller);
    // 24 Dec 2026 (the owner: "Gone"): team challenges and matches booked for a
    // set time are out. An older launcher that still asks is told so in
    // plain words: the list is simply empty, and anything else is refused.
    // Old rows in team_scheduled_challenges are left as they are.
    if (action == "challenges_upcoming") {
        json::Value result = json::Value::object();
        result.set("available", false);
        result.set("matches", json::Value::array());
        result.set("now", caller.now);
        return ok(std::move(result));
    }
    if (action == "challenge_create" || action == "challenge_respond" || action == "challenge_schedule" ||
        action == "challenge_schedule_respond") {
        return fail(410, "Team challenges and booked team matches have ended. Major matches are on the Play page.");
    }
    if (action == "admin_match_void") return act_admin_match_void(caller);
    if (action == "admin_points_adjust") return act_admin_points_adjust(caller);

    // League rewards (8 Oct 2026).
    if (action == "rewards") return act_rewards(caller);
    if (action == "admin_rewards_set") return act_admin_rewards_set(caller);
    if (action == "admin_rewards_pay") return act_admin_rewards_pay(caller);
    if (action == "admin_reward_grants") return act_admin_reward_grants(caller);
    if (action == "admin_reward_grant_check") return act_admin_reward_grant_check(caller);

    // The Major (10 Nov 2026).
    if (action == "major_state") return act_major_state(caller);
    if (action == "major_times_set") return act_major_times_set(caller);
    if (action == "admin_major_action") return act_admin_major_action(caller);

    return not_found();
}

// ---------------------------------------------------------------------------
// features
// ---------------------------------------------------------------------------

// Actions (all under mutex_).
TeamHttpReply TeamService::act_features(const Caller& caller)
{
    json::Value result = json::Value::object();
    const bool passes = gate_passes(caller.config, caller.admin) && !caller.banned;
    result.set("teamMode", passes);
    result.set("isAdmin", caller.admin.isAdmin);
    if (caller.admin.isAdmin) {
        // Only admins learn WHY: the flags advertise a feature nobody else
        // should know exists yet.
        result.set("enabled", caller.config.b("team_mode_enabled"));
        result.set("adminPreview", caller.config.b("team_mode_admin_preview"));
        result.set("canAdmin", caller.admin.spawnItems);
        result.set("canCredit", caller.admin.creditWallet);
    }
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// admin_config / admin_config_set / admin_wipe
// ---------------------------------------------------------------------------

// Staff request: the settings.
TeamHttpReply TeamService::act_admin_config(const Caller& caller)
{
    json::Value keys = json::Value::array();
    for (const team_config::KeyDef& def : team_config::kKeys) {
        json::Value entry = json::Value::object();
        entry.set("key", def.key);
        entry.set("kind", def.kind == team_config::Kind::Bool ? "bool"
                          : def.kind == team_config::Kind::Int ? "int"
                                                               : "text");
        entry.set("value", caller.config.s(def.key));
        entry.set("defaultValue", def.defaultValue);
        entry.set("min", def.minValue);
        entry.set("max", def.maxValue);
        entry.set("group", def.group);
        entry.set("description", def.description);
        keys.push_back(std::move(entry));
    }
    json::Value result = json::Value::object();
    result.set("keys", std::move(keys));
    result.set("enabled", caller.config.b("team_mode_enabled"));
    result.set("adminPreview", caller.config.b("team_mode_admin_preview"));
    long long teams = 0;
    repository_.count_active_teams(teams);
    result.set("activeTeams", teams);
    return ok(std::move(result));
}

// Staff request: change a setting.
TeamHttpReply TeamService::act_admin_config_set(const Caller& caller)
{
    const std::string key = caller.params["key"].as_string();
    const team_config::KeyDef* def = team_config::find(key);
    if (def == nullptr) {
        return fail(400, "Unknown setting.");
    }
    std::string raw;
    if (caller.params["value"].is_bool()) {
        raw = caller.params["value"].as_bool() ? "1" : "0";
    } else if (caller.params["value"].is_number()) {
        raw = std::to_string(caller.params["value"].as_integer(0));
    } else {
        raw = caller.params["value"].as_string();
    }
    std::string stored;
    std::string error;
    if (!team_config::normalise(*def, raw, stored, error)) {
        return fail(400, error);
    }
    const std::string before = caller.config.s(key);
    if (!repository_.set_config(key, stored, caller.steamId)) {
        return fail(503, "The setting could not be saved: " + repository_.last_error());
    }
    repository_.audit_admin_action(caller.steamId, "team_config", 0,
                                   key + ": '" + before + "' -> '" + stored + "'");
    log("config " + key + " set to '" + stored + "' by " + std::to_string(caller.steamId));
    if (key == "team_mode_enabled" || key == "team_mode_admin_preview") {
        // Every launcher re-asks /features: the sidebar appears or vanishes.
        broadcast_locked("features", json::Value::object());
    } else {
        broadcast_locked("config", json::Value::object());
    }
    json::Value result = json::Value::object();
    result.set("key", key);
    result.set("value", stored);
    return ok(std::move(result));
}

TeamHttpReply TeamService::act_admin_wipe(const Caller& caller)
{
    // Double confirmation is the PANEL's job (type WIPE, then confirm); the
    // host's part is refusing anything that does not carry the typed word,
    // so a stray click on a stale page cannot reach the DELETEs.
    if (caller.params["confirm"].as_string() != "WIPE") {
        return fail(400, "Type WIPE to confirm.");
    }
    if (caller.config.b("team_mode_enabled")) {
        return fail(409, "Turn the public switch off before wiping: this is for clearing test data.");
    }
    TeamWipeSummary summary;
    std::string error;
    if (!repository_.wipe_all(summary, error)) {
        return fail(503, "The wipe failed and was rolled back: " + error);
    }
    const std::string detail = "teams=" + std::to_string(summary.teams) +
                               " members=" + std::to_string(summary.members) +
                               " requests=" + std::to_string(summary.requests) +
                               " invites=" + std::to_string(summary.invites) +
                               " seasons=" + std::to_string(summary.seasons) +
                               " matches=" + std::to_string(summary.matches) +
                               " majors=" + std::to_string(summary.majors);
    repository_.audit_admin_action(caller.steamId, "team_wipe", 0, detail);
    log("WIPED team mode data by " + std::to_string(caller.steamId) + ": " + detail);
    broadcast_locked("wipe", json::Value::object());
    json::Value result = json::Value::object();
    result.set("teams", summary.teams);
    result.set("members", summary.members);
    result.set("requests", summary.requests);
    result.set("invites", summary.invites);
    result.set("seasons", summary.seasons);
    result.set("matches", summary.matches);
    result.set("majors", summary.majors);
    result.set("message", "Team mode data wiped: " + detail);
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// Seasons
// ---------------------------------------------------------------------------

json::Value TeamService::season_json(const TeamSeasonRow& season) const
{
    json::Value entry = json::Value::object();
    entry.set("seasonId", std::to_string(season.seasonId));
    entry.set("name", season.name);
    entry.set("startsAt", season.startsAt);
    entry.set("endsAt", season.endsAt);
    entry.set("status", season.status);
    entry.set("majorId", std::to_string(season.majorId));
    entry.set("createdAt", season.createdAt);
    entry.set("createdBy", std::to_string(season.createdBy));
    entry.set("updatedAt", season.updatedAt);
    entry.set("updatedBy", std::to_string(season.updatedBy));
    // 24 Dec 2026: ended, but its last league matches are still being counted.
    entry.set("counting", countingSeasons_.count(season.seasonId) != 0);
    const auto note = closeNotes_.find(season.seasonId);
    entry.set("closeNote", note == closeNotes_.end() ? std::string() : note->second);
    return entry;
}

TeamHttpReply TeamService::act_admin_seasons(const Caller& caller)
{
    std::vector<TeamSeasonRow> seasons;
    if (!repository_.list_seasons(seasons)) {
        return fail(503, "Season read failed: " + repository_.last_error());
    }
    json::Value list = json::Value::array();
    for (const TeamSeasonRow& season : seasons) {
        list.push_back(season_json(season));
    }
    json::Value result = json::Value::object();
    result.set("seasons", std::move(list));
    result.set("now", caller.now);
    result.set("defaultLengthDays", caller.config.i("team_season_length_days"));
    result.set("rolloverActive", caller.config.b("team_mode_enabled") || caller.config.b("team_mode_admin_preview"));
    return ok(std::move(result));
}

namespace {

/**
 * The window rules every create/update goes through. `seasons` is the full
 * list; `selfId` is the row being edited (0 for a new one).
 */
bool validate_season_window(const std::vector<TeamSeasonRow>& seasons, unsigned long long selfId,
                            const std::string& name, long long startsAt, long long endsAt,
                            std::string& errorOut)
{
    if (name.empty() || name.size() > 64) {
        errorOut = "A season needs a name of up to 64 characters.";
        return false;
    }
    if (startsAt <= 0 || endsAt <= 0) {
        errorOut = "A season needs a start and an end.";
        return false;
    }
    if (endsAt - startsAt < 86400) {
        errorOut = "A season must last at least one day.";
        return false;
    }
    for (const TeamSeasonRow& other : seasons) {
        if (other.seasonId == selfId) {
            continue;
        }
        if (startsAt < other.endsAt && other.startsAt < endsAt) {
            errorOut = "That window overlaps " + other.name + ".";
            return false;
        }
        if (other.name == name) {
            errorOut = "There is already a season called " + name + ".";
            return false;
        }
    }
    return true;
}

}  // namespace

// Staff request: make a season.
TeamHttpReply TeamService::act_admin_season_create(const Caller& caller)
{
    std::vector<TeamSeasonRow> seasons;
    if (!repository_.list_seasons(seasons)) {
        return fail(503, "Season read failed: " + repository_.last_error());
    }
    std::string name = trimmed(caller.params["name"].as_string());
    long long startsAt = time_of(caller.params["startsAt"]);
    long long endsAt = time_of(caller.params["endsAt"]);
    const long long lengthDays = caller.params.has("lengthDays")
        ? caller.params["lengthDays"].as_integer(0)
        : caller.config.i("team_season_length_days");

    // Defaults an admin can lean on: no start = when the latest season ends
    // (or now, for the very first); no end = start + the configured length;
    // no name = "Season N+1".
    TeamSeasonRow latest;
    bool hasLatest = false;
    repository_.latest_season(latest, hasLatest);
    if (startsAt <= 0) {
        startsAt = hasLatest && latest.endsAt > caller.now ? latest.endsAt : caller.now;
    }
    if (endsAt <= 0) {
        endsAt = startsAt + (lengthDays > 0 ? lengthDays : 90) * 86400LL;
    }
    if (name.empty()) {
        int highest = 0;
        for (const TeamSeasonRow& season : seasons) {
            highest = std::max(highest, season_number_of(season.name));
        }
        name = "Season " + std::to_string(highest + 1);
    }
    std::string error;
    if (!validate_season_window(seasons, 0, name, startsAt, endsAt, error)) {
        return fail(400, error);
    }

    std::string status = "upcoming";
    if (endsAt <= caller.now) {
        status = "finished";
    } else if (startsAt <= caller.now) {
        for (const TeamSeasonRow& season : seasons) {
            if (season.status == "running") {
                return fail(409, season.name + " is already running; end it first or start this one later.");
            }
        }
        status = "running";
    }

    TeamSeasonRow created;
    if (!repository_.create_season(name, startsAt, endsAt, status, caller.steamId, caller.now, created, error)) {
        return fail(503, error);
    }
    repository_.audit_admin_action(caller.steamId, "team_season_create", 0,
                                   "season=" + std::to_string(created.seasonId) + " name=" + name + " " +
                                       std::to_string(startsAt) + "->" + std::to_string(endsAt) + " " + status);
    log("season '" + name + "' created (" + status + ") by " + std::to_string(caller.steamId));
    broadcast_locked("seasons", json::Value::object());
    json::Value result = json::Value::object();
    result.set("season", season_json(created));
    result.set("message", name + " " + (status == "running" ? "is running now." : status == "upcoming" ? "starts when its window opens." : "was recorded as finished."));
    return ok(std::move(result));
}

// Staff request: change a season.
TeamHttpReply TeamService::act_admin_season_update(const Caller& caller)
{
    const unsigned long long seasonId = id_of(caller.params["seasonId"]);
    TeamSeasonRow season;
    bool found = false;
    if (!repository_.get_season(seasonId, season, found)) {
        return fail(503, "Season read failed: " + repository_.last_error());
    }
    if (!found) {
        return fail(404, "That season does not exist.");
    }
    std::vector<TeamSeasonRow> seasons;
    if (!repository_.list_seasons(seasons)) {
        return fail(503, "Season read failed: " + repository_.last_error());
    }
    const std::string name = caller.params.has("name") ? trimmed(caller.params["name"].as_string()) : season.name;
    const long long startsAt = caller.params.has("startsAt") ? time_of(caller.params["startsAt"]) : season.startsAt;
    const long long endsAt = caller.params.has("endsAt") ? time_of(caller.params["endsAt"]) : season.endsAt;
    std::string error;
    if (!validate_season_window(seasons, seasonId, name, startsAt, endsAt, error)) {
        return fail(400, error);
    }
    if (season.status == "running" && startsAt > caller.now) {
        return fail(400, "A running season cannot start in the future; edit its end instead.");
    }
    if (season.status == "finished" && (startsAt != season.startsAt || endsAt != season.endsAt)) {
        return fail(400, "A finished season's window is history; only its name can change.");
    }
    if (season.status == "upcoming" && startsAt <= caller.now) {
        for (const TeamSeasonRow& other : seasons) {
            if (other.seasonId != seasonId && other.status == "running") {
                return fail(409, other.name + " is running; this one cannot start yet.");
            }
        }
    }
    if (!repository_.update_season(seasonId, name, startsAt, endsAt, caller.steamId, caller.now)) {
        return fail(503, "The season could not be saved: " + repository_.last_error());
    }
    repository_.audit_admin_action(caller.steamId, "team_season_edit", 0,
                                   "season=" + std::to_string(seasonId) + " name=" + name + " " +
                                       std::to_string(startsAt) + "->" + std::to_string(endsAt));
    log("season " + std::to_string(seasonId) + " edited by " + std::to_string(caller.steamId));
    // An end moved into the past finishes it on this very call rather than
    // fifteen seconds later; an upcoming season whose start was moved into
    // the past begins now. Both are what "edit start/end dates" means.
    maintain_locked(caller.now);
    broadcast_locked("seasons", json::Value::object());
    TeamSeasonRow updated;
    repository_.get_season(seasonId, updated, found);
    json::Value result = json::Value::object();
    result.set("season", season_json(found ? updated : season));
    result.set("message", name + " saved.");
    return ok(std::move(result));
}

// Staff request: remove a season.
TeamHttpReply TeamService::act_admin_season_delete(const Caller& caller)
{
    const unsigned long long seasonId = id_of(caller.params["seasonId"]);
    TeamSeasonRow season;
    bool found = false;
    if (!repository_.get_season(seasonId, season, found)) {
        return fail(503, "Season read failed: " + repository_.last_error());
    }
    if (!found) {
        return fail(404, "That season does not exist.");
    }
    if (season.status == "running") {
        return fail(409, "That is the season running right now.");
    }
    std::string error;
    if (!repository_.delete_season(seasonId, error)) {
        return fail(409, error);
    }
    repository_.audit_admin_action(caller.steamId, "team_season_delete", 0,
                                   "season=" + std::to_string(seasonId) + " name=" + season.name);
    log("season '" + season.name + "' deleted by " + std::to_string(caller.steamId));
    broadcast_locked("seasons", json::Value::object());
    json::Value result = json::Value::object();
    result.set("message", season.name + " deleted.");
    return ok(std::move(result));
}

// Request: the seasons.
TeamHttpReply TeamService::act_seasons(const Caller& caller)
{
    std::vector<TeamSeasonRow> seasons;
    if (!repository_.list_seasons(seasons)) {
        return fail(503, "Season read failed: " + repository_.last_error());
    }
    json::Value list = json::Value::array();
    json::Value current = json::Value();
    for (const TeamSeasonRow& season : seasons) {
        json::Value entry = json::Value::object();
        entry.set("seasonId", std::to_string(season.seasonId));
        entry.set("name", season.name);
        entry.set("startsAt", season.startsAt);
        entry.set("endsAt", season.endsAt);
        entry.set("status", season.status);
        entry.set("majorId", std::to_string(season.majorId));
        entry.set("counting", countingSeasons_.count(season.seasonId) != 0);
        if (season.status == "running") {
            current = entry;
        }
        list.push_back(std::move(entry));
    }
    json::Value result = json::Value::object();
    result.set("seasons", std::move(list));
    result.set("current", std::move(current));
    result.set("now", caller.now);
    // 20 Dec 2026: the launcher says when the new league starts until it has.
    std::string why;
    json::Value newLeague = json::Value::object();
    newLeague.set("startsAt", newLeagueStart_);
    newLeague.set("started", caller.now >= newLeagueStart_);
    newLeague.set("oldClosed", old_league_closed_locked(caller.config, caller.now, why));
    result.set("newLeague", std::move(newLeague));
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// From the old League to the new one (20 Dec 2026)
//
// The old league pairs two whole teams in a queue of its own. The new one is
// counted from normal 5v5 matches (league_record.hpp) and starts with normal
// season 13, on 1 January 2027. Until then:
//   * the old queue and challenges close when the old season ends (setting
//     old_league_open, on by default; off closes them at once),
//   * the old season ends when the new one starts, pays its leaderboard prizes
//     as always, and gets no Major: the owner called it off, and the prize pool
//     goes on whole to the new league's first Major,
//   * no new season of the old kind starts by itself.
// The first season of the new league is remembered by its number in
// team_config, so moving the dates later never turns it into an old one.
// ---------------------------------------------------------------------------

namespace {
// Not in the admin panel's list: written once by the host itself.
const char* const kFirstNewSeasonKey = "new_league_first_season_id";
}  // namespace

bool TeamService::refresh_league_dates_locked()
{
    league_season::StoredWindows windows;
    if (!repository_.list_normal_seasons(league_season::kFirstNormalSeason - 1, windows)) {
        return false;
    }
    normalSeasons_ = std::move(windows);
    newLeagueStart_ = league_season::new_league_start(normalSeasons_);
    return true;
}

bool TeamService::old_league_season_locked(const Config& config, const TeamSeasonRow& season) const
{
    const auto first = config.values.find(kFirstNewSeasonKey);
    const unsigned long long firstId =
        first == config.values.end() ? 0ULL : std::strtoull(first->second.c_str(), nullptr, 10);
    return firstId != 0 ? season.seasonId < firstId : season.startsAt < newLeagueStart_;
}

// True when the old team queue and challenges are closed; why is what the player
// reads.
bool TeamService::old_league_closed_locked(const Config& config, long long now, std::string& whyOut)
{
    whyOut.clear();
    if (now >= newLeagueStart_) {
        whyOut = "The old League is over. In the new one you play normal 5v5: queue as a party of five "
                 "with at least four from your team.";
        return true;
    }
    // Open while an old season runs, until it ends (20 Dec 2026).
    // A season that cannot be read counts as none: the queue needs one anyway.
    if (config.b("old_league_open") && now < newLeagueStart_ - league_season::kOldQueueClosesBeforeSeconds) {
        TeamSeasonRow season;
        bool running = false;
        if (repository_.current_season(now, season, running) && running && season.endsAt > now &&
            old_league_season_locked(config, season)) {
            return false;
        }
    }
    whyOut = "The old League is closed. The new one starts on " +
             league_season::day_text(newLeagueStart_) + ".";
    return true;
}

// An old season's Major is stored as called off, so nothing can make one. No
// pool money moves.
bool TeamService::call_off_old_major_locked(const TeamSeasonRow& season, long long now)
{
    Major major;
    major.seasonId = season.seasonId;
    major.seasonName = season.name;
    major.status = "cancelled";
    major.createdAt = now;
    major.anchorAt = season.endsAt;
    major.note = "There is no Major for " + season.name + ". The new League starts on " +
                 league_season::day_text(newLeagueStart_) +
                 ", and the whole prize pool goes on to its first Major.";
    bool created = false;
    if (!repository_.insert_major(season.seasonId, major.status, major_to_json(major).serialize(), now, created)) {
        log("season '" + season.name + "': the called off Major could not be stored (no Major is made either): " +
            repository_.last_error());
        return false;
    }
    if (created) {
        log("season '" + season.name + "': its Major is called off; the prize pool is not touched.");
        json::Value payload = json::Value::object();
        payload.set("seasonId", std::to_string(season.seasonId));
        broadcast_locked("major", payload);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Maintenance: rollover, expiries, pruning
// ---------------------------------------------------------------------------

// Does what has to be done by now: ends seasons, removes old invites.
void TeamService::maintain_locked(long long now)
{
    lastMaintainedAt_ = now;
    Config config;
    if (!load_config_locked(config)) {
        return;
    }
    // Both gate keys off: the mode is dormant and nothing moves, seasons
    // included. With either on, the clock runs -- for admins testing under
    // the preview exactly as it will for everyone after release.
    if (!config.b("team_mode_enabled") && !config.b("team_mode_admin_preview")) {
        return;
    }

    rollover_locked(now, 0);
    // 24 Dec 2026: the new league's points, from the saved matches, then a
    // finished season's prizes and Major once its last matches are counted.
    score_league_locked(config, now);
    close_league_seasons_locked(config, now);
    // 10 Nov 2026: the Major's times, reminders, windows and no-shows.
    maintain_majors_locked(now);

    int expired = 0;
    if (repository_.expire_invites(now, expired) && expired > 0) {
        log(std::to_string(expired) + " invite(s) expired");
    }
    const long long lftCutoff = now - config.i("team_lft_expiry_days") * 86400LL;
    if (repository_.expire_lft(lftCutoff, now, expired) && expired > 0) {
        log(std::to_string(expired) + " 'looking for a team' flag(s) switched off after " +
            std::to_string(config.i("team_lft_expiry_days")) + " days without a login");
    }
    if (now - lastPruneAt_ >= kPruneIntervalSeconds) {
        lastPruneAt_ = now;
        int removed = 0;
        if (repository_.prune_notifications(now - kNotificationRetentionSeconds, removed) && removed > 0) {
            log("pruned " + std::to_string(removed) + " old notification(s)");
        }
    }
}

// Ends a season and starts the next one.
bool TeamService::rollover_locked(long long now, unsigned long long actor)
{
    std::vector<TeamSeasonRow> seasons;
    if (!repository_.list_seasons(seasons)) {
        return false;
    }
    if (seasons.empty()) {
        // The first season is an admin's decision, never the clock's.
        return true;
    }
    Config config;
    // 20 Dec 2026: nothing is decided on settings or dates that could not be
    // read; the next tick tries again.
    if (!load_config_locked(config) || !refresh_league_dates_locked()) {
        log("the team seasons were not looked at: " + repository_.last_error() + " (tried again in a moment)");
        return false;
    }
    bool changed = false;
    for (TeamSeasonRow& season : seasons) {
        if (season.status != "running") {
            continue;
        }
        if (old_league_season_locked(config, season)) {
            // An old season never runs into the new league.
            if (season.endsAt > newLeagueStart_ &&
                repository_.update_season(season.seasonId, season.name, season.startsAt, newLeagueStart_, actor, now)) {
                season.endsAt = newLeagueStart_;
                log("season '" + season.name + "' now ends when the new league starts, " +
                    league_season::day_text(newLeagueStart_));
                changed = true;
            }
            // Its Major is stored as called off ahead of time, so that not even
            // an older host can make one. Not while another Major is still
            // being played: the newest row is the one the pages show.
            std::vector<std::pair<unsigned long long, std::string>> openMajors;
            if (repository_.list_open_majors(openMajors) && openMajors.empty()) {
                call_off_old_major_locked(season, now);
            }
        } else {
            if (config.values.count(kFirstNewSeasonKey) == 0 &&
                repository_.set_config(kFirstNewSeasonKey, std::to_string(season.seasonId), 0)) {
                config.values[kFirstNewSeasonKey] = std::to_string(season.seasonId);
            }
            // A season nobody edited by hand follows the normal seasons' dates.
            if (season.createdBy == 0 && season.updatedBy == 0) {
                const league_season::Window window = league_season::window_for(season.startsAt, normalSeasons_);
                if (window.valid() && window.endsAt != season.endsAt && window.endsAt > season.startsAt + 86400 &&
                    repository_.update_season(season.seasonId, season.name, season.startsAt, window.endsAt, 0, now)) {
                    season.endsAt = window.endsAt;
                    log("season '" + season.name + "' now ends on " + league_season::day_text(window.endsAt) +
                        ", with the normal season");
                    changed = true;
                }
            }
        }
    }

    // 1. Anything running past its end is finished.
    for (const TeamSeasonRow& season : seasons) {
        if (season.status == "running" && season.endsAt <= now) {
            if (repository_.set_season_status(season.seasonId, "finished", actor, now)) {
                log("season '" + season.name + "' finished");
                on_season_finished_locked(season, now);
                changed = true;
            }
        }
    }
    // 2. Anything upcoming whose window has opened starts (one at a time).
    bool running = false;
    for (const TeamSeasonRow& season : seasons) {
        if (season.status == "running" && season.endsAt > now) {
            running = true;
        }
    }
    if (!running) {
        const TeamSeasonRow* next = nullptr;
        for (const TeamSeasonRow& season : seasons) {
            if (season.status == "upcoming" && season.startsAt <= now && season.endsAt > now &&
                !(now >= newLeagueStart_ && old_league_season_locked(config, season))) {
                if (next == nullptr || season.startsAt > next->startsAt) {
                    next = &season;
                }
            }
        }
        if (next != nullptr) {
            if (repository_.set_season_status(next->seasonId, "running", actor, now)) {
                log("season '" + next->name + "' is running");
                running = true;
                changed = true;
            }
        }
    }
    // 3. Still nothing running: "Season N+1" starts by itself, for three
    //    normal seasons (20 Dec 2026). Only once a first season has existed --
    //    see the early return above -- and never before the new league starts:
    //    an old season that ends earlier leaves a gap until then.
    const league_season::Window window = league_season::window_for(now, normalSeasons_);
    if (!running && window.valid()) {
        const TeamSeasonRow* latest = nullptr;
        int highest = 0;
        for (const TeamSeasonRow& season : seasons) {
            highest = std::max(highest, season_number_of(season.name));
            if (latest == nullptr || season.endsAt > latest->endsAt) {
                latest = &season;
            }
        }
        // A future upcoming season exists: the gap until it is deliberate
        // (an admin set it), so leave the gap alone.
        bool futureUpcoming = false;
        for (const TeamSeasonRow& season : seasons) {
            if (season.status == "upcoming" && season.startsAt > now) {
                futureUpcoming = true;
            }
        }
        if (!futureUpcoming && latest != nullptr) {
            // From the start of the window, also when the host was off at that
            // moment. A season of the new league that an admin ended early is
            // followed from where it ended.
            const long long startsAt =
                latest->endsAt > window.startsAt && latest->endsAt <= now && !old_league_season_locked(config, *latest)
                    ? latest->endsAt
                    : window.startsAt;
            const long long endsAt = window.endsAt;
            const std::string name = "Season " + std::to_string(highest + 1);
            TeamSeasonRow created;
            std::string error;
            if (repository_.create_season(name, startsAt, endsAt, "running", actor, now, created, error)) {
                if (config.values.count(kFirstNewSeasonKey) == 0) {
                    repository_.set_config(kFirstNewSeasonKey, std::to_string(created.seasonId), 0);
                }
                log("season '" + name + "' auto-created and running (" + std::to_string(startsAt) + " -> " +
                    std::to_string(endsAt) + ")");
                changed = true;
            } else {
                log("auto-creating the next season failed: " + error);
            }
        }
    }
    if (changed) {
        broadcast_locked("seasons", json::Value::object());
    }
    return true;
}

void TeamService::on_season_finished_locked(const TeamSeasonRow& finished, long long now)
{
    // The Major is made here too (10 Nov 2026). The season
    // leaderboard's prizes (8 Oct 2026) are paid here, through the ledger, so
    // a host that dies halfway resumes on the admin's "Pay again" rather
    // than paying twice.
    // 24 Dec 2026: a season of the new league pays and makes its Major only
    // once its last matches are counted (close_league_seasons_locked).
    {
        Config config;
        if (!load_config_locked(config)) {
            // Which league it belongs to is not known: pay nothing rather than too early.
            log("season '" + finished.name + "' has ended, but the settings could not be read: no prizes yet"
                " (a new league season closes by itself; an old one is paid with Pay again)");
            return;
        }
        if (new_league_season_locked(config, finished)) {
            countingSeasons_.insert(finished.seasonId);
            if (!repository_.set_config(league_close_key(finished.seasonId), "counting", 0)) {
                log("season '" + finished.name + "': its end could not be saved yet (" + repository_.last_error() +
                    "); tried again every minute");
            }
            log("season '" + finished.name + "' has ended; its last matches are counted before the prizes and the Major");
            return;
        }
    }
    json::Value summary;
    std::string error;
    if (!pay_league_rewards_locked(finished, 0, now, summary, error)) {
        log("season '" + finished.name + "' rewards NOT paid: " + error);
    } else {
        log("season '" + finished.name + "' rewards: " + summary.serialize());
    }
    // 20 Dec 2026: an old season gets no Major, however many teams qualified.
    Config config;
    load_config_locked(config);
    if (old_league_season_locked(config, finished)) {
        call_off_old_major_locked(finished, now);
        return;
    }
    // 10 Nov 2026: the Major, from the final leaderboard.
    Major major;
    if (!create_major_locked(finished, now, major, error)) {
        log("season '" + finished.name + "': the Major was not made: " + error);
    }
}

}  // namespace cs
