// ---------------------------------------------------------------------------
// Signing in and out, bans and the account lock.
//
// Split out of web_view_host.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#if defined(CS_HAVE_WEBVIEW2)

#include "web_view_host_impl.hpp"

namespace cs {

// Non-interactive sign-in, the same one GraphicalClient performs at
// startup: when a valid 7-day token is on disk for the detected Steam
// user, log in without asking. No token now means the page shows the
// sign-in screen rather than a silently signed-out client.
void WebViewHost::Impl::sign_in_if_remembered()
{
    const InventoryManager::Status& status = host.inventory().status();
    if (!status.steamDetected || status.steamId64 == 0) {
        debug_log("Web front end: no Steam user detected; staying signed out.");
        return;
    }
    if (!remember_me_token_valid(status.steamId64)) {
        debug_log("Web front end: no remember-me token; the page will offer sign-in.");
        return;
    }
    SignInRequest request;
    request.automatic = true;
    const SignInOutcome outcome = sign_in(request);
    if (!outcome.signedIn) {
        debug_log("Web front end: auto sign-in declined: " + outcome.message);
    }
}

// -- SessionOps ---------------------------------------------------------
//
// The interactive sign-in the classic client draws as its auth screen,
// performed here because everything after the shared steps belongs to this
// host: delivering events, and telling the page.
//
// Ported from GraphicalClient::steam_sign_in. What is NOT here is the
// password: there is none. Both tabs authenticate through Steam, and Sign
// Up differs only in consuming an invitation code.
SessionOps::SignInOutcome WebViewHost::Impl::sign_in(const SignInRequest& request)
{
    const InventoryManager::Status& status = host.inventory().status();
    if (!status.steamDetected || status.steamId64 == 0) {
        return { false, "Steam is not running, or no user is signed in on this machine." };
    }

    // 4.1: auth/sign-in is a Thread::Background command and everything
    // below writes ClientState. The import tick and the push both stand
    // down while this is set rather than reading a half-applied sign-in,
    // and the individual ClientState writes hop to the window thread.
    //
    // Cleared on EVERY exit -- there are five of them below.
    backendAdopted = false;
    struct SignInScope {
        std::atomic<bool>& flag;
        explicit SignInScope(std::atomic<bool>& f) : flag(f) { flag.store(true); }
        ~SignInScope() { flag.store(false); }
    } signInScope{signingIn};
    (void)signInScope;  // it does its work in its destructor

    // Backend-connected communities validate invitation codes SERVER-side
    // (single-use, consumed at redemption). The local demo invite list is
    // only consulted when no community backend is configured at all.
    const bool backendInvites =
        !host.inventory().configured_service_url().empty() || host.inventory().host_mode();
    if (request.registerNew && backendInvites) {
        host.inventory().set_pending_invite_code(request.inviteCode);
    }

    ActionResult result;
    run_on_state_thread([&] {
        const ActionResult loginResult = request.registerNew
            ? host.state().register_steam(status.steamId64, status.personaName,
                                          backendInvites ? std::string() : request.inviteCode,
                                          backendInvites)
            : host.state().login_steam(status.steamId64, status.personaName);
        // Fresh install of an existing community member: the per-folder TSV
        // has no local profile, but the server knows this steam id. Recreate
        // the local shell and let the server decide -- unknown ids still hit
        // the invite gate below.
        result = (!loginResult.success && !request.registerNew && backendInvites)
            ? host.state().register_steam(status.steamId64, status.personaName, std::string(), true)
            : loginResult;
    });
    if (!result.success) {
        return { false, result.message };
    }

    // Persist or drop the 7-day auto-login token to match the checkbox. The
    // launcher's own sign-in at a start has no checkbox: it used to fall into
    // the "not ticked" side here and delete the token, so the 7 days lasted
    // for one start (20 Dec 2026). The 7 days count from the press.
    if (request.automatic) {
        // Left as it is. A refusal below still clears it.
    } else if (request.rememberMe) {
        save_remember_me_token(status.steamId64);
    } else {
        clear_remember_me_token();
    }
    return finish_sign_in(result.message);
}

void WebViewHost::Impl::sign_out()
{
    // The classic handler's teardown, minus every renderer field it also
    // clears: the page unmounts its own state when the client reports
    // signed out, so there is nothing here to reset by hand.
    coordinatorEvents.stop();
    stop_service_events();
    // Disarm before the logout: nothing may push for an account that is no
    // longer signed in, and the next sign-in must adopt before it pushes.
    backendAdopted = false;
    host.state().logout();
    clear_remember_me_token();
    host.clear_coordinator_session_id();
    host.state().clear_active_lobby();
    announce_client_status();
    bridge->emit("auth.changed");
}

// The half of sign-in that is the same however it started: adopt the
// authoritative inventory, create a session, start listening.
SessionOps::SignInOutcome WebViewHost::Impl::finish_sign_in(const std::string& successMessage)
{

    const PlayerProfile* player = host.state().current_player();
    if (player == nullptr) {
        debug_log("Web front end: sign-in reported success but no player is active.");
        return { false, "The launcher could not open a session for that account." };
    }

    // Adopt the authoritative inventory BEFORE anything is shown. Signing
    // in on the local TSV and displaying those numbers would be showing
    // stale data as if it were live -- and this is also where an invite
    // gate or a ban is enforced.
    const AdoptionResult adoption = adopt_backend_inventory(
        host, [](const std::string& line) { debug_log(line); },
        [this](const std::function<void()>& work) { run_on_state_thread(work); });
    if (adoption.rejection != BackendRejection::None) {
        // adopt_backend_inventory has already signed out and cleared the
        // token. Saying which refusal it was is the whole reason this
        // screen exists: "you need an invitation code" and "this account is
        // suspended" are not the same news.
        //
        // A ban is kept whole, reason and all, so the page can show the
        // ban screen rather than one line under the sign-in button.
        set_ban_notice(adoption.rejection == BackendRejection::Banned ? adoption.error
                                                                     : std::string());
        set_identity_locked(adoption.rejection == BackendRejection::IdentityMismatch);
        announce_client_status();
        bridge->emit("auth.changed");
        return { false, rejection_message(adoption) };
    }

    const SessionResult session = create_coordinator_session(
        host, *player, [](const std::string& line) { debug_log(line); });
    if (!session.ok) {
        // Signed in, but the coordinator would not open a session. The
        // player IS signed in -- reporting failure here would leave the
        // page showing a sign-in screen for an account that is logged in.
        announce_client_status();
        bridge->emit("auth.changed");
        return { true, successMessage + " Matchmaking is unavailable: " + session.message };
    }

    // Signed in, so whatever ban this launcher was last told about is over.
    set_ban_notice(std::string());
    set_identity_locked(false);

    start_coordinator_events();
    run_on_state_thread([this] { apply_game_sync_paths(); });

    // The push and the deferred GC bind both wait on this. Until the
    // authoritative inventory has been read, pushing the local TSV over it
    // would be a silent, irreversible overwrite (MIGRATION section 12.3),
    // and importing the game's file on top of that stale inventory and
    // pushing THAT has the same effect.
    backendAdopted = adoption.adopted;
    if (backendAdopted) {
        // One push now: it is what carries a launcher-side delete made in a
        // previous session up to the server (S4), and what migrates a local
        // inventory into an empty backend on first run. Free when nothing
        // changed -- the manager's fingerprint short-circuits it.
        queue_backend_push();
    }

    announce_client_status();
    bridge->emit("auth.changed");
    return { true, successMessage };
}

std::string WebViewHost::Impl::ban_notice() const
{
    std::lock_guard<std::mutex> lock(banNoticeMutex);
    return banNotice;
}

void WebViewHost::Impl::set_ban_notice(const std::string& notice)
{
    std::lock_guard<std::mutex> lock(banNoticeMutex);
    banNotice = notice;
}

bool WebViewHost::Impl::identity_locked() const
{
    std::lock_guard<std::mutex> lock(banNoticeMutex);
    return identityLocked;
}

void WebViewHost::Impl::set_identity_locked(bool locked)
{
    std::lock_guard<std::mutex> lock(banNoticeMutex);
    identityLocked = locked;
}

// Banned while the launcher is open. Runs on the social poll thread, when the
// host's player.banned event named this player or when the community server
// answered any request with "You are banned".
void WebViewHost::Impl::enforce_ban_if_refused()
{
    const unsigned long long steamId = host.inventory().status().steamId64;
    if (steamId == 0 || host.state().active_player_email() != "steam:" + std::to_string(steamId)) {
        return;  // nobody signed in to sign out
    }
    std::vector<InventoryItem> items;
    std::vector<DefaultEquip> equips;
    long long balanceCents = -1;
    if (host.inventory().load_player_inventory(items, equips, balanceCents)) {
        return;
    }
    const std::string error = host.inventory().last_load_error();
    const BackendRejection rejection = classify_backend_load_error(error);
    // 22 Dec 2026: this account's sign-in was reset, or somebody signed in to
    // it on another PC. The host already refuses everything from here; this
    // only stops the launcher from looking signed in. A game that is running
    // is left alone, so nobody loses a match over it.
    if (rejection == BackendRejection::IdentityMismatch) {
        debug_log("This account's sign-in ended on the host; signing out. " + error);
        set_identity_locked(true);
        run_on_state_thread([this] { sign_out(); });
        return;
    }
    if (rejection != BackendRejection::Banned) {
        return;
    }
    debug_log("Banned while signed in; closing the game and signing out. " + error);
    set_ban_notice(error);
    game.close_running(GameLaunchSettings::load(), 5000);
    run_on_state_thread([this] { sign_out(); });
}

// Turns a refusal into something a player can act on. The raw error is a
// server string; these are the three cases the shared classifier
// recognises, phrased the way the classic client phrases them.
std::string WebViewHost::Impl::rejection_message(const AdoptionResult& adoption)
{
    switch (adoption.rejection) {
    case BackendRejection::InviteRequired:
        return "This community is invite-only. Use Sign Up with an invitation code.";
    case BackendRejection::InviteInvalid: {
        // 22 Dec 2026: the detail is the host's reason ("That invitation code
        // has expired. ..."), not the code, so it is shown as it is. It used
        // to be wrapped as if it were the code. The sign-up screen turns the
        // known reasons into the player's language (SignIn.tsx).
        const std::string reason = rejected_invite_detail(adoption.error);
        return reason.empty() ? "That invitation code was not accepted." : reason;
    }
    case BackendRejection::Banned:
        return "This account is suspended on this community.";
    case BackendRejection::IdentityMismatch:
    {
        // The host's own words, after its mark.
        const std::size_t bar = adoption.error.find('|');
        return bar == std::string::npos
            ? std::string("This account is linked to a different launcher. Press Sign in through Steam.")
            : adoption.error.substr(bar + 1);
    }
    case BackendRejection::None:
        break;
    }
    return "The community backend refused this account.";
}

}  // namespace cs

#endif  // CS_HAVE_WEBVIEW2
