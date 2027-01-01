// ---------------------------------------------------------------------------
// The friends, party invite and news check.
//
// Split out of web_view_host.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#if defined(CS_HAVE_WEBVIEW2)

#include "web_view_host_impl.hpp"

namespace cs {

// Ten-second roster poll. Emits `social.changed` only when the fingerprint
// below moves, so an idle friends list costs the page nothing.
void WebViewHost::Impl::start_social_poll()
{
    if (socialThread.joinable()) {
        return;
    }
    socialThread = spawn_guarded_thread("social-poll", [this]() {
        std::string fingerprint;
        bool seeded = false;
        std::string tradeFingerprint;
        bool tradeSeeded = false;
        int reconnectPasses = 0;

        while (!socialStop.load()) {
            // B1: a nudge says one specific thing — THIS player's inventory
            // moved. Answer that and nothing else: a grant must not wait
            // behind a roster refresh and an offers query it has nothing to
            // do with, and neither of those has anything new to report on a
            // pass that was woken early. The ten-second pass still does the
            // lot, so nothing is skipped for longer than one cycle.
            //
            // Consumed before the work, so a nudge that lands during this
            // pass re-arms the flag and the wait returns immediately.
            const bool nudged = socialNudged.exchange(false);

            if (!nudged && host.inventory().ready() && host.inventory().status().steamId64 != 0) {
                std::vector<FriendLinkRow> links;
                std::string error;
                if (host.inventory().list_friends(links, error)) {
                    // Identity, relationship state and PRESENCE. Presence is
                    // in here deliberately: a friend going offline is a
                    // change the page must see, and the derived case ages
                    // out on its own, so recomputing it every cycle is what
                    // makes "last seen 46 seconds ago" turn into Offline.
                    std::string next;
                    for (const FriendLinkRow& link : links) {
                        const FriendPresence presence = link.presence >= 0
                            ? presence_from_wire(link.presence)
                            : presence_from_last_seen(link.lastSeenAt);
                        next += std::to_string(link.steamId);
                        next += ':';
                        next += std::to_string(link.state);
                        next += ':';
                        next += presence_label(presence);
                        next += ';';
                    }
                    if (next != fingerprint) {
                        // 22 Oct 2026: which rows moved, in the log. One
                        // evening's log had 699 roster changes in three
                        // hours -- a friends re-read every 15 seconds --
                        // and nothing said whose presence kept flipping.
                        if (seeded) {
                            std::string moved;
                            int movedCount = 0;
                            std::size_t start = 0;
                            while (start < next.size()) {
                                const std::size_t end = next.find(';', start);
                                const std::string row = next.substr(start, end - start + 1);
                                if (fingerprint.find(row) == std::string::npos) {
                                    if (++movedCount <= 3) {
                                        moved += (moved.empty() ? "" : ", ") + row.substr(0, row.size() - 1);
                                    }
                                }
                                if (end == std::string::npos) {
                                    break;
                                }
                                start = end + 1;
                            }
                            debug_log("social poll: roster changed (" + std::to_string(movedCount) +
                                      " row(s) new or moved" + (moved.empty() ? "" : ": " + moved) + ")");
                        }
                        fingerprint = std::move(next);
                        // The first successful poll only seeds. The page
                        // read the roster itself when it mounted, and
                        // nudging it to read the same thing again would be
                        // work with no answer attached.
                        if (seeded && bridge) {
                            bridge->emit("social.changed");
                        }
                        seeded = true;
                    } else {
                        seeded = true;
                    }
                }
            }

            // Not connected to the community server, but signed in and
            // pointed at one (10 Oct 2026). The only connect attempt used
            // to be the one at start-up: if that single ping failed -- the
            // host busy for a moment, the PC's network still waking up --
            // the launcher stayed cut off for the whole session. It never
            // read the player's inventory or their chosen name, so Play
            // told a player who HAD a username to go and set one. Now it
            // tries again every thirty seconds until it gets through; the
            // version poll just below then reads the inventory and the
            // name the same way it always has.
            if (!host.inventory().ready() && host.inventory().status().steamDetected &&
                !host.inventory().configured_service_url().empty() &&
                !host.state().active_player_email().empty()) {
                if (++reconnectPasses >= 3) {
                    reconnectPasses = 0;
                    host.inventory().connect_backend();
                    if (host.inventory().ready()) {
                        log_info("backend", "Reconnected to the community server after a failed start.");
                        announce_client_status();
                    }
                }
            } else {
                reconnectPasses = 0;
            }

            // The backend inventory version, on the same tick and for the
            // same reason: a trade the OTHER side accepted changes this
            // player's items with nothing local to notice it. The classic
            // client polls this every 10s; so does this one.
            poll_backend_inventory();

            // A load just read the player's chosen name for the first time
            // this session (or a different one). The local profile takes
            // it -- that is the name the game is started with -- and the
            // page is told, so the Play page's "Set a username" notice
            // goes away without the player having to leave and come back.
            if (host.inventory().take_name_state_changed()) {
                const std::string shown = host.inventory().identity_snapshot().personaName;
                if (!shown.empty()) {
                    run_on_state_thread([this, shown] { host.state().set_current_username(shown); });
                }
                if (bridge) {
                    bridge->emit("auth.changed");
                    bridge->emit("client.status-changed");
                }
            }

            // Banned while signed in: either the host said so just now, or
            // the request above (or any other since the last pass) came
            // back "You are banned". Both are read every pass so neither
            // flag is left set behind the other.
            {
                const bool told = banCheckRequested.exchange(false);
                const bool refused = host.inventory().take_ban_refusal();
                if (told || refused) {
                    enforce_ban_if_refused();
                }
            }

            // Offers, on the same tick. Somebody SENDING you an offer
            // changes no inventory and no friendship, so neither of the
            // two checks above sees it -- and the backend broadcasts
            // nothing when a trade is created, only when one is accepted.
            // Until it does, this is the only way an incoming offer can
            // appear without the player going to look for it.
            if (!nudged) {
                poll_trade_offers(tradeFingerprint, tradeSeeded);
            }

            std::unique_lock<std::mutex> lock(socialWakeMutex);
            socialWake.wait_for(lock, std::chrono::seconds(10),
                                [this]() {
                                    return socialStop.load() || socialNudged.load();
                                });
        }
    });
}

}  // namespace cs

#endif  // CS_HAVE_WEBVIEW2
