// The queue and lobby service itself: start, stop, the timer, settings, shared
// look-ups. Features are in src/matchmaking_service. What other files may use
// from here is listed in matchmaking_service.hpp.

#include "matchmaking_service/matchmaking_service_internal.hpp"
#include "matchmaking_service/matchmaking_service_rcon.hpp"

namespace cs {

namespace {

// A path, safe to put in a log line.
//
// path::string() runs a UTF-16 -> UTF-8 conversion that THROWS on unpaired
// surrogates, which real NTFS volumes do contain -- and this is called from a
// diagnostic, where throwing would replace the message that explains a problem
// with a different, worse problem. client_state.hpp has the same helper, but
// this file does not include it and should not start to for one line.
std::string path_for_log(const std::filesystem::path& target)
{
    const std::wstring native = target.wstring();
    if (native.empty()) {
        return std::string();
    }
    const int required = WideCharToMultiByte(CP_UTF8, 0, native.c_str(), static_cast<int>(native.size()),
                                             nullptr, 0, nullptr, nullptr);
    if (required <= 0) {
        return std::string();
    }
    std::string converted(static_cast<std::size_t>(required), '\0');
    WideCharToMultiByte(CP_UTF8, 0, native.c_str(), static_cast<int>(native.size()), converted.data(), required,
                        nullptr, nullptr);
    return converted;
}

constexpr long long kCompleteIdleGraceSeconds    = 15 * 60;      // roster gone this long => match over
// Nobody from the roster EVER connected, and the lobby's own server answered
// the sweep the whole time. The plugin's connect countdown is 5 minutes and
// normally reports match_start_failed itself; this is the backstop for a
// plugin that did not, and it does NOT wait for kCompleteMinRetentionSeconds
// -- that floor protects a crashed player's way back into a match, and a
// match nobody joined has no such player (MM-1, 2026-09-06; was 30 min).
constexpr long long kCompleteNoShowSeconds       = 10 * 60;
constexpr long long kCompleteMaxSeconds          = 6 * 60 * 60;  // hard ceiling
constexpr long long kFailedRetentionSeconds      = 5 * 60;       // no match to protect

// 25 Oct 2026: what a casual_server= line is, for the launcher's "while you
// wait" card. Said outright after a second bar ("|Deathmatch|deathmatch"), or
// read from the label ("Deathmatch", "DM 1") when the line is older than that.
std::string casual_mode_name(const std::string& said, const std::string& label)
{
    const auto lower = [](std::string text) {
        for (char& c : text) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        return text;
    };
    const std::string mode = lower(trim(said));
    if (mode == "deathmatch" || mode == "dm") {
        return "deathmatch";
    }
    if (mode == "casual") {
        return "casual";
    }
    // 6 Dec 2026: a server only listed on the Thursday fun modes day (the
    // honour duel server); see public_servers_locked.
    if (mode == "funday") {
        return "funday";
    }
    const std::string name = lower(label);
    if (name.find("deathmatch") != std::string::npos || name.rfind("dm", 0) == 0 ||
        name.find(" dm") != std::string::npos) {
        return "deathmatch";
    }
    return "casual";
}

}  // namespace

MatchmakingService::MatchmakingService() = default;

MatchmakingService::~MatchmakingService()
{
    stop();
}

void MatchmakingService::configure(const std::filesystem::path& configDirectory)
{
    // Remember where runtime state lives and load any accept bans first, so a
    // host with no matchmaking cfg (the early return below) still enforces
    // bans left over from before the restart.
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stateDirectory_ = configDirectory;
        load_match_bans_locked();
        load_crash_let_offs_locked();
        load_leave_bans_locked();
        load_map_pools_locked();
        load_balancing_locked();
    }
    const std::filesystem::path path = configDirectory / "csgo_project_matchmaking.cfg";
    std::ifstream file(path);
    if (!file.is_open()) {
        // Said out loud, with the path it looked at. A host with no config
        // file still starts, still forms lobbies and still runs a full veto --
        // it just has no server to send anyone to at the end of it, and the
        // only place that difference showed up before was the absence of a
        // line, which is not something anybody can notice. Naming the exact
        // path is the point: "the cfg has the IP" and "the cfg the launcher
        // read has the IP" are different claims, and this is what tells them
        // apart.
        log("MM: no csgo_project_matchmaking.cfg found at " + path_for_log(path) +
            " - no game servers, no rcon_password, no public_base_url. Matchmaking will run the "
            "veto and then cancel the match for want of a server.");
        // 7 Oct 2026: with no cfg the identity token is not required either.
        log("MM: WARNING - require_player_token is OFF (no cfg file). A matchmaking request that carries no "
            "identity token is accepted for ANY player id. Add require_player_token=1 to "
            "csgo_project_matchmaking.cfg once your players' launchers send the token.");
        return;
    }
    std::ostringstream contents;
    contents << file.rdbuf();
    const auto values = parse_kv_lines(contents.str());

    std::lock_guard<std::mutex> lock(mutex_);
    if (const auto found = values.find("needed"); found != values.end()) {
        try {
            int needed = std::stoi(found->second);
            needed = std::max(2, std::min(10, needed));
            if (needed % 2 != 0) {
                --needed;
            }
            needed_ = std::max(2, needed);
        } catch (...) {}
    }
    if (const auto found = values.find("presence_poll_seconds"); found != values.end()) {
        try {
            presencePollTicks_ = 2 * std::max(5, std::min(40, std::stoi(found->second)));
        } catch (...) {}
    }
    if (const auto found = values.find("server_rest_seconds"); found != values.end()) {
        try {
            serverRestSeconds_ = std::max(0, std::min(3600, std::stoi(trim(found->second))));
        } catch (...) {}
    }
    if (const auto found = values.find("turn_seconds"); found != values.end()) {
        try {
            turnSeconds_ = std::max(5, std::min(120, std::stoi(found->second)));
        } catch (...) {}
    }
    if (const auto found = values.find("ready_seconds"); found != values.end()) {
        try {
            readySeconds_ = std::max(5, std::min(60, std::stoi(found->second)));
        } catch (...) {}
    }
    // 9 Dec 2026: lend the deathmatch server out as a match server when every
    // match server is busy (see lend_deathmatch_server_locked). On unless 0.
    if (const auto found = values.find("dm_lend"); found != values.end()) {
        dmLendEnabled_ = trim(found->second) != "0";
    }
    if (const auto found = values.find("wingman_enabled"); found != values.end()) {
        wingmanEnabled_ = trim(found->second) != "0";
    }
    if (const auto found = values.find("wingman_max_servers"); found != values.end()) {
        try {
            wingmanMaxServers_ = std::max(0, std::stoi(trim(found->second)));
        } catch (...) {}
    }
    if (const auto found = values.find("wingman_offpeak_max_servers"); found != values.end()) {
        try {
            wingmanOffPeakMaxServers_ = std::max(0, std::stoi(trim(found->second)));
        } catch (...) {}
    }
    if (const auto found = values.find("wingman_peak_hours"); found != values.end()) {
        // "17-23": start hour to end hour, UK time. "none" or "off" means
        // there are no busy hours. A line that cannot be read keeps the
        // default.
        const std::string text = trim(found->second);
        if (text == "none" || text == "off") {
            wingmanPeakFromHour_ = -1;
            wingmanPeakToHour_ = -1;
        } else if (const auto dash = text.find('-'); dash != std::string::npos) {
            try {
                const int from = std::stoi(trim(text.substr(0, dash)));
                const int to = std::stoi(trim(text.substr(dash + 1))) % 24;
                if (from >= 0 && from < 24 && to >= 0 && from != to) {
                    wingmanPeakFromHour_ = from;
                    wingmanPeakToHour_ = to;
                }
            } catch (...) {}
        }
    }
    if (const auto found = values.find("wingman_maps"); found != values.end()) {
        std::vector<std::string> maps;
        std::string item;
        for (const char c : found->second + ",") {
            if (c == ',') {
                const std::string name = trim(item);
                if (!name.empty()) {
                    maps.push_back(name);
                }
                item.clear();
            } else {
                item.push_back(c);
            }
        }
        if (maps.size() >= 1) {
            wingmanMapPool_ = maps;
        }
    }
    if (const auto found = values.find("newcomer_avoid_rating"); found != values.end()) {
        try {
            newcomerAvoidRating_ = std::max(0, std::stoi(trim(found->second)));
        } catch (...) {}
    }
    // 5 Dec 2026: the gentler first matches. newcomer_strong_rating: players
    // rated this high or more (B and up) also make way for a new player while
    // their search is under two minutes old; 0 turns that part off.
    if (const auto found = values.find("newcomer_strong_rating"); found != values.end()) {
        try {
            newcomerStrongRating_ = std::max(0, std::stoi(trim(found->second)));
        } catch (...) {}
    }
    // 6 Dec 2026: rating lost for breaking up a full lobby, competitive or
    // Wingman (leaving the map ban, leaving while the server changes map, or
    // never joining the game). 25 when the line is not there; 0 turns it off.
    // A Wingman leave costs Wingman rating.
    if (const auto found = values.find("leave_elo_penalty"); found != values.end()) {
        try {
            leaveEloPenalty_ = std::max(0, std::min(500, std::stoi(trim(found->second))));
        } catch (...) {}
    }
    // 23 Dec 2026: how many times a player whose game crashed (or would not
    // start) before they got into a match is let off, and in how many days.
    // 1 in 7 when the lines are not there; crash_let_offs=0 lets nobody off.
    if (const auto found = values.find("crash_let_offs"); found != values.end()) {
        try {
            crashLetOffCount_ = std::max(0, std::min(20, std::stoi(trim(found->second))));
        } catch (...) {}
    }
    if (const auto found = values.find("crash_let_off_days"); found != values.end()) {
        try {
            crashLetOffDays_ = std::max(1, std::min(90, std::stoi(trim(found->second))));
        } catch (...) {}
    }
    // stuck_queue_seconds is no longer read (6 Dec 2026): the full-match
    // fit in try_form_lobby_locked now runs straight away, with no wait.
    if (const auto found = values.find("require_player_token"); found != values.end()) {
        requirePlayerToken_.store(trim(found->second) == "1");
    }
    if (const auto found = values.find("demo_base_url"); found != values.end()) {
        std::string url = trim(found->second);
        while (!url.empty() && url.back() == '/') {
            url.pop_back();
        }
        demoBaseUrl_ = url;
    }
    if (const auto found = values.find("trusted_report_ips"); found != values.end()) {
        trustedReportIps_.clear();
        std::string item;
        for (const char c : found->second + ",") {
            if (c == ',' || c == ' ' || c == ';') {
                if (!item.empty()) {
                    trustedReportIps_.push_back(item);
                    item.clear();
                }
            } else {
                item.push_back(c);
            }
        }
    }
    // 25 Oct 2026: party rank limits (party_rank_rules.hpp). On unless 0.
    if (const auto found = values.find("party_rank_limits"); found != values.end()) {
        partyRankLimits_ = trim(found->second) != "0";
    }
    if (const auto found = values.find("max_party_size"); found != values.end()) {
        try {
            maxPartySize_ = std::max(1, std::min(5, std::stoi(found->second)));
        } catch (...) {}
    }
    // Game server pool: repeatable "server=<connect>[,<rcon>]" lines, in
    // priority order. parse_kv_lines collapses duplicate keys, so scan the
    // raw file for these. The legacy single-server keys still work.
    {
        std::vector<GameServer> servers;
        const auto addServer = [&servers](std::string connect, std::string rcon) {
            connect = trim(connect);
            if (connect.empty()) {
                return;
            }
            for (const GameServer& existing : servers) {
                if (existing.connect == connect) {
                    return;
                }
            }
            GameServer server;
            server.connect = std::move(connect);
            server.rcon = trim(rcon);
            servers.push_back(std::move(server));
        };
        std::istringstream stream(contents.str());
        std::string line;
        while (std::getline(stream, line)) {
            line = trim(line);
            if (line.rfind("server=", 0) != 0) {
                continue;
            }
            const std::string value = line.substr(7);
            const std::size_t comma = value.find(',');
            if (comma == std::string::npos) {
                addServer(value, std::string());
            } else {
                addServer(value.substr(0, comma), value.substr(comma + 1));
            }
        }
        if (const auto found = values.find("server_ip"); found != values.end()) {
            const auto rcon = values.find("rcon_address");
            addServer(found->second, rcon != values.end() ? rcon->second : std::string());
        }
        servers_ = std::move(servers);

        // 22 Oct 2026: casual servers -- "casual_server=<ip:port>[,<rcon>][|<label>]",
        // repeatable, read from the raw file for the same reason as server=.
        //
        // 24 Oct 2026: also read from csgo_project_casual_servers.cfg beside
        // this file, when it is there, so the join-as-you-like servers can be
        // listed (or a whole file swapped in) without touching this one and the
        // passwords in it. Same line format in either file.
        //
        // A server is one or the other, and casual wins (24 Oct 2026): an address
        // listed as casual is taken OUT of the match pool, so a box turned into a
        // casual or event server stops being handed matches the moment it is
        // listed, whatever server= lines are still here.
        std::string casualText = contents.str();
        {
            const std::filesystem::path dropIn = configDirectory / "csgo_project_casual_servers.cfg";
            std::ifstream dropInFile(dropIn);
            if (dropInFile.is_open()) {
                std::ostringstream dropInText;
                dropInText << dropInFile.rdbuf();
                casualText += "\n" + dropInText.str();
                log("MM: reading casual servers from " + path_for_log(dropIn) + ".");
            }
        }
        casualServers_.clear();
        casualViews_.clear();
        std::istringstream casualStream(casualText);
        while (std::getline(casualStream, line)) {
            line = trim(line);
            if (line.rfind("casual_server=", 0) != 0) {
                continue;
            }
            std::string value = line.substr(14);
            CasualServer casual;
            const std::size_t bar = value.find('|');
            if (bar != std::string::npos) {
                casual.label = trim(value.substr(bar + 1));
                value = value.substr(0, bar);
                // 25 Oct 2026: an optional second "|<mode>" after the label,
                // "deathmatch" or "casual", so the launcher's "while you wait"
                // card can offer each kind by name.
                const std::size_t modeBar = casual.label.find('|');
                if (modeBar != std::string::npos) {
                    casual.mode = trim(casual.label.substr(modeBar + 1));
                    casual.label = trim(casual.label.substr(0, modeBar));
                }
            }
            casual.mode = casual_mode_name(casual.mode, casual.label);
            const std::size_t comma = value.find(',');
            casual.connect = trim(comma == std::string::npos ? value : value.substr(0, comma));
            // 11 Dec 2026: after the comma, an RCON address ("ip:port"), an
            // RCON password, or both ("ip:port,password"). The 6 Dec 2026
            // fun modes line put server 3's password there, which was read as
            // an address, so server 3 never answered and never showed on a
            // Thursday. Anything that is not "something:port" is a password.
            if (comma != std::string::npos) {
                const std::string rest = trim(value.substr(comma + 1));
                const std::size_t second = rest.find(',');
                const std::string first = trim(second == std::string::npos ? rest : rest.substr(0, second));
                const std::size_t colon = first.rfind(':');
                const bool looksLikeAddress =
                    colon != std::string::npos && colon > 0 && colon + 1 < first.size() &&
                    first.find_first_not_of("0123456789", colon + 1) == std::string::npos &&
                    first.find(' ') == std::string::npos;
                if (looksLikeAddress) {
                    casual.rcon = first;
                    casual.rconPassword = second == std::string::npos ? std::string() : trim(rest.substr(second + 1));
                } else {
                    casual.rconPassword = rest;
                }
            }
            if (casual.connect.empty()) {
                continue;
            }
            bool duplicate = false;
            for (const CasualServer& existing : casualServers_) {
                duplicate = duplicate || existing.connect == casual.connect;
            }
            if (duplicate) {
                log("MM: casual_server=" + casual.connect + " ignored - it is already listed.");
                continue;
            }
            if (casual.label.empty()) {
                casual.label = "Casual " + std::to_string(casualServers_.size() + 1);
            }
            ServerView view;
            view.connect = casual.connect;
            view.rcon = casual.rcon.empty() ? casual.connect : casual.rcon;
            view.label = casual.label;
            view.mode = casual.mode;
            view.error = "Waiting for the first sweep.";
            casualViews_.push_back(std::move(view));
            casualServers_.push_back(std::move(casual));
        }
        // Casual wins: out of the match pool (the moderator's view of the pool
        // is seeded from servers_ just below, so it follows).
        for (const CasualServer& casual : casualServers_) {
            for (auto it = servers_.begin(); it != servers_.end();) {
                if (it->connect == casual.connect) {
                    log("MM: " + casual.connect + " is listed as a casual server (" + casual.label +
                        ") - taken out of the match pool; it will not be given matches.");
                    it = servers_.erase(it);
                } else {
                    ++it;
                }
            }
        }
        // 9 Dec 2026: the deathmatch server was lent out as a match server
        // when the cfg was read again. It stays lent (a match may be on it),
        // so it comes off the casual list and back into the pool.
        if (lentDm_.active) {
            bool stillListed = false;
            for (std::size_t slot = 0; slot < casualServers_.size(); ++slot) {
                if (casualServers_[slot].connect != lentDm_.server.connect) {
                    continue;
                }
                stillListed = true;
                lentDm_.server = casualServers_[slot];
                lentDm_.slot = slot;
                casualServers_.erase(casualServers_.begin() + static_cast<std::ptrdiff_t>(slot));
                break;
            }
            for (auto it = casualViews_.begin(); it != casualViews_.end();) {
                it = it->connect == lentDm_.server.connect ? casualViews_.erase(it) : it + 1;
            }
            if (stillListed) {
                GameServer lent;
                lent.connect = lentDm_.server.connect;
                lent.rcon = lentDm_.server.rcon;
                servers_.push_back(std::move(lent));
            } else {
                log("MM: the lent deathmatch server " + lentDm_.server.connect +
                    " is no longer a casual_server= line; it is not lent any more.");
                lentDm_ = LentDeathmatch{};
            }
        }
        if (!casualServers_.empty()) {
            log("MM: " + std::to_string(casualServers_.size()) + " casual server(s) on the launcher's server list, " +
                std::to_string(servers_.size()) + " match server(s) in the pool.");
        }
        // Seed the moderator's view from the pool immediately, so the admin
        // Servers page can name every server (and say "not answering yet")
        // before the first RCON sweep lands, rather than showing an empty
        // pool that reads like a misconfiguration.
        serverViews_.clear();
        serverViews_.reserve(servers_.size());
        for (std::size_t index = 0; index < servers_.size(); ++index) {
            ServerView view;
            view.connect = servers_[index].connect;
            view.rcon = servers_[index].rcon.empty() ? servers_[index].connect : servers_[index].rcon;
            view.label = "Server " + std::to_string(index + 1);
            if (lentDm_.active && view.connect == lentDm_.server.connect) {
                view.label = lentDm_.server.label + " (lent for a match)";
            }
            view.error = "Waiting for the first sweep.";
            serverViews_.push_back(std::move(view));
        }
    }
    if (const auto found = values.find("rcon_password"); found != values.end()) {
        rconPassword_ = found->second;
    }
    if (const auto found = values.find("public_base_url"); found != values.end()) {
        publicBaseUrl_ = found->second;
        while (!publicBaseUrl_.empty() && publicBaseUrl_.back() == '/') {
            publicBaseUrl_.pop_back();
        }
    }
    // 8 Oct 2026: the pools saved on the admin Map Pool page win over the
    // cfg's wingman_maps= line, so they are read again after it.
    load_map_pools_locked();
    // 27 Oct 2026: the same for the admin Balancing page's party settings,
    // which win over max_party_size= and party_rank_limits=.
    load_balancing_locked();
    // 7 Oct 2026: said once, plainly, at every start.
    if (!requirePlayerToken_.load()) {
        log("MM: WARNING - require_player_token is OFF. A matchmaking request that carries no identity token "
            "is accepted for ANY player id, so anybody can queue, cancel or decline as somebody else. Once your "
            "players are on a launcher that sends the token, add require_player_token=1 to "
            "csgo_project_matchmaking.cfg and restart the host.");
    }
    log("MM: configured needed=" + std::to_string(needed_) + " turn_seconds=" + std::to_string(turnSeconds_) +
        " ready_seconds=" + std::to_string(readySeconds_) +
        " servers=" + std::to_string(servers_.size()) +
        (servers_.empty() ? std::string(" (no game servers)")
                          : (rconPassword_.empty() ? std::string(" (no rcon - no idle probe, no config push)")
                                                   : std::string(" (rcon enabled)"))));
}

void MatchmakingService::set_default_public_base_url(const std::string& url)
{
    std::lock_guard<std::mutex> lock(mutex_);
    // The coordinator's own listen URL. A 0.0.0.0 bind is not a reachable
    // target, so point the fallback at loopback — correct only when the game
    // server runs on this same machine; remote servers need public_base_url.
    std::string fallback = url;
    if (const std::size_t pos = fallback.find("0.0.0.0"); pos != std::string::npos) {
        fallback.replace(pos, 7, "127.0.0.1");
    }
    while (!fallback.empty() && fallback.back() == '/') {
        fallback.pop_back();
    }
    fallbackPublicBaseUrl_ = fallback;
}

void MatchmakingService::set_broadcast(Broadcast broadcast)
{
    std::lock_guard<std::mutex> lock(callbackMutex_);
    broadcast_ = std::move(broadcast);
}

void MatchmakingService::set_logger(Logger logger)
{
    std::lock_guard<std::mutex> lock(callbackMutex_);
    logger_ = std::move(logger);
}

void MatchmakingService::set_form_lookup(FormLookup lookup)
{
    std::lock_guard<std::mutex> lock(callbackMutex_);
    formLookup_ = std::move(lookup);
}

void MatchmakingService::set_rank_lookup(RankLookup lookup)
{
    std::lock_guard<std::mutex> lock(callbackMutex_);
    rankLookup_ = std::move(lookup);
}

void MatchmakingService::set_party_recorder(PartyRecorder recorder)
{
    std::lock_guard<std::mutex> lock(callbackMutex_);
    partyRecorder_ = std::move(recorder);
}

void MatchmakingService::set_roster_recorder(RosterRecorder recorder)
{
    std::lock_guard<std::mutex> lock(callbackMutex_);
    rosterRecorder_ = std::move(recorder);
}

void MatchmakingService::set_lobby_end_recorder(LobbyEndRecorder recorder)
{
    std::lock_guard<std::mutex> lock(callbackMutex_);
    lobbyEndRecorder_ = std::move(recorder);
}

void MatchmakingService::set_chat_recorder(ChatRecorder recorder)
{
    std::lock_guard<std::mutex> lock(callbackMutex_);
    chatRecorder_ = std::move(recorder);
}

void MatchmakingService::set_name_lookup(NameLookup lookup)
{
    std::lock_guard<std::mutex> lock(callbackMutex_);
    nameLookup_ = std::move(lookup);
}

void MatchmakingService::set_rating_lookup(RatingLookup lookup)
{
    std::lock_guard<std::mutex> lock(callbackMutex_);
    ratingLookup_ = std::move(lookup);
}

void MatchmakingService::set_leave_penalty_handler(LeavePenaltyHandler handler)
{
    std::lock_guard<std::mutex> lock(callbackMutex_);
    leavePenaltyHandler_ = std::move(handler);
}

bool MatchmakingService::rcon(const std::string& address, const std::string& password, const std::string& command,
                              std::string& errorOut)
{
    return send_rcon_command(address, password, command, errorOut);
}

bool MatchmakingService::rcon_reply(const std::string& address, const std::string& password, const std::string& command,
                                    std::string& replyOut, std::string& errorOut)
{
    return send_rcon_query(address, password, command, replyOut, errorOut);
}

void MatchmakingService::set_role_lookup(RoleLookup lookup)
{
    std::lock_guard<std::mutex> lock(callbackMutex_);
    roleLookup_ = std::move(lookup);
}

// Reads the roles of these players that were not read in the last hour. Called
// WITHOUT the state lock.
void MatchmakingService::refresh_known_roles(const std::vector<std::string>& ids)
{
    const long long now = now_epoch_seconds();
    std::vector<std::string> stale;
    {
        std::lock_guard<std::mutex> lock(roleMutex_);
        for (const std::string& id : ids) {
            const auto found = knownRoles_.find(id);
            if (found == knownRoles_.end() || now - found->second.first >= 3600) {
                stale.push_back(id);
            }
        }
    }
    if (stale.empty()) {
        return;
    }
    RoleLookup roleLookup;
    {
        std::lock_guard<std::mutex> callbackLock(callbackMutex_);
        roleLookup = roleLookup_;
    }
    if (!roleLookup) {
        return;
    }
    std::vector<std::pair<std::string, std::string>> read;
    for (const std::string& id : stale) {
        read.emplace_back(id, roleLookup(id));
    }
    std::lock_guard<std::mutex> lock(roleMutex_);
    if (knownRoles_.size() > 20000) {
        knownRoles_.clear();
    }
    for (auto& entry : read) {
        knownRoles_[entry.first] = {now, std::move(entry.second)};
    }
}

std::string MatchmakingService::known_role(const std::string& id) const
{
    std::lock_guard<std::mutex> lock(roleMutex_);
    const auto found = knownRoles_.find(id);
    return found == knownRoles_.end() ? std::string() : found->second.second;
}

void MatchmakingService::set_matches_lookup(MatchesLookup lookup)
{
    std::lock_guard<std::mutex> lock(callbackMutex_);
    matchesLookup_ = std::move(lookup);
}

void MatchmakingService::set_team_lobby_handler(TeamLobbyHandler handler)
{
    std::lock_guard<std::mutex> lock(callbackMutex_);
    teamLobbyHandler_ = std::move(handler);
}

void MatchmakingService::set_major_lobby_ended_handler(MajorLobbyEndedHandler handler)
{
    std::lock_guard<std::mutex> lock(callbackMutex_);
    majorLobbyEndedHandler_ = std::move(handler);
}

void MatchmakingService::set_match_cvars_provider(MatchCvarsProvider provider)
{
    std::lock_guard<std::mutex> lock(callbackMutex_);
    matchCvarsProvider_ = std::move(provider);
}

// 18 Nov 2026: whether this player got into this match (lobby id) from a search
// started on the launcher's "come and play" pop-up. True once: the answer is
// used up, so a best of 3 pays the bonus for one map only.
bool MatchmakingService::came_from_idle_nudge(const std::string& playerId, const std::string& matchId)
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = nudgeLobbyByPlayer_.find(playerId);
    if (found == nudgeLobbyByPlayer_.end() || found->second.empty()) {
        return false;
    }
    // The Elo report's match id is the lobby id (build_match_config_locked).
    const bool same = matchId == found->second ||
                      (matchId.size() > found->second.size() &&
                       matchId.compare(0, found->second.size(), found->second) == 0);
    if (!same) {
        return false;
    }
    nudgeLobbyByPlayer_.erase(found);
    nudgeSearchAt_.erase(playerId);
    return true;
}

// The party the player is in (leader first), or just the player.
std::vector<std::string> MatchmakingService::party_member_ids(const std::string& playerId) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> ids;
    const auto partyId = partyIdByPlayer_.find(playerId);
    if (partyId != partyIdByPlayer_.end()) {
        const auto party = partiesById_.find(partyId->second);
        if (party != partiesById_.end() && party->second) {
            // Leader first: members[0] is the leader by construction.
            for (const Player& member : party->second->members) {
                ids.push_back(member.id);
            }
            return ids;
        }
    }
    ids.push_back(playerId);
    return ids;
}

std::vector<std::pair<std::string, std::string>> MatchmakingService::map_pool() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::pair<std::string, std::string>> pool;
    for (const std::string& name : leagueMapPool_) {
        pool.emplace_back(name, engine_map_name(name));
    }
    return pool;
}

std::vector<std::pair<std::string, std::string>> MatchmakingService::wingman_map_pool() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::pair<std::string, std::string>> pool;
    for (const std::string& name : wingmanMapPool_) {
        pool.emplace_back(name, engine_map_name(name));
    }
    return pool;
}

int MatchmakingService::teams_searching() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    int count = 0;
    for (const QueueGroup& group : queue_) {
        if (!group.teamId.empty()) {
            ++count;
        }
    }
    return count;
}

std::vector<std::pair<std::string, std::string>> MatchmakingService::teams_searching_list() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::pair<std::string, std::string>> teams;
    for (const QueueGroup& group : queue_) {
        if (!group.teamId.empty()) {
            teams.emplace_back(group.teamId, group.teamName);
        }
    }
    return teams;
}

void MatchmakingService::start()
{
    if (running_.exchange(true)) {
        return;
    }
    workers_->stopping.store(false);
    timerThread_ = spawn_guarded_thread("mm-timer", [this](const std::string& threadLogLine) { log(threadLogLine); }, [this]() { timer_loop(); });
    log("MM: matchmaking service started.");
}

// 23 Dec 2026: counted here, before the thread exists, so stop() can never
// miss one that has not got going yet. The count comes down as the thread's
// very last act, after its last log line, and lives in WorkerCount rather than
// in this object, so a worker that has been counted out touches nothing of a
// service that may already be gone.
void MatchmakingService::spawn_worker(const char* name, std::function<void()> body)
{
    struct Counted {
        std::shared_ptr<WorkerCount> count;
        explicit Counted(std::shared_ptr<WorkerCount> shared) : count(std::move(shared))
        {
            std::lock_guard<std::mutex> lock(count->mutex);
            ++count->running;
        }
        ~Counted()
        {
            std::lock_guard<std::mutex> lock(count->mutex);
            if (--count->running == 0) {
                count->idle.notify_all();
            }
        }
    };
    auto counted = std::make_shared<Counted>(workers_);
    std::thread([this, name, counted, body = std::move(body)]() mutable {
        workerStopping = &counted->count->stopping;
        try {
            body();
        } catch (const std::exception& exception) {
            log(std::string("MM: thread '") + name + "' stopped: " + typeid(exception).name() + ": " +
                exception.what());
        } catch (...) {
            log(std::string("MM: thread '") + name + "' stopped: non-standard exception");
        }
        body = nullptr;  // what it was holding goes first
        workerStopping = nullptr;
        counted.reset();
    }).detach();
}

// Stops the matchmaking and everything it started.
void MatchmakingService::stop()
{
    const bool bansOnly = communityBansOnly_.exchange(false);
    const bool wasRunning = running_.exchange(false);
    workers_->stopping.store(true);
    if ((wasRunning || bansOnly) && timerThread_.joinable()) {
        timerThread_.join();
    }

    // Then the background workers, all of them, every time: a request that was
    // still being answered can start one after the first stop(). Until 23 Dec
    // 2026 this gave up after 15 seconds and the service was taken apart under
    // whatever was left, which crashed the host as it closed. There is no time
    // limit now because each worker has its own: talking to a game server ends
    // at once when stopping is set, and a database call gives up after a few
    // seconds. What a worker is saving is therefore always finished first.
    std::unique_lock<std::mutex> lock(workers_->mutex);
    while (!workers_->idle.wait_for(lock, std::chrono::seconds(15), [this]() { return workers_->running == 0; })) {
        const int left = workers_->running;
        lock.unlock();
        log("MM: closing, waiting for " + std::to_string(left) + " background worker(s) to finish.");
        lock.lock();
    }
}

namespace {

// 7 Oct 2026: where this thread's log lines wait while it holds the state
// lock (StateLock). Each line used to be formatted, written to the log file
// and flushed to disk on the spot, with the matchmaking lock held, so every
// launcher's once-a-second poll queued behind the disk. Now a line written
// under a StateLock is only noted, and StateLock writes them, in order, once
// the lock is let go. Lines written with no StateLock held go out at once, as
// before.
thread_local std::vector<std::string>* t_stateLockLog = nullptr;
}  // namespace

void MatchmakingService::log(const std::string& line) const
{
    if (t_stateLockLog != nullptr) {
        t_stateLockLog->push_back(line);
        return;
    }
    Logger logger;
    {
        std::lock_guard<std::mutex> lock(callbackMutex_);
        logger = logger_;
    }
    if (logger) {
        logger(line);
    }
}

// Both nudges are only noted here (mutex_ is held by every caller) and are
// sent by StateLock once the lock is let go.
void MatchmakingService::emit_state_nudge(const std::string& lobbyId, const std::string& phase)
{
    pendingNudges_.emplace_back("mm.state", "{\"lobbyId\":\"" + lobbyId + "\",\"phase\":\"" + phase + "\"}");
}

void MatchmakingService::emit_party_nudge()
{
    pendingNudges_.emplace_back("party.state", "{}");
}

MatchmakingService::StateLock::StateLock(MatchmakingService& service)
    : owner(service)
{
    owner.mutex_.lock();
    t_stateLockLog = &logLines;
}

// Lets go of the lock and writes the log lines that were waiting.
MatchmakingService::StateLock::~StateLock()
{
    std::vector<std::pair<std::string, std::string>> nudges;
    nudges.swap(owner.pendingNudges_);
    t_stateLockLog = nullptr;
    owner.mutex_.unlock();
    // The lines noted while the lock was held, written now it is not.
    if (!logLines.empty()) {
        try {
            for (const std::string& line : logLines) {
                owner.log(line);
            }
        } catch (...) {
        }
    }
    if (nudges.empty()) {
        return;
    }
    // A destructor must not throw; a nudge that cannot be sent is only a
    // launcher waiting for its next one-second poll.
    try {
        Broadcast broadcast;
        {
            std::lock_guard<std::mutex> lock(owner.callbackMutex_);
            broadcast = owner.broadcast_;
        }
        if (broadcast) {
            for (const auto& nudge : nudges) {
                broadcast(nudge.first, nudge.second);
            }
        }
    } catch (...) {
    }
}

std::string MatchmakingService::demo_base_url() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return demoBaseUrl_;
}

// Whether a match report (the plugin's POST to /v1/elo/event) may come from this
// address.
bool MatchmakingService::trusts_report_source(const std::string& peerAddress) const
{
    if (peerAddress.empty()) {
        return false;
    }
    if (peerAddress.rfind("127.", 0) == 0 || peerAddress == "::1") {
        return true;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    for (const std::string& trusted : trustedReportIps_) {
        if (trusted == peerAddress) {
            return true;
        }
    }
    const auto host_of = [](const std::string& endpoint) {
        const std::size_t colon = endpoint.rfind(':');
        return colon == std::string::npos ? endpoint : endpoint.substr(0, colon);
    };
    for (const GameServer& server : servers_) {
        if (host_of(server.connect) == peerAddress ||
            (!server.rcon.empty() && host_of(server.rcon) == peerAddress)) {
            return true;
        }
    }
    return false;
}

void MatchmakingService::set_stats_sink(StatsSink sink)
{
    std::lock_guard<std::mutex> lock(mutex_);
    statsSink_ = std::move(sink);
}

std::string MatchmakingService::lobby_mode(const Lobby& lobby)
{
    return lobby.teamIds[0].empty() ? lobby.mode : std::string("team");
}

void MatchmakingService::touch_player_locked(const std::string& playerId)
{
    if (!playerId.empty()) {
        lastSeenAt_[playerId] = now_epoch_seconds();
    }
}

int MatchmakingService::free_server_seats() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return free_server_seats_locked();
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::vector<MatchmakingService::ReadyCheckView> MatchmakingService::ready_checks() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<ReadyCheckView> out;
    for (const auto& entry : lobbiesById_) {
        const std::shared_ptr<Lobby>& lobby = entry.second;
        if (!lobby || lobby->phase != "ready_check") {
            continue;
        }
        ReadyCheckView view;
        view.lobbyId = lobby->lobbyId;
        view.mode = lobby->mode;
        view.league = !lobby->teamIds[0].empty() || !lobby->teamIds[1].empty();
        view.cup = lobby->cup;
        view.endsAt = lobby->readyEndsAt;
        for (const Team& team : lobby->teams) {
            for (const Player& player : team.players) {
                if (lobby->accepted.count(player.id) == 0) {
                    view.waiting.push_back(player.id);
                }
            }
        }
        out.push_back(std::move(view));
    }
    return out;
}

long long MatchmakingService::launcher_last_seen(const std::string& playerId) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto seen = lastSeenAt_.find(playerId);
    return seen == lastSeenAt_.end() ? 0 : seen->second;
}

void MatchmakingService::timer_loop()
{
    // One tick that throws must cost one tick. The thread's own net
    // (spawn_guarded_thread) would END the timer, and with it every ready
    // check, veto turn and lobby release for the rest of the host's run.
    long long lastTickFailureLogAt = 0;
    while (running_.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        try {
        const long long now = now_epoch_seconds();

        StateLock lock(*this);
        // 21 Oct 2026: every 30 s by default (was a fixed 15 s), set by
        // presence_poll_seconds. Each sweep opens an RCON connection to every
        // game server and has it print `status` on its game thread.
        if (++presencePollCounter_ >= presencePollTicks_) {
            presencePollCounter_ = 0;
            start_presence_probe_locked();
        }
        // A "complete" lobby record IS the CONNECT button: it carries the
        // server address the client launches against, and losing it drops the
        // player back to an idle matchmaking page. Collecting it on a flat
        // 5-minute timer meant anyone whose game crashed six minutes in had no
        // way back to their own match. It is now kept for as long as the match
        // looks alive, and released once it demonstrably is not.
        //
        // Holding a finished lobby costs nothing in server allocation:
        // start_server_allocation_locked already skips complete/failed lobbies
        // when looking for a free server, so the pool seat is released at
        // completion, not at collection.
        track_in_game_locked(now);
        tick_queue_health_locked(now);
        tick_party_health_locked(now);
        tick_pending_requeues_locked(now);
        apply_renames_locked();
        tick_server_names_locked();
        track_searches_locked(now);
        refresh_population_locked(now);
        emit_stats_minute_locked(now);

        const bool probeFresh = presencePollAt_ != 0 && now - presencePollAt_ <= kPresenceFreshSeconds;

        // Lobby id + the sentence its players are owed. Collected rather than
        // acted on: releasing a lobby erases it from the map being iterated
        // here, and can form a fresh one into the same map.
        struct Expired {
            std::string lobbyId;
            std::string playerReason;
            bool completed = false;
        };
        std::vector<Expired> expiredLobbies;
        // Collected, not acted on: tearing a lobby down erases it from the map
        // being iterated here, and can form a fresh one into the same map.
        std::vector<std::string> readyCheckTimeouts;
        for (auto& [lobbyId, lobby] : lobbiesById_) {
            if (lobby->phase == "ready_check") {
                if (now >= lobby->readyEndsAt) {
                    readyCheckTimeouts.push_back(lobbyId);
                }
                continue;
            }
            if (lobby->phase == "veto" && now >= lobby->turnEndsAt) {
                const std::vector<int> available = available_maps_locked(*lobby);
                if (available.size() > 1) {
                    const int pick = available[rng_() % available.size()];
                    apply_ban_locked(*lobby, pick, true);
                }
                continue;
            }
            if (lobby->completedAt == 0) {
                continue;
            }
            const long long sinceCompleted = now - lobby->completedAt;

            if (lobby->phase == "failed") {
                if (sinceCompleted > kFailedRetentionSeconds) {
                    expiredLobbies.push_back({lobbyId,
                                              lobby->statusMessage.empty()
                                                  ? std::string("the match was cancelled before it started")
                                                  : lobby->statusMessage,
                                              false});
                }
                continue;
            }
            if (lobby->phase != "complete") {
                continue;
            }

            // Refresh the activity stamp while anyone from the roster is on a
            // game server, and remember who has connected at least once so the
            // connect-window failure can tell who never joined.
            if (probeFresh) {
                bool rosterPresent = false;
                for (const Team& team : lobby->teams) {
                    for (const Player& player : team.players) {
                        if (connectedSteamIds_.count(player.id) != 0) {
                            rosterPresent = true;
                            lobby->connectedPlayers.insert(player.id);
                            lobby->connectedAt.emplace(player.id, now);
                        }
                    }
                }
                if (rosterPresent) {
                    lobby->lastPresenceAt = now;
                }
            }

            // Absence only counts when this lobby's own server answered the
            // sweep; an unreachable server is not proof the match ended.
            const std::string rconTarget = lobby->serverRcon.empty() ? lobby->serverConnect : lobby->serverRcon;
            const bool serverAnswered = probeFresh && !rconTarget.empty() &&
                                        presencePolledAddresses_.count(rconTarget) != 0;
            // A match nobody ever joined, on a server that answers, is not
            // protected by the retention floor: the floor exists for a crashed
            // player's way back, and there is no such player (MM-1).
            const bool noShow = serverAnswered && lobby->lastPresenceAt == 0 &&
                                sinceCompleted > kCompleteNoShowSeconds;
            if (!noShow && sinceCompleted <= kCompleteMinRetentionSeconds) {
                continue;  // connect window: keep no matter what
            }

            // Two sentences per case: what the host logs, and what the player
            // is told. They are not the same audience -- "hard retention
            // ceiling reached" is meaningful to whoever runs the server and
            // meaningless to whoever is looking at a veto page that just
            // emptied.
            const char* logReason = nullptr;
            const char* playerReason = nullptr;
            bool played = false;
            if (serverAnswered && lobby->lastPresenceAt != 0 &&
                now - lobby->lastPresenceAt > kCompleteIdleGraceSeconds) {
                logReason = "match finished (nobody from the roster on the server)";
                playerReason = "your match finished";
                played = true;
            } else if (noShow) {
                logReason = "nobody ever connected";
                playerReason = "nobody connected to that match";
            } else if (sinceCompleted > kCompleteMaxSeconds) {
                logReason = "hard retention ceiling reached";
                playerReason = "your match ended";
                played = lobby->lastPresenceAt != 0;
            }
            if (logReason != nullptr) {
                expiredLobbies.push_back({lobbyId, playerReason, played});
                log("MM: lobby " + lobbyId + " will be released - " + std::string(logReason) + ".");
            }
        }
        for (const std::string& lobbyId : readyCheckTimeouts) {
            const auto found = lobbiesById_.find(lobbyId);
            if (found == lobbiesById_.end() || !found->second) {
                continue;
            }
            Lobby& lobby = *found->second;
            if (lobby.phase != "ready_check") {
                continue;  // the last accept landed while this sweep was running
            }
            log("MM: lobby " + lobbyId + " ready check expired - " +
                std::to_string(lobby.accepted.size()) + " of " + std::to_string(roster_size(lobby)) +
                " players accepted.");
            // Everyone who never accepted committed the offence the penalty
            // ladder tracks; captured before the cancel erases the roster.
            // A launcher that stopped answering could not show the prompt,
            // so its player is not penalised: they lose the seat like
            // everyone else who stayed silent, but not their standing.
            std::vector<std::pair<std::string, std::string>> nonAccepters;
            const long long timeoutNow = now_epoch_seconds();
            for (const Team& team : lobby.teams) {
                for (const Player& player : team.players) {
                    if (lobby.accepted.count(player.id) != 0) {
                        continue;
                    }
                    const auto seen = lastSeenAt_.find(player.id);
                    if (seen == lastSeenAt_.end() ||
                        timeoutNow - seen->second > kAcceptLivenessSeconds) {
                        log("MM: " + player.id + " missed the accept in lobby " + lobbyId +
                            " but their launcher was not responding - no penalty.");
                        searchEndHint_[player.id] = "launcher_closed";
                        continue;
                    }
                    searchEndHint_[player.id] = "accept_missed";
                    nonAccepters.emplace_back(player.id, player.name);
                }
            }
            // No named leaver: the drop set is everyone who stayed silent, and
            // cancel_lobby_and_requeue_locked works that out from the phase.
            lobby.endReason = "ready_expired";
            cancel_lobby_and_requeue_locked(lobby, std::string(),
                                            "not everyone accepted the match in time");
            // After the cancel, so each offender's ban/warning message
            // overrides the neutral line the cancel wrote for them.
            // A Weekly Cup ready check (25 Oct 2026) costs no matchmaking
            // penalty: the cup gives the place to a sub or the match away.
            const bool cupLobby = lobbyId.rfind("cup-", 0) == 0 || lobbyId.rfind("major-", 0) == 0;
            for (const auto& offender : nonAccepters) {
                if (!cupLobby) {
                    record_match_offense_locked(offender.first, offender.second, OffenseKind::NotAccept);
                }
            }
        }

        for (const Expired& expired : expiredLobbies) {
            const auto found = lobbiesById_.find(expired.lobbyId);
            if (found == lobbiesById_.end() || !found->second) {
                continue;
            }
            // Through end_match_locked rather than a bare erase, so a
            // collected lobby leaves the same trail an explicitly ended one
            // does. Erasing it silently is why a match page could go blank
            // with nothing said -- the launcher has a place to print this and
            // was simply never given anything to print.
            if (!expired.completed && found->second->phase == "complete") {
                found->second->endReason = now - found->second->completedAt > kCompleteMaxSeconds ? "ceiling" : "nobody_connected";
            }
            end_match_locked(*found->second, expired.playerReason, expired.completed);
        }

        // A lobby ending (failed, or collected above) hands its game server
        // back to the pool. If groups are still queued because the pool was
        // full when they had enough players, that freed seat is their opening
        // -- form as many lobbies as now fit, here rather than only on the next
        // enqueue, so nobody keeps searching past a server becoming available.
        if (!queue_.empty()) {
            while (try_form_lobby_locked()) {
            }
        }
        } catch (const std::exception& exception) {
            const long long failedAt = now_epoch_seconds();
            if (failedAt - lastTickFailureLogAt >= 60) {
                lastTickFailureLogAt = failedAt;
                log(std::string("MM: timer tick failed and was skipped: ") + exception.what());
            }
        } catch (...) {
            const long long failedAt = now_epoch_seconds();
            if (failedAt - lastTickFailureLogAt >= 60) {
                lastTickFailureLogAt = failedAt;
                log("MM: timer tick failed and was skipped: non-standard exception");
            }
        }
    }
}

std::string engine_map_for(const std::string& displayName)
{
    return engine_map_name(displayName);
}

}  // namespace cs
