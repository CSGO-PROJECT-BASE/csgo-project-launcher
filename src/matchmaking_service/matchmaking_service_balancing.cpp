// ---------------------------------------------------------------------------
// The Admin page's Balancing settings.
//
// Split out of matchmaking_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "matchmaking_service_internal.hpp"

namespace cs {

// ---- Balancing (admin Balancing page, 27 Oct 2026) ----------------------
//
// csgo_project_balancing.cfg beside the host, written only by the admin
// page. Every line is optional: a line that is missing (or will not read as
// a number) leaves that setting as the matchmaking cfg or the default had it.
void MatchmakingService::load_balancing_locked()
{
    if (stateDirectory_.empty()) {
        return;
    }
    std::ifstream file(stateDirectory_ / "csgo_project_balancing.cfg");
    if (!file.is_open()) {
        return;  // nothing saved yet
    }
    std::ostringstream contents;
    contents << file.rdbuf();
    const auto values = parse_kv_lines(contents.str());
    const auto number = [&values](const char* key, int& target, int low, int high) {
        const auto found = values.find(key);
        if (found == values.end()) {
            return;
        }
        try {
            target = std::max(low, std::min(high, std::stoi(trim(found->second))));
        } catch (...) {}
    };
    if (const auto found = values.find("party_rank_limits"); found != values.end()) {
        partyRankLimits_ = trim(found->second) != "0";
    }
    number("max_party_size", maxPartySize_, 1, 5);
    number("star_spread", partyRankSettings_.star.maxSpread, 0, party_rank::kMaxSpread);
    number("star_party", partyRankSettings_.star.maxPartySize, 1, 5);
    number("a_spread", partyRankSettings_.a.maxSpread, 0, party_rank::kMaxSpread);
    number("a_party", partyRankSettings_.a.maxPartySize, 1, 5);
    number("b_spread", partyRankSettings_.b.maxSpread, 0, party_rank::kMaxSpread);
    number("b_party", partyRankSettings_.b.maxPartySize, 1, 5);
    number("rest_spread", partyRankSettings_.rest.maxSpread, 0, party_rank::kMaxSpread);
    number("rest_party", partyRankSettings_.rest.maxPartySize, 1, 5);
    if (const auto found = values.find("saved_at"); found != values.end()) {
        balancingSavedAt_ = std::strtoll(found->second.c_str(), nullptr, 10);
    }
    if (const auto found = values.find("saved_by"); found != values.end()) {
        balancingSavedBy_ = found->second;
    }
    log("MM: balancing - parties of up to " + std::to_string(maxPartySize_) + ", rank limits " +
        (partyRankLimits_ ? "on" : "off") + " (Star " + std::to_string(partyRankSettings_.star.maxSpread) +
        " apart, A " + std::to_string(partyRankSettings_.a.maxSpread) + ", B " +
        std::to_string(partyRankSettings_.b.maxSpread) + ", C to E " +
        std::to_string(partyRankSettings_.rest.maxSpread) + ").");
}

// Saves the settings for making teams.
void MatchmakingService::save_balancing_locked() const
{
    if (stateDirectory_.empty()) {
        return;
    }
    // Same as the map pools: written beside the real file, then moved over it.
    const std::filesystem::path finalPath = stateDirectory_ / "csgo_project_balancing.cfg";
    const std::filesystem::path tempPath = stateDirectory_ / "csgo_project_balancing.cfg.new";
    const auto write_to = [this](const std::filesystem::path& target) {
        std::ofstream file(target, std::ios::trunc);
        if (!file.is_open()) {
            return false;
        }
        file << "# Saved by the admin launcher's Balancing page. Change these there rather than here.\n"
             << "# These win over max_party_size= and party_rank_limits= in csgo_project_matchmaking.cfg.\n"
             << "# spread = how many ranks below the party's best player everyone has to be.\n"
             << "# party = the biggest party allowed when the best player is in that group.\n"
             << "party_rank_limits=" << (partyRankLimits_ ? 1 : 0) << '\n'
             << "max_party_size=" << maxPartySize_ << '\n'
             << "star_spread=" << partyRankSettings_.star.maxSpread << '\n'
             << "star_party=" << partyRankSettings_.star.maxPartySize << '\n'
             << "a_spread=" << partyRankSettings_.a.maxSpread << '\n'
             << "a_party=" << partyRankSettings_.a.maxPartySize << '\n'
             << "b_spread=" << partyRankSettings_.b.maxSpread << '\n'
             << "b_party=" << partyRankSettings_.b.maxPartySize << '\n'
             << "rest_spread=" << partyRankSettings_.rest.maxSpread << '\n'
             << "rest_party=" << partyRankSettings_.rest.maxPartySize << '\n'
             << "saved_at=" << balancingSavedAt_ << '\n'
             << "saved_by=" << balancingSavedBy_ << '\n';
        file.flush();
        return static_cast<bool>(file);
    };
    std::error_code moveError;
    if (write_to(tempPath)) {
        std::filesystem::rename(tempPath, finalPath, moveError);
        if (!moveError) {
            return;
        }
    }
    write_to(finalPath);
}

std::string MatchmakingService::balancing_reply_locked() const
{
    std::ostringstream out;
    out << "ok=1\n"
        << "partyRankLimits=" << (partyRankLimits_ ? 1 : 0) << '\n'
        << "maxPartySize=" << maxPartySize_ << '\n'
        << "starSpread=" << partyRankSettings_.star.maxSpread << '\n'
        << "starParty=" << partyRankSettings_.star.maxPartySize << '\n'
        << "aSpread=" << partyRankSettings_.a.maxSpread << '\n'
        << "aParty=" << partyRankSettings_.a.maxPartySize << '\n'
        << "bSpread=" << partyRankSettings_.b.maxSpread << '\n'
        << "bParty=" << partyRankSettings_.b.maxPartySize << '\n'
        << "restSpread=" << partyRankSettings_.rest.maxSpread << '\n'
        << "restParty=" << partyRankSettings_.rest.maxPartySize << '\n'
        << "savedAt=" << balancingSavedAt_ << '\n'
        << "savedBy=" << balancingSavedBy_ << '\n';
    return out.str();
}

}  // namespace cs
