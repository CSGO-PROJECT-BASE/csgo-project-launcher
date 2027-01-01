// ---------------------------------------------------------------------------
// Accepting the terms (22 Dec 2026). The rules are in legal_rules.hpp.
//
// Host side: legal_state says whether this signed-in player must see the
// accept screen, and with which versions; legal_accept records the ticks.
// Two tables, made here the first time they are needed:
//   legal_acceptance      one row a player: what they accepted last, and when
//   legal_acceptance_log  every acceptance, never changed (who, what, when)
// No date of birth is ever stored: only the age they said they were at least.
//
// Launcher side: legal_state and legal_accept ask the host.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

#include "csgo_project/launcher_activity.hpp"
#include "csgo_project/fps_share.hpp"
#include "csgo_project/legal_rules.hpp"

namespace cs {

namespace {

const char* const kLegalTables[] = {
    "CREATE TABLE IF NOT EXISTS legal_acceptance ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " terms_version VARCHAR(16) NOT NULL DEFAULT '',"
    " eula_version VARCHAR(16) NOT NULL DEFAULT '',"
    " privacy_version VARCHAR(16) NOT NULL DEFAULT '',"
    " min_age INT NOT NULL DEFAULT 0,"
    " fps_sharing TINYINT NOT NULL DEFAULT 2,"
    " accepted_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
    "CREATE TABLE IF NOT EXISTS legal_acceptance_log ("
    " id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " terms_version VARCHAR(16) NOT NULL DEFAULT '',"
    " eula_version VARCHAR(16) NOT NULL DEFAULT '',"
    " privacy_version VARCHAR(16) NOT NULL DEFAULT '',"
    " min_age INT NOT NULL DEFAULT 0,"
    " fps_sharing TINYINT NOT NULL DEFAULT 2,"
    " accepted_at BIGINT NOT NULL DEFAULT 0,"
    " install_id VARCHAR(32) NOT NULL DEFAULT '',"
    " PRIMARY KEY (id),"
    " KEY ix_legal_acceptance_log_player (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
};

}  // namespace

// The answer to every question about the legal papers: which ones there are and
// what the player chose.
std::string InventoryManager::handle_legal_locked(const std::string& action, const std::vector<std::string>& lines,
                                                  unsigned long long steamId64, const std::string& presentedToken)
{
#ifndef CS_ADMIN_BUILD
    (void)action;
    (void)lines;
    (void)steamId64;
    (void)presentedToken;
    return error_response("This launcher build cannot host the inventory service.");
#else
    bool tokenMatches = false;
    if (!player_token_matches_locked(steamId64, presentedToken, tokenMatches)) {
        return error_response("Identity lookup failed: " + repository_->last_error());
    }
    if (!tokenMatches) {
        return error_response("Identity token mismatch — load the inventory first to register this launcher.");
    }
    static bool tablesMade = false;
    if (!tablesMade) {
        bool all = true;
        for (const char* sql : kLegalTables) {
            all = database_.execute(sql) && all;
        }
        if (!all) {
            return error_response("legal_busy|The terms could not be read just now.");
        }
        tablesMade = true;
    }

    // Review round 2 (23 Dec 2026): every choice is legal::state_for and
    // legal::plan_accept (legal_rules.hpp, tested in tools/legal_rules_tests.cpp).
    // Errors carry a code before the bar for the launcher to put in the
    // player's language: legal_busy, legal_changed, legal_settings.
    legal::Versions current;
    current.terms = legal::clean_version(settings_.legalTermsVersion, "1");
    current.eula = legal::clean_version(settings_.legalEulaVersion, "1");
    current.privacy = legal::clean_version(settings_.legalPrivacyVersion, "1");
    current.minAge = legal::clean_min_age(settings_.legalMinAge);
    if (!legal::settings_ok(current)) {
        static bool told = false;
        if (!told) {
            told = true;
            log_warn("invsvc", "A legal_*_version setting has a slip in it (letters, digits, dots and dashes only, "
                               "16 at most). Nobody is asked to accept the terms until it is fixed.");
        }
        return error_response("legal_settings|The terms can't be checked just now.");
    }
    const bool collecting = settings_.legalFps;

    std::vector<DbRow> rows;
    if (!database_.query("SELECT terms_version, eula_version, privacy_version, min_age, fps_sharing"
                         " FROM legal_acceptance WHERE steam_id=?",
                         {steamId64}, rows)) {
        return error_response("legal_busy|The terms could not be read just now.");
    }
    const bool hasRow = !rows.empty();
    legal::Versions accepted;
    int savedFps = legal::kFpsNotAsked;
    if (hasRow) {
        accepted.terms = rows.front().columns[0].value_or(std::string());
        accepted.eula = rows.front().columns[1].value_or(std::string());
        accepted.privacy = rows.front().columns[2].value_or(std::string());
        accepted.minAge = std::atoi(rows.front().columns[3].value_or("0").c_str());
        savedFps = legal::clean_fps(std::atoi(rows.front().columns[4].value_or("2").c_str()));
    }

    if (action == "legal_state") {
        const legal::StateAnswer answer = legal::state_for(hasRow, accepted, savedFps, current, collecting);
        std::ostringstream out;
        out << "ok=1\n"
            << "needed=" << (answer.needed ? 1 : 0) << '\n'
            << "changed=" << (answer.changed ? 1 : 0) << '\n'
            << "fpsonly=" << (answer.fpsOnly ? 1 : 0) << '\n'
            << "terms=" << current.terms << '\n'
            << "eula=" << current.eula << '\n'
            << "privacy=" << current.privacy << '\n'
            << "age=" << current.minAge << '\n'
            << "note=" << encode_field(settings_.legalChangeNote) << '\n'
            << "fps=" << (collecting ? 1 : 0) << '\n'
            << "fpssaved=" << savedFps << '\n'
            << "fpsstartson=" << (settings_.legalFpsStartsOn ? 1 : 0) << '\n'
            << "fpscollect=" << (legal::may_collect_fps(collecting, hasRow, savedFps) ? 1 : 0) << '\n';
        return out.str();
    }

    // legal_fps_set (23 Dec 2026): the Settings switch. Only for a player who
    // has accepted, and only while FPS is collected (the switch is not shown
    // otherwise). Writes a lasting log row only when the answer changes.
    if (action == "legal_fps_set") {
        if (!collecting || !hasRow) {
            return error_response("legal_fps_off|FPS sharing is not open just now.");
        }
        const int wanted = line_value(lines, "fps") == "1" ? legal::kFpsOn : legal::kFpsOff;
        if (wanted == savedFps) {
            return "ok=1\nsame=1\n";
        }
        const long long now = static_cast<long long>(std::time(nullptr));
        std::string install = decode_field(line_value(lines, "install"));
        if (install.size() > 32) {
            install.clear();
        }
        if (!database_.execute("UPDATE legal_acceptance SET fps_sharing=? WHERE steam_id=?",
                               {static_cast<long long>(wanted), steamId64}) ||
            !database_.execute("INSERT INTO legal_acceptance_log (steam_id, terms_version, eula_version,"
                               " privacy_version, min_age, fps_sharing, accepted_at, install_id)"
                               " VALUES (?,?,?,?,?,?,?,?)",
                               {steamId64, accepted.terms, accepted.eula, accepted.privacy,
                                static_cast<long long>(accepted.minAge), static_cast<long long>(wanted), now,
                                install})) {
            return error_response("legal_busy|That didn't save.");
        }
        return "ok=1\n";
    }

    // legal_accept: the launcher sends only with every box ticked (or, for the
    // FPS-only question, the versions it was shown). fps is 1, 0, or 2 when the
    // switch was not shown; an older launcher sends 1 or 0 without a switch,
    // which is why "fpsasked=1" must come with it for a 1 or 0 to count.
    legal::Versions sent;
    sent.terms = line_value(lines, "terms");
    sent.eula = line_value(lines, "eula");
    sent.privacy = line_value(lines, "privacy");
    sent.minAge = std::atoi(line_value(lines, "age").c_str());
    int sentFps = legal::kFpsNotAsked;
    if (line_value(lines, "fpsasked") == "1") {
        sentFps = legal::clean_fps(std::atoi(line_value(lines, "fps").c_str()));
    }
    const legal::AcceptPlan plan =
        legal::plan_accept(current, sent, sentFps, collecting, hasRow, accepted, savedFps);
    if (plan.outcome == legal::AcceptOutcome::Changed) {
        return error_response("legal_changed|The pages changed while you were reading.");
    }
    if (plan.outcome == legal::AcceptOutcome::Same) {
        return "ok=1\nsame=1\n";
    }
    if (plan.outcome != legal::AcceptOutcome::Save) {
        return error_response("legal_settings|The terms can't be checked just now.");
    }
    std::string install = decode_field(line_value(lines, "install"));
    if (install.size() > 32) {
        install.clear();
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    if (!database_.execute("REPLACE INTO legal_acceptance (steam_id, terms_version, eula_version, privacy_version,"
                           " min_age, fps_sharing, accepted_at) VALUES (?,?,?,?,?,?,?)",
                           {steamId64, current.terms, current.eula, current.privacy,
                            static_cast<long long>(current.minAge), static_cast<long long>(plan.fps), now}) ||
        !database_.execute("INSERT INTO legal_acceptance_log (steam_id, terms_version, eula_version, privacy_version,"
                           " min_age, fps_sharing, accepted_at, install_id) VALUES (?,?,?,?,?,?,?,?)",
                           {steamId64, current.terms, current.eula, current.privacy,
                            static_cast<long long>(current.minAge), static_cast<long long>(plan.fps), now,
                            install})) {
        return error_response("legal_busy|That didn't save.");
    }
    return "ok=1\n";
#endif
}

// What the player still has to read or accept.
bool InventoryManager::legal_state(LegalState& stateOut, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    stateOut = LegalState();
    errorOut.clear();
    // No answer from the host is a no: a new account on this PC, or a host
    // that cannot be reached, never measures on the last account's yes. Set
    // once on the way out (not "no" first and then "yes"), so opening
    // Settings during a game does not throw that game's figures away.
    bool allowedAfter = false;
    struct ApplyOnExit {
        InventoryManager* self;
        bool* value;
        ~ApplyOnExit()
        {
            self->fpsShareAllowed_ = *value;
            fps_share::set_allowed(*value);
        }
    } applyOnExit{this, &allowedAfter};
    if (!ready() || !serviceClient_ || status_.steamId64 == 0) {
        errorOut = "The launcher is not connected to the community server.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        errorOut = "This launcher is the host.";
        return false;
    }
    std::vector<std::string> lines;
    if (!remote_call("legal_state", own_request_header(), lines, errorOut)) {
        return false;
    }
    if (line_value(lines, "terms").empty()) {
        errorOut = "The community server is too old to ask.";
        return false;
    }
    stateOut.needed = line_value(lines, "needed") == "1";
    stateOut.changed = line_value(lines, "changed") == "1";
    stateOut.terms = line_value(lines, "terms");
    stateOut.eula = line_value(lines, "eula");
    stateOut.privacy = line_value(lines, "privacy");
    stateOut.minAge = legal::clean_min_age(std::atoi(line_value(lines, "age").c_str()));
    stateOut.changeNote = decode_field(line_value(lines, "note"));
    stateOut.fps = line_value(lines, "fps") == "1";
    stateOut.fpsOnly = stateOut.fps && line_value(lines, "fpsonly") == "1";
    // A real earlier answer shows as it was; a player never asked sees the
    // host's legal_fps_starts_on (the owner wants on; the solicitor decides).
    const std::string saved = line_value(lines, "fpssaved");
    stateOut.fpsOn = saved == "1" || (saved != "0" && line_value(lines, "fpsstartson") != "0");
    stateOut.fpsCollect = line_value(lines, "fpscollect") == "1";
    // Turned off on this PC while the host could not be told (review round
    // 1): it stays off here, shows as off, and the "off" is sent again now.
    if (stateOut.fpsCollect && fps_share::locally_off(status_.steamId64)) {
        stateOut.fpsCollect = false;
        stateOut.fpsOn = false;
        std::ostringstream retry;
        retry << own_request_header() << "fps=0\n"
              << "install=" << encode_field(LauncherActivity::get().install_id()) << '\n';
        std::vector<std::string> retryLines;
        std::string retryError;
        if (remote_call("legal_fps_set", retry.str(), retryLines, retryError)) {
            fps_share::set_locally_off(status_.steamId64, false);
        }
    }
    allowedAfter = stateOut.fpsCollect;
    stateOut.steamId64 = status_.steamId64;
    return true;
}

// fps: legal::kFpsOn, kFpsOff, or kFpsNotAsked when the switch was hidden.
bool InventoryManager::legal_accept(const LegalState& shown, int fps, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready() || !serviceClient_ || status_.steamId64 == 0) {
        errorOut = "legal_busy|The launcher is not connected to the community server.";
        return false;
    }
    // The acceptance belongs to the account the screen was shown for (review
    // round 2): if the Steam account changed meanwhile, nothing is saved.
    if (shown.steamId64 == 0 || shown.steamId64 != status_.steamId64) {
        errorOut = "legal_account|The Steam account changed.";
        return false;
    }
    std::ostringstream request;
    request << own_request_header() << "terms=" << shown.terms << '\n'
            << "eula=" << shown.eula << '\n'
            << "privacy=" << shown.privacy << '\n'
            << "age=" << shown.minAge << '\n'
            << "fps=" << legal::clean_fps(fps) << '\n'
            << "fpsasked=" << (fps == legal::kFpsNotAsked ? 0 : 1) << '\n'
            << "install=" << encode_field(LauncherActivity::get().install_id()) << '\n';
    std::vector<std::string> lines;
    if (!remote_call("legal_accept", request.str(), lines, errorOut)) {
        return false;
    }
    // Only a real yes on the screen allows collecting; "not asked" never does.
    fpsShareAllowed_ = shown.fps && fps == legal::kFpsOn;
    fps_share::set_allowed(fpsShareAllowed_.load());
    return true;
}

// The Settings switch (23 Dec 2026). On success the launcher's own answer
// changes at once, so the next game start follows it.
bool InventoryManager::legal_fps_set(bool on, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    // "Off" is off on this PC straight away, whatever the host says (review
    // round 1): nothing more is measured or sent from here, and the "off" is
    // kept on this PC and sent again until the host has it.
    if (!on) {
        fpsShareAllowed_ = false;
        fps_share::set_allowed(false);
        fps_share::set_locally_off(status_.steamId64, true);
    }
    if (!ready() || !serviceClient_ || status_.steamId64 == 0) {
        errorOut = on ? "legal_busy|The launcher is not connected to the community server."
                      : "legal_offhere|Off on this PC; the server is told next time.";
        return false;
    }
    std::ostringstream request;
    request << own_request_header() << "fps=" << (on ? 1 : 0) << '\n'
            << "install=" << encode_field(LauncherActivity::get().install_id()) << '\n';
    std::vector<std::string> lines;
    if (!remote_call("legal_fps_set", request.str(), lines, errorOut)) {
        if (!on) {
            errorOut = "legal_offhere|Off on this PC; the server is told next time.";
        }
        return false;
    }
    fps_share::set_locally_off(status_.steamId64, false);
    fpsShareAllowed_ = on;
    fps_share::set_allowed(fpsShareAllowed_.load());
    return true;
}

}  // namespace cs
