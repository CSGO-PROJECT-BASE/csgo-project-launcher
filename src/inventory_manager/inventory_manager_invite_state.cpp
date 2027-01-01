// ---------------------------------------------------------------------------
// Where a new player's request for an invitation code is up to (22 Dec 2026).
//
// Asked by the sign-up screen before there is any account, so it carries no
// sign-in, only the Steam id the launcher sees. The host answers with a plain
// state and never a code (inventory_manager_service_requests.cpp,
// invite_state).
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

#include "csgo_project/launcher_activity.hpp"
#include "csgo_project/steam_proof.hpp"

namespace cs {

bool InventoryManager::invite_state(std::string& stateOut, long long& retryAtOut, std::string& webVerifyUrlOut,
                                    std::string& errorOut, bool* discordOptionalOut)
{
    if (discordOptionalOut) {
        *discordOptionalOut = false;
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    stateOut.clear();
    retryAtOut = 0;
    webVerifyUrlOut.clear();
    errorOut.clear();
    if (!ready() || !serviceClient_) {
        errorOut = "The launcher is not connected to the community server.";
        return false;
    }
    if (status_.steamId64 == 0) {
        errorOut = "Steam is not running, so the launcher does not know which account this is.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        errorOut = "This launcher is the host.";
        return false;
    }
    // The install id, for the host's limit on how often one PC may ask; and
    // a Steam sign-in from this PC's browser when there is one, so the host
    // may give the whole answer (it does not use the sign-in up).
    std::ostringstream request;
    request << own_request_header() << "install=" << encode_field(LauncherActivity::get().install_id()) << '\n';
    std::string claimCode;
    std::string claimVerifier;
    if (SteamProofJob::instance().proof_for(status_.steamId64, claimCode, claimVerifier)) {
        request << "claimcode=" << claimCode << '\n' << "claimverifier=" << claimVerifier << '\n';
    }
    std::vector<std::string> lines;
    if (!remote_call("invite_state", request.str(), lines, errorOut)) {
        return false;
    }
    const std::string state = line_value(lines, "state");
    static const char* const kStates[] = {"player", "code", "checking", "staff", "fix", "denied", "none"};
    bool known = false;
    for (const char* name : kStates) {
        known = known || state == name;
    }
    if (!known) {
        errorOut = "The community server did not say.";
        return false;
    }
    stateOut = state;
    retryAtOut = std::strtoll(line_value(lines, "retry").c_str(), nullptr, 10);
    const std::string web = decode_field(line_value(lines, "webverify"));
    if (web.rfind("https://", 0) == 0) {
        webVerifyUrlOut = web;
    }
    if (discordOptionalOut) {
        *discordOptionalOut = line_value(lines, "discordoptional") == "1";
    }
    lastInviteStateProven_ = line_value(lines, "proven") == "1";
    joinOffered_ = line_value(lines, "join") == "1";
    return true;
}

}  // namespace cs
