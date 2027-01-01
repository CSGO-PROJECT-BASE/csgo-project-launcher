// ---------------------------------------------------------------------------
// A player's profile: name, bio, socials, showcase, commends, reports, perks, today's clips.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

namespace cs {

// Files a player report against another community player (all builds). matchId:
// set when it was filed from a match scoreboard.
bool InventoryManager::submit_player_report(unsigned long long subjectSteamId, const std::string& reason,
                                            std::string& errorOut, const std::string& matchId)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (subjectSteamId == 0) {
        errorOut = "Invalid report subject.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        return repository_->create_report(status_.steamId64, subjectSteamId, reason, errorOut, matchId);
    }
    std::ostringstream request;
    request << own_request_header()
            << "target=" << subjectSteamId << '\n'
            << "reason=" << encode_field(reason) << '\n';
    if (!matchId.empty()) {
        request << "match=" << encode_field(matchId) << '\n';
    }
    std::vector<std::string> lines;
    return remote_call("report", request.str(), lines, errorOut);
}

// Another player's profile bio, or your own. PUBLIC, so there is no viewer
// check: a bio is written to be read by whoever opens the profile.
bool InventoryManager::load_player_bio(unsigned long long targetSteamId, std::string& bioOut,
                                       std::string& errorOut, long long* commendsOut, long long* mvpsOut)
{
    bioOut.clear();
    errorOut.clear();
    if (commendsOut != nullptr) {
        *commendsOut = 0;
    }
    if (mvpsOut != nullptr) {
        *mvpsOut = -1;  // unknown until the host says
    }
    if (targetSteamId == 0) {
        errorOut = "Invalid player.";
        return false;
    }

    const auto parse = [&](const std::vector<std::string>& lines) {
        // Encoded on the wire like every other free-text field, because a bio may
        // legitimately contain the characters this protocol delimits with.
        bioOut = decode_multiline_field(line_value(lines, "bio"));
        if (commendsOut != nullptr) {
            *commendsOut = std::strtoll(line_value(lines, "commends").c_str(), nullptr, 10);
        }
        // An older host sends no mvps line: left at -1 (unknown).
        const std::string mvpsText = line_value(lines, "mvps");
        if (mvpsOut != nullptr && !mvpsText.empty()) {
            *mvpsOut = std::strtoll(mvpsText.c_str(), nullptr, 10);
        }
    };
    const std::string targetLine = "target=" + std::to_string(targetSteamId) + "\n";
    {
        std::vector<std::string> fastLines;
        switch (remote_read("bioget", targetLine, fastLines, errorOut)) {
        case 1:
            parse(fastLines);
            return true;
        case 0:
            return false;
        default:
            break;
        }
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_->get_player_bio(targetSteamId, bioOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        if (commendsOut != nullptr) {
            repository_->count_commends(targetSteamId, *commendsOut);
        }
        if (mvpsOut != nullptr) {
            repository_->count_mvps(targetSteamId, *mvpsOut);
        }
        return true;
    }

    std::vector<std::string> lines;
    if (!remote_call("bioget", own_request_header() + targetLine, lines, errorOut)) {
        return false;
    }
    parse(lines);
    return true;
}

// 19 Nov 2026: a player's social media accounts ("site=name;" pieces,
// player_socials.hpp). As public as the bio. Saving acts as the signed-in player
// only.
bool InventoryManager::load_player_socials(unsigned long long targetSteamId, std::string& socialsOut,
                                           int& broughtInOut, std::string& errorOut)
{
    socialsOut.clear();
    broughtInOut = -1;
    errorOut.clear();
    if (targetSteamId == 0) {
        errorOut = "Invalid player.";
        return false;
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_->get_player_socials(targetSteamId, socialsOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        repository_->creator_code_uses(targetSteamId, broughtInOut);
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("socget", own_request_header() + "target=" + std::to_string(targetSteamId) + "\n", lines,
                     errorOut)) {
        if (errorOut.find("Unknown action") != std::string::npos) {
            errorOut = "This community host has not been updated for socials yet.";
        }
        return false;
    }
    socialsOut = decode_field(line_value(lines, "socials"));
    if (const std::string number = line_value(lines, "broughtIn"); !number.empty()) {
        broughtInOut = std::atoi(number.c_str());
    }
    return true;
}

// Saves a player's links to other websites.
bool InventoryManager::save_player_socials(const std::string& socials, std::string& errorOut)
{
    errorOut.clear();
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.steamId64 == 0) {
        errorOut = "Sign in to link your socials.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        return repository_->set_player_socials(status_.steamId64, socials, errorOut);
    }
    std::vector<std::string> lines;
    if (!remote_call("socset", own_request_header() + "socials=" + encode_field(socials) + "\n", lines, errorOut)) {
        if (errorOut.find("Unknown action") != std::string::npos) {
            errorOut = "This community host has not been updated for socials yet.";
        }
        return false;
    }
    return true;
}

// 19 Nov 2026, free and paid limits: highlight clips the signed-in player has
// made today (UK day), counted on the host so it cannot be reset on the PC.
// record_clip_use counts one more.
bool InventoryManager::clip_uses_today(int& usesOut, std::string& errorOut)
{
    usesOut = 0;
    errorOut.clear();
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (!ready() || status_.steamId64 == 0) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        const long long today = mission_period_start(MissionPeriod::Daily, static_cast<long long>(std::time(nullptr)));
        if (!repository_->clip_uses(status_.steamId64, today, usesOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("clipcount", own_request_header(), lines, errorOut)) {
        if (errorOut.find("Unknown action") != std::string::npos) {
            errorOut = "old host: " + errorOut;
        }
        return false;
    }
    usesOut = std::atoi(line_value(lines, "uses").c_str());
    return true;
}

// Counts a clip that was made, for the week's limit.
bool InventoryManager::record_clip_use(int& usesOut, std::string& errorOut)
{
    usesOut = 0;
    errorOut.clear();
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (!ready() || status_.steamId64 == 0) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        const long long today = mission_period_start(MissionPeriod::Daily, static_cast<long long>(std::time(nullptr)));
        if (!repository_->add_clip_use(status_.steamId64, today, usesOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("clipuse", own_request_header(), lines, errorOut)) {
        if (errorOut.find("Unknown action") != std::string::npos) {
            errorOut = "old host: " + errorOut;
        }
        return false;
    }
    usesOut = std::atoi(line_value(lines, "uses").c_str());
    return true;
}

// Who commended whom in a match.
bool InventoryManager::match_commends(const std::string& matchId,
                                      std::vector<std::pair<unsigned long long, long long>>& countsOut,
                                      std::vector<unsigned long long>& givenByYouOut, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    countsOut.clear();
    givenByYouOut.clear();
    if (!ready() || status_.steamId64 == 0 || matchId.empty() || matchId.size() > 190) {
        errorOut = "Commends are not available.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        return repository_->match_commends(matchId, status_.steamId64, countsOut, givenByYouOut);
    }
    std::ostringstream request;
    request << own_request_header() << "match=" << encode_field(matchId) << '\n';
    std::vector<std::string> lines;
    if (!remote_call("mcommends", request.str(), lines, errorOut)) {
        return false;
    }
    for (const std::string& line : lines) {
        const std::vector<std::string> parts = split_tabs(line);
        if (parts.size() >= 3 && parts[0] == "COUNT") {
            countsOut.emplace_back(std::strtoull(parts[1].c_str(), nullptr, 10),
                                   std::strtoll(parts[2].c_str(), nullptr, 10));
        } else if (parts.size() >= 2 && parts[0] == "GIVEN") {
            givenByYouOut.push_back(std::strtoull(parts[1].c_str(), nullptr, 10));
        }
    }
    return true;
}

// Commends a teammate from a recent match. The host checks every rule.
bool InventoryManager::commend_player(unsigned long long targetSteamId, const std::string& matchId,
                                      std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.steamId64 == 0) {
        errorOut = "Sign in to commend players.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        return repository_->commend_player(status_.steamId64, targetSteamId, matchId, errorOut);
    }
    std::ostringstream request;
    request << own_request_header() << "target=" << targetSteamId << '\n'
            << "match=" << encode_field(matchId) << '\n';
    std::vector<std::string> lines;
    return remote_call("commend", request.str(), lines, errorOut);
}

// Writes YOUR OWN bio. An empty string clears it.
bool InventoryManager::set_own_bio(const std::string& bio, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    // The SUBJECT is the signed-in account and is not a parameter. There is
    // deliberately no path through this class that writes text onto another
    // player's profile.
    if (status_.steamId64 == 0) {
        errorOut = "Sign in to write a bio.";
        return false;
    }

    if (status_.backendMode == BackendMode::HostDatabase) {
        return repository_->set_player_bio(status_.steamId64, bio, errorOut);
    }

    std::ostringstream request;
    request << own_request_header() << "bio=" << encode_multiline_field(bio) << '\n';
    std::vector<std::string> lines;
    if (remote_call("bioset", request.str(), lines, errorOut)) {
        return true;
    }

    // The host answered, and what it said was that it has never heard of the
    // verb. That is not a rejected bio -- it is an out-of-date COMMUNITY HOST,
    // and "Unknown action." under a text box is a sentence nobody can act on.
    //
    // Same rewrite, and the same narrow rule, as the money-trade verb above:
    // only this one refusal, only for this verb. Every other message a host
    // sends is its own reasoning about this particular request, and passing
    // those through unedited is what happens everywhere else. This is the
    // single case where the launcher knows something about the message that
    // the host could not have known -- that the verb is NEW.
    if (errorOut.find("Unknown action") != std::string::npos) {
        errorOut = "This community host has not been updated for profile bios yet. "
                   "The host operator needs to update it before bios can be saved.";
    }
    return false;
}

// The signed-in player's role for the personal coach ("" = automatic).
bool InventoryManager::set_own_coach_role(const std::string& tRole, const std::string& ctRole, bool igl,
                                          std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    // Like the bio: the subject is always the signed-in account.
    if (status_.steamId64 == 0) {
        errorOut = "Sign in to pick a role.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        return repository_->set_coach_role(status_.steamId64, tRole, ctRole, igl, errorOut);
    }
    std::ostringstream request;
    request << own_request_header() << "t=" << encode_field(tRole) << '\n'
            << "ct=" << encode_field(ctRole) << '\n' << "igl=" << (igl ? 1 : 0) << '\n';
    std::vector<std::string> lines;
    if (remote_call("coachroleset", request.str(), lines, errorOut)) {
        return true;
    }
    if (errorOut.find("Unknown action") != std::string::npos) {
        errorOut = "This community host has not been updated for coach roles yet.";
    }
    return false;
}

// Sets the signed-in player's chosen display name; "" goes back to the Steam
// persona. Subject is the signed-in account, as with the bio. On success
// status().personaName already reflects the change.
bool InventoryManager::set_own_display_name(const std::string& name, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.steamId64 == 0) {
        errorOut = "Sign in to change your name.";
        return false;
    }

    std::string stored;
    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_->set_player_display_name(status_.steamId64, name, errorOut)) {
            return false;
        }
        repository_->get_player_display_name(status_.steamId64, stored);
        if (nameChangedHandler_ && !stored.empty()) {
            nameChangedHandler_(status_.steamId64, stored);
        }
    } else {
        std::ostringstream request;
        request << own_request_header() << "name=" << encode_field(name) << '\n';
        std::vector<std::string> lines;
        if (!remote_call("nameset", request.str(), lines, errorOut)) {
            // The same narrow rewrite set_own_bio makes: "Unknown action." is
            // a host that predates the verb, not a refused name.
            if (errorOut.find("Unknown action") != std::string::npos) {
                errorOut = "This community host has not been updated for display names yet. "
                           "The host operator needs to update it before names can be changed.";
            }
            return false;
        }
        stored = decode_field(line_value(lines, "name"));
    }
    // Adopt what the host stored: sanitised, or empty for "back to Steam".
    // An empty answer only counts while no name is known: names are locked
    // once chosen, so for a player who already has one an empty answer means
    // the host could not read it back, not that it was removed (10 Oct 2026,
    // the same rule as the load answer).
    if (!stored.empty()) {
        status_.personaName = stored;
        status_.displayNameChosen = true;
    } else if (!status_.displayNameChosen) {
        status_.personaName = status_.steamPersonaName;
    }
    publish_identity();
    return true;
}

// A PAID name change (the Shop's Name Change, 27 Sep 2026). Once a player has
// chosen a name it is locked, and this is the only way to change it.
bool InventoryManager::buy_own_name_change(const std::string& name, const std::string& requestKey,
                                           long long& chargedCentsOut, long long& balanceCentsOut,
                                           std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    chargedCentsOut = 0;
    balanceCentsOut = -1;
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.steamId64 == 0) {
        errorOut = "Sign in to change your name.";
        return false;
    }

    std::string stored;
    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_->buy_display_name_change(status_.steamId64, name, requestKey, stored,
                                                  chargedCentsOut, balanceCentsOut, errorOut)) {
            return false;
        }
        if (nameChangedHandler_ && !stored.empty()) {
            nameChangedHandler_(status_.steamId64, stored);
        }
    } else {
        std::ostringstream request;
        request << own_request_header() << "name=" << encode_field(name) << '\n'
                << "key=" << encode_field(requestKey) << '\n';
        std::vector<std::string> lines;
        if (!remote_call("namebuy", request.str(), lines, errorOut)) {
            if (errorOut.find("Unknown action") != std::string::npos) {
                errorOut = "This community host has not been updated for paid name changes yet. "
                           "The host operator needs to update it first.";
            }
            return false;
        }
        stored = decode_field(line_value(lines, "name"));
        chargedCentsOut = std::strtoll(line_value(lines, "priceCents").c_str(), nullptr, 10);
        const std::string balance = line_value(lines, "balanceCents");
        balanceCentsOut = balance.empty() ? -1 : std::strtoll(balance.c_str(), nullptr, 10);
    }
    if (!stored.empty()) {
        status_.personaName = stored;
        status_.displayNameChosen = true;
        publish_identity();
    }
    return true;
}

// What a name change costs right now, in US cents (the host's setting).
bool InventoryManager::name_change_price(long long& centsOut, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    centsOut = 0;
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_->name_change_price_cents(centsOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("nameprice", own_request_header(), lines, errorOut)) {
        return false;
    }
    centsOut = std::strtoll(line_value(lines, "priceCents").c_str(), nullptr, 10);
    return centsOut > 0;
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::admin_set_name_change_price(long long cents, long long& storedOut,
                                                   std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    storedOut = 0;
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) || !isAdmin ||
            !perms.spawnItems) {
            errorOut = "Admin access denied.";
            return false;
        }
        if (!repository_->set_name_change_price_cents(cents, status_.steamId64, errorOut)) {
            return false;
        }
        return repository_->name_change_price_cents(storedOut);
    }
    std::ostringstream request;
    request << own_request_header() << "cents=" << cents << '\n';
    std::vector<std::string> lines;
    if (!remote_call("namepriceset", request.str(), lines, errorOut)) {
        if (errorOut.find("Unknown action") != std::string::npos) {
            errorOut = "This community host has not been updated for name change prices yet.";
        }
        return false;
    }
    storedOut = std::strtoll(line_value(lines, "priceCents").c_str(), nullptr, 10);
    return true;
}

// What a player's membership gives them.
bool InventoryManager::member_perks(MemberPerks& perksOut, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    perksOut = MemberPerks();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_->member_perks(perksOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("memberperks", own_request_header(), lines, errorOut)) {
        if (errorOut.find("Unknown action") != std::string::npos) {
            errorOut = "This community host has not been updated for member perks yet.";
        }
        return false;
    }
    for (const std::string& line : lines) {
        const std::size_t equals = line.find('=');
        if (equals != std::string::npos) {
            member_perks_set(perksOut, line.substr(0, equals), line.substr(equals + 1));
        }
    }
    return true;
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::admin_set_member_perks(const MemberPerks& perks, MemberPerks& storedOut,
                                              std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    storedOut = perks;
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) || !isAdmin ||
            !perms.spawnItems) {
            errorOut = "Admin access denied.";
            return false;
        }
        if (!repository_->set_member_perks(perks, status_.steamId64, errorOut)) {
            return false;
        }
        return repository_->member_perks(storedOut);
    }
    std::vector<std::string> lines;
    if (!remote_call("memberperksset", own_request_header() + member_perks_text(perks, '\n'), lines, errorOut)) {
        if (errorOut.find("Unknown action") != std::string::npos) {
            errorOut = "This community host has not been updated for member perks yet.";
        }
        return false;
    }
    storedOut = MemberPerks();
    for (const std::string& line : lines) {
        const std::size_t equals = line.find('=');
        if (equals != std::string::npos) {
            member_perks_set(storedOut, line.substr(0, equals), line.substr(equals + 1));
        }
    }
    return true;
}

// Clears somebody else's bio. Admin only, re-authorised server-side. CLEAR,
// never SET.
bool InventoryManager::clear_player_bio(unsigned long long targetSteamId, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (targetSteamId == 0) {
        errorOut = "Invalid player.";
        return false;
    }

    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) || !isAdmin ||
            !perms.banPlayers) {
            errorOut = "Admin access denied.";
            return false;
        }
        // An EMPTY string, always. This is the only difference between this
        // and set_own_bio that matters: an admin removes, and cannot write.
        if (!repository_->set_player_bio(targetSteamId, std::string(), errorOut)) {
            return false;
        }
        repository_->audit_admin_action(status_.steamId64, "bio_clear", targetSteamId,
                                        std::string());
        return true;
    }

    std::ostringstream request;
    request << own_request_header() << "target=" << targetSteamId << '\n';
    std::vector<std::string> lines;
    if (remote_call("bioclear", request.str(), lines, errorOut)) {
        return true;
    }
    // As above. A moderator told "Unknown action." while looking at something
    // they want taken down is a moderator who cannot tell a broken button from
    // a host that simply predates the feature.
    if (errorOut.find("Unknown action") != std::string::npos) {
        errorOut = "This community host has not been updated for profile bios yet, "
                   "so there is nothing stored for it to clear.";
    }
    return false;
}

// M39: replace the signed-in player's profile showcase (host item ids, in slot
// order; empty clears it). The subject is always the signed-in account, like a
// bio.
bool InventoryManager::set_profile_showcase(const std::vector<long long>& itemIds, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.steamId64 == 0) {
        errorOut = "Sign in to set a showcase.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        return repository_->set_showcase(status_.steamId64, itemIds, errorOut);
    }
    std::ostringstream request;
    request << own_request_header() << "items=";
    for (std::size_t i = 0; i < itemIds.size(); ++i) {
        request << (i ? "," : "") << itemIds[i];
    }
    request << '\n';
    std::vector<std::string> lines;
    if (remote_call("sshow", request.str(), lines, errorOut)) {
        return true;
    }
    if (errorOut.find("Unknown action") != std::string::npos) {
        errorOut = "This community host has not been updated for profile showcases yet.";
    }
    return false;
}

}  // namespace cs
