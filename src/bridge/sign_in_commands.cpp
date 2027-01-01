// ---------------------------------------------------------------------------
// Signing in and out: "auth/...".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

#include "csgo_project/invite_code_text.hpp"
#include "csgo_project/invite_link.hpp"
#include "csgo_project/legal_rules.hpp"
#include "csgo_project/webview_profile.hpp"
#include "csgo_project/host_web_service.hpp"
#include "csgo_project/steam_proof.hpp"

#include <windows.h>

namespace cs {
namespace bridge {

// Registers the commands for signing in.
void register_sign_in_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    SessionOps& session = context.session;
    const HostIdentity& identity = context.identity;

    // -- sign-in ------------------------------------------------------------
    //
    // The interactive half of authentication, which this front end did not
    // have: with no valid remember-me token the page simply showed a
    // signed-out client and the reason existed only in the debug log.
    //
    // Both tabs authenticate through STEAM. There is no password here and
    // there never was -- "Sign Up" differs from "Sign In" only in that it
    // consumes an invitation code where the community runs in closed mode.

    dispatcher.register_command("auth/state", Thread::Caller,
        [&host, &session](const json::Value&, Responder responder) {
            const InventoryManager::Status& status = host.inventory().status();
            json::Value result = json::Value::object();
            result.set("signedIn", host.state().current_player() != nullptr);
            // A ban, taken apart for the ban screen. The server sends one
            // sentence -- "You are banned from this community: <reason>
            // (permanent)" or "... (until 2026-10-11 18:00 UTC)" -- and the
            // page wants the reason and the end as separate things.
            {
                const std::string notice = session.ban_notice();
                std::string reason;
                std::string until;
                if (!notice.empty()) {
                    const std::size_t colon = notice.find(": ");
                    reason = colon == std::string::npos ? notice : notice.substr(colon + 2);
                    static const std::string kPermanent = " (permanent)";
                    static const std::string kUntil = " (until ";
                    if (reason.size() >= kPermanent.size() &&
                        reason.compare(reason.size() - kPermanent.size(), kPermanent.size(), kPermanent) == 0) {
                        reason.erase(reason.size() - kPermanent.size());
                    } else {
                        const std::size_t open = reason.rfind(kUntil);
                        if (open != std::string::npos && !reason.empty() && reason.back() == ')') {
                            until = reason.substr(open + kUntil.size(),
                                                  reason.size() - open - kUntil.size() - 1);
                            reason.erase(open);
                        }
                    }
                }
                result.set("banned", !notice.empty());
                result.set("banReason", reason);
                result.set("banUntil", until);
            }
            // 14 Nov 2026: locked out by an identity token from another launcher.
            result.set("identityLocked", session.identity_locked());
            result.set("steamProof", host.inventory().host_takes_steam_proof());
            result.set("steamDetected", status.steamDetected);
            result.set("steamId", std::to_string(status.steamId64));
            result.set("personaName", status.personaName);
            // Whether personaName is a username the player chose, rather than
            // their Steam persona standing in. Matchmaking is refused without
            // one (see kMatchmakingIntents); the Play page reads this to say
            // so before the press.
            //
            // 10 Oct 2026: while the launcher is not connected to the
            // community server it has not read the name yet, so it cannot say
            // the player has none. Reported as "set" until it knows; the
            // press itself still checks (username_refusal) and says it is
            // still connecting.
            result.set("usernameSet", status.displayNameChosen || !host.inventory().ready());
            // Whether an invitation code is required, and who validates it. A
            // backend-connected community checks codes SERVER-side, single-use
            // and consumed at redemption; the local list is only consulted when
            // no community backend is configured at all.
            const bool backendInvites =
                !host.inventory().configured_service_url().empty() || host.inventory().host_mode();
            result.set("inviteRequired", host.state().invite_only_mode_enabled() || backendInvites);
            result.set("backendInvites", backendInvites);
            // What the launcher would say about Steam right now, which is the
            // difference between "press the button" and "start Steam first".
            result.set("message", status.message);
            responder.ok(std::move(result));
        });

    // Thread::Background: this signs in on ClientState, pulls the
    // authoritative inventory over the network and creates a coordinator
    // session. None of that belongs on the thread drawing the window.
    dispatcher.register_command("auth/sign-in", Thread::Background,
        [&session](const json::Value& params, Responder responder) {
            SessionOps::SignInRequest request;
            request.registerNew = params["register"].as_bool(false);
            request.inviteCode = trim_copy(params["inviteCode"].as_string());
            request.rememberMe = params["rememberMe"].as_bool(false);

            const SessionOps::SignInOutcome outcome = session.sign_in(request);
            if (!outcome.signedIn) {
                // An invite gate or a ban arrives here as a refusal with a
                // reason, which is the entire point of porting this screen.
                responder.fail(outcome.message.empty() ? "Sign-in failed." : outcome.message);
                return;
            }
            json::Value result = json::Value::object();
            result.set("message", outcome.message);
            responder.ok(std::move(result));
        });

    // 14 Nov 2026: "Open a ticket" on the identity lock screen. Leaves a
    // request on the community host for a moderator to reset this account's
    // identity token; the Discord bot opens the ticket (identity_tickets.hpp).
    // Works while signed out, which is the only time it is shown.
    dispatcher.register_command("auth/identity-ticket", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            InventoryManager::IdentityTicketRequest request;
            request.note = trim_copy(params["note"].as_string()).substr(0, 300);
            request.installId = LauncherActivity::get().install_id();
#if defined(CS_VERSION)
            request.launcherVersion = CS_VERSION;
#endif
            if (const char* pc = std::getenv("COMPUTERNAME")) {
                request.pcName = std::string(pc).substr(0, 60);
            }
            std::string ticket;
            std::string state;
            bool discordLinked = false;
            std::string code;
            std::string error;
            json::Value result = json::Value::object();
            if (!host.inventory().send_identity_ticket(request, ticket, state, discordLinked, code, error)) {
                // The host says the lock is gone (a moderator was quicker
                // than the button): the page offers Try again.
                static const std::string kFine = "identity_fine|";
                if (error.rfind(kFine, 0) == 0) {
                    result.set("state", "fine");
                    result.set("ticket", "");
                    result.set("discordLinked", false);
                    responder.ok(std::move(result));
                    return;
                }
                const std::size_t bar = error.find('|');
                responder.fail(bar == std::string::npos ? error : error.substr(bar + 1));
                return;
            }
            result.set("ticket", ticket);
            result.set("state", state);
            result.set("discordLinked", discordLinked);
            // Admins only, for the file on the VPS; empty for a player.
            result.set("matchCode", code);
            responder.ok(std::move(result));
        });

    // 22 Dec 2026: "Sign in through Steam" on the same screen (steam_proof.hpp).
    // start opens the browser, status is asked once a second, and when it says
    // ready the page signs in again as usual: that request carries the proof.
    WindowOps& window = context.window;
    dispatcher.register_command("auth/steam-proof", Thread::Background,
        [&host, &window](const json::Value& params, Responder responder) {
            const std::string what = params["what"].as_string();
            SteamProofJob& job = SteamProofJob::instance();
            if (what == "start") {
                // Only ever this launcher's own host (23 Dec 2026): a launcher set to a
                // test host never sends the browser to the live one. A live address
                // written with http:// still goes to the same live host over https.
                const std::string origin = steam_proof_origin(host.inventory().configured_service_url());
                if (origin.empty()) {
                    responder.fail("This launcher's community server address is not a safe one, so Sign in through "
                                   "Steam cannot be used with it. Ask staff for the right address.");
                    return;
                }
                std::string url;
                std::string error;
                if (!job.start(host.inventory().status().steamId64, origin, url, error)) {
                    responder.fail(error);
                    return;
                }
                if (!window.open_external(url)) {
                    job.cancel();
                    responder.fail("Windows could not open your browser.");
                    return;
                }
            } else if (what == "cancel") {
                job.cancel();
            } else if (what == "send") {
                // For an admin who is signed in already: the lock screen signs
                // in again instead. Goes within ten seconds.
                host.inventory().request_full_load();
            } else if (what != "status") {
                responder.fail("Unknown request.");
                return;
            }
            const SteamProofJob::Status status = job.status();
            json::Value result = json::Value::object();
            result.set("state", status.state);
            result.set("error", status.error);
            responder.ok(std::move(result));
        });

    // -- getting an invitation code (22 Dec 2026) ---------------------------
    //
    // 226 of 544 new installs since 25 Nov signed in with Steam and never got
    // past the code box, which never said where a code comes from. The page
    // now says it, shows where the player's request is up to, pastes a copied
    // code by itself and counts each step (with the install id only, no names).

    // Where this Steam account's request is up to (player, code, checking,
    // staff, fix, denied, none). Fails quietly when the host cannot say: the
    // page then shows only the plain steps.
    dispatcher.register_command("auth/invite-state", Thread::Background,
        [&host](const json::Value&, Responder responder) {
            std::string state;
            long long retryAt = 0;
            std::string webVerifyUrl;
            std::string error;
            if (!host.inventory().invite_state(state, retryAt, webVerifyUrl, error)) {
                responder.fail(error);
                return;
            }
            json::Value result = json::Value::object();
            result.set("state", state);
            result.set("retryAt", retryAt);
            // The website's way to verify without Discord, once the host has it.
            result.set("webVerifyUrl", webVerifyUrl);
            // 29 Dec 2026: the host has join in the launcher on. Missing = off.
            result.set("join", host.inventory().join_offered());
            // The whole answer (staff, fix, denied) only after a Steam sign-in.
            result.set("proven", host.inventory().last_invite_state_proven());
            responder.ok(std::move(result));
        });

    // A code on the clipboard, if there is exactly one (invite_code_text.hpp).
    // The rest of the clipboard never reaches the page: only the code, or "".
    // auto: the launcher looking by itself (not the Paste code button): only a
    // code with its dashes is taken, so a copied password never shows up.
    dispatcher.register_command("auth/clipboard-code", Thread::Caller,
        [](const json::Value& params, Responder responder) {
            const bool byItself = params["auto"].is_bool() && params["auto"].as_bool();
            std::string text;
            if (IsClipboardFormatAvailable(CF_UNICODETEXT) && OpenClipboard(nullptr)) {
                if (HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
                    if (const auto* wide = static_cast<const wchar_t*>(GlobalLock(data))) {
                        const std::size_t size = GlobalSize(data) / sizeof(wchar_t);
                        std::size_t length = 0;
                        while (length < size && length <= 4000 && wide[length] != L'\0') {
                            ++length;
                        }
                        if (length > 0 && length <= 4000) {
                            const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide, static_cast<int>(length), nullptr,
                                                                  0, nullptr, nullptr);
                            if (bytes > 0) {
                                text.resize(static_cast<std::size_t>(bytes));
                                WideCharToMultiByte(CP_UTF8, 0, wide, static_cast<int>(length), text.data(), bytes,
                                                    nullptr, nullptr);
                            }
                        }
                        GlobalUnlock(data);
                    }
                }
                CloseClipboard();
            }
            json::Value result = json::Value::object();
            result.set("code", invite_code_text::find_invite_code(text, byItself));
            responder.ok(std::move(result));
        });

    // A code from the website's csgoproject://invite/ link (main.cpp left
    // it in pending_invite.txt). Taken once: the file is removed as it is
    // read. A signed-in launcher drops it and returns nothing. Only a code in
    // our exact shape, under half an hour old, comes back (invite_link.hpp).
    dispatcher.register_command("auth/pending-invite", Thread::Caller,
        [&host](const json::Value&, Responder responder) {
            const std::filesystem::path file =
                local_app_data_directory() / "CSGO Project" / "pending_invite.txt";
            std::string line;
            {
                std::ifstream in(file);
                if (in.is_open()) {
                    std::getline(in, line);
                }
            }
            json::Value result = json::Value::object();
            if (line.empty()) {
                result.set("code", std::string());
                responder.ok(std::move(result));
                return;
            }
            std::error_code removeError;
            std::filesystem::remove(file, removeError);
            const bool signedIn = host.state().current_player() != nullptr;
            const std::string code =
                signedIn ? std::string()
                         : invite_link::code_from_pending(line, static_cast<long long>(std::time(nullptr)));
            result.set("code", code);
            responder.ok(std::move(result));
        });

    // One sign-up step, for the numbers: the host keeps the first time each
    // install reached each step (stats_install_step), and nothing else. The
    // same list is in stats_service_sessions.cpp; a step not on both is
    // dropped. Once per run per step, like stats/screen.
    dispatcher.register_command("auth/signup-step", Thread::Caller,
        [&host](const json::Value& params, Responder responder) {
            responder.ok();
            const std::string step = params["step"].as_string();
            static const char* const kSteps[] = {
                "signup_shown",     "get_code_pressed",  "web_verify_pressed", "code_from_link", "code_state_code",
                "code_state_check", "code_state_staff",  "code_state_fix",     "code_state_denied",
                "code_pasted",      "code_tried",        "code_wrong",         "code_used",
                "code_expired",     "code_other_account", "code_too_many",     "signed_up",
                // 22 Dec 2026: the screen after a new player's first 5 matches.
                "fm_shown_1", "fm_shown_2", "fm_shown_3", "fm_shown_4", "fm_shown_5", "fm_play_again", "fm_back_to_party",
                "fm_bots", "fm_friend", "fm_full_stats", "fm_support", "fm_close", "fm_search_refused",
                // 27 Dec 2026: join in the launcher, no code.
                "join_shown", "join_pressed", "join_in", "join_fix", "join_review", "join_denied", "join_down"};
            if (std::none_of(std::begin(kSteps), std::end(kSteps), [&step](const char* known) { return step == known; })) {
                return;
            }
            LauncherActivity& activity = LauncherActivity::get();
            const std::string installId = activity.install_id();
            if (installId.empty() || !activity.first_time(step)) {
                return;
            }
            const std::string& serviceUrl = host.inventory().configured_service_url();
            std::string base = serviceUrl.empty() ? host.settings().coordinatorUrl : serviceUrl;
            while (!base.empty() && base.back() == '/') {
                base.pop_back();
            }
            if (base.empty()) {
                return;
            }
            const std::string body = "{\"installId\":\"" + installId + "\",\"step\":\"" + step + "\"}";
            std::thread([base, body]() {
                try {
                    http_post_url(base + "/v1/stats/step", body, 5000);
                } catch (...) {
                }
            }).detach();
        });

    // -- accepting the terms (22 Dec 2026, legal_rules.hpp) ---------------------
    //
    // After sign-in the page asks whether this player must accept the terms
    // (first start of the new launcher, or a page changed). When the host
    // cannot say, the page lets them carry on and asks again next start.
    dispatcher.register_command("auth/legal-state", Thread::Background,
        [&host](const json::Value&, Responder responder) {
            InventoryManager::LegalState state;
            std::string error;
            if (!host.inventory().legal_state(state, error)) {
                responder.fail(error);
                return;
            }
            json::Value result = json::Value::object();
            result.set("needed", state.needed);
            result.set("changed", state.changed);
            result.set("terms", state.terms);
            result.set("eula", state.eula);
            result.set("privacy", state.privacy);
            result.set("minAge", state.minAge);
            result.set("changeNote", state.changeNote);
            result.set("fps", state.fps);
            result.set("fpsOnly", state.fpsOnly);
            result.set("fpsOn", state.fpsOn);
            result.set("fpsCollect", state.fpsCollect);
            // The account the screen is for: sent back with the accept, so the
            // ticks never land on another account (review round 2).
            result.set("steamId", std::to_string(state.steamId64));
            responder.ok(std::move(result));
        });

    // Records the ticks. The page only sends it with every box ticked; the
    // versions it sends are the ones it showed (the host refuses a stale one).
    dispatcher.register_command("auth/legal-accept", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            InventoryManager::LegalState shown;
            shown.terms = trim_copy(params["terms"].as_string()).substr(0, 16);
            shown.eula = trim_copy(params["eula"].as_string()).substr(0, 16);
            shown.privacy = trim_copy(params["privacy"].as_string()).substr(0, 16);
            shown.minAge = static_cast<int>(params["minAge"].as_integer(0));
            shown.steamId64 = std::strtoull(params["steamId"].as_string().c_str(), nullptr, 10);
            // The FPS-only question (collecting started after they accepted)
            // has no boxes; the full screen needs every box ticked.
            const bool fpsOnly = params["fpsOnly"].is_bool() && params["fpsOnly"].as_bool();
            const bool all = params["acceptTerms"].is_bool() && params["acceptTerms"].as_bool() &&
                             params["readPrivacy"].is_bool() && params["readPrivacy"].as_bool() &&
                             params["oldEnough"].is_bool() && params["oldEnough"].as_bool();
            if (!fpsOnly && !all) {
                responder.fail("legal_ticks");
                return;
            }
            const std::string fpsText = params["fps"].as_string();
            const int fps = fpsText == "on"    ? legal::kFpsOn
                            : fpsText == "off" ? legal::kFpsOff
                                               : legal::kFpsNotAsked;
            std::string error;
            if (!host.inventory().legal_accept(shown, fps, error)) {
                // Only the code goes to the page, which words it in the
                // player's language: legal_changed, legal_account, legal_busy,
                // legal_settings. Anything else is legal_busy.
                const std::size_t bar = error.find('|');
                const std::string code = bar == std::string::npos ? std::string() : error.substr(0, bar);
                const bool known = code == "legal_changed" || code == "legal_account" || code == "legal_settings";
                responder.fail(known ? code : std::string("legal_busy"));
                return;
            }
            responder.ok();
        });

    // The Settings switch for FPS sharing (23 Dec 2026). Saved on the host with
    // the player's acceptance; the next game start follows it.
    dispatcher.register_command("auth/fps-set", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            if (!params["on"].is_bool()) {
                responder.fail("legal_busy");
                return;
            }
            std::string error;
            if (!host.inventory().legal_fps_set(params["on"].as_bool(), error)) {
                const std::size_t bar = error.find('|');
                responder.fail(bar == std::string::npos ? std::string("legal_busy") : error.substr(0, bar));
                return;
            }
            responder.ok();
        });

    // -- the website's Messages page (23 Dec 2026) ------------------------------
    //
    // Only the unread count, which the bot gives the host. The page opens the
    // website itself; no message text passes through the launcher.
    // Never while a game is running (review of 23 Dec 2026): the page shows
    // nothing new then anyway, and a game deserves the quiet.
    dispatcher.register_command("messages/unread", Thread::Background,
        [&host, &game = context.game](const json::Value&, Responder responder) {
            if (game.process_id() != 0) {
                responder.fail("game_running");
                return;
            }
            int unread = 0;
            bool open = false;
            std::string error;
            if (!host.inventory().messages_unread(unread, open, error)) {
                // An older host without the page is a clear "off"; any other
                // failure is asked again later.
                if (error.find("Unknown action") == std::string::npos) {
                    responder.fail(error);
                    return;
                }
                open = false;
                unread = 0;
            }
            json::Value result = json::Value::object();
            result.set("open", open);
            result.set("unread", unread);
            responder.ok(std::move(result));
        });

    dispatcher.register_command("auth/sign-out", Thread::Caller,
        [&session](const json::Value&, Responder responder) {
            session.sign_out();
            responder.ok();
        });
}

}  // namespace bridge
}  // namespace cs
