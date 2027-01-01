#pragma once

// Three things are kept here, all of them plain and none of them personal:
//   * the screen on show (the interface says so with stats/screen whenever it
//     changes: "home", "play", "sign-in", "discord-link" and so on);
//   * the install id, the random 32-letter id the installer keeps in
//     %APPDATA%\CsgoProject\install_id.txt, so the host can follow one
//     install from "finished installing" to "finished placements" without
//     knowing who it is until the player signs in;
//   * which install steps this run has already reported, so each is sent once.
//
// Whether the player is at the keyboard, and whether the launcher window is in
// front, are asked of Windows at the moment a request goes out (see
// web_view_host_matchmaking_poll.cpp, matchmaking_config), so nothing here needs Windows.
//
// Added later the same day (27 Sep 2026): the best ping to our game servers
// (measured every 10 minutes, sent with the matchmaking requests), and
// post_event(), which sends one small report to the host's numbers routes
// (/v1/stats/<route>) on a thread of its own: game exits, launch failures and
// the PC basics.

#include "csgo_project/http_client.hpp"

#include <cctype>
#include <mutex>
#include <set>
#include <string>
#include <thread>

namespace cs {

class LauncherActivity {
public:
    static LauncherActivity& get()
    {
        static LauncherActivity instance;
        return instance;
    }

    // Lowercase letters, digits and dashes, at most 32. Anything else is
    // dropped, so nothing odd can reach the host through a screen name.
    static std::string clean_name(const std::string& text)
    {
        std::string out;
        for (const char c : text) {
            if (out.size() >= 32) {
                break;
            }
            const unsigned char u = static_cast<unsigned char>(c);
            if (std::isalnum(u)) {
                out.push_back(static_cast<char>(std::tolower(u)));
            } else if (c == '-' || c == '_') {
                out.push_back('-');
            }
        }
        return out;
    }

    // True for exactly 32 characters of 0-9 and a-f.
    static bool valid_install_id(const std::string& id)
    {
        if (id.size() != 32) {
            return false;
        }
        for (const char c : id) {
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
                return false;
            }
        }
        return true;
    }

    void set_screen(const std::string& screen)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        screen_ = clean_name(screen);
    }

    std::string screen() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return screen_;
    }

    void set_install_id(const std::string& id)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        installId_ = valid_install_id(id) ? id : std::string();
    }

    std::string install_id() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return installId_;
    }

    // Best round trip to our game servers in milliseconds and the share of
    // answers that never came back, from the last measurement. -1 = never
    // measured (no servers known yet, or none answered).
    void set_ping(int bestMs, int lossPercent)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pingMs_ = bestMs;
        lossPercent_ = lossPercent;
    }

    int ping_ms() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return pingMs_;
    }

    int loss_percent() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return lossPercent_;
    }

    // The host's address (http://ip:port), set once the launcher knows it.
    void set_host_base(std::string base)
    {
        while (!base.empty() && base.back() == '/') {
            base.pop_back();
        }
        std::lock_guard<std::mutex> lock(mutex_);
        hostBase_ = base;
    }

    std::string host_base() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return hostBase_;
    }

    // Sends one JSON report to /v1/stats/<route> on a thread of its own, so it
    // never holds anything up. Quietly does nothing without a host address.
    void post_event(const std::string& route, const std::string& jsonBody) const
    {
        const std::string base = host_base();
        if (base.empty()) {
            return;
        }
        std::thread([url = base + "/v1/stats/" + route, jsonBody]() {
            try {
                http_post_url(url, jsonBody, 5000);
            } catch (...) {
            }
        }).detach();
    }

    // A value as a JSON string: quotes and backslashes escaped, anything below
    // a space dropped. For the few free-text fields the reports carry.
    static std::string json_string(const std::string& text)
    {
        std::string out = "\"";
        for (const char c : text) {
            if (c == '"' || c == '\\') {
                out.push_back('\\');
                out.push_back(c);
            } else if (static_cast<unsigned char>(c) >= 0x20) {
                out.push_back(c);
            }
        }
        return out + "\"";
    }

    // True the first time a step is named in this run of the launcher.
    bool first_time(const std::string& step)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return steps_.insert(step).second;
    }

    // The install step a screen stands for, or empty for none. The host keeps
    // the first time each install reached each step.
    static std::string step_for_screen(const std::string& screen)
    {
        if (screen.empty() || screen == "loading" || screen == "discord-check") {
            return std::string();
        }
        if (screen == "update-check") {
            return "update_check";
        }
        if (screen == "sign-in") {
            return "sign_in_shown";
        }
        if (screen == "discord-link") {
            return "discord_link_shown";
        }
        // 22 Dec 2026: the accept-the-terms screen is not inside the launcher
        // yet, so it must not count as the main screen.
        if (screen == "accept-terms") {
            return "accept_terms_shown";
        }
        // Any other screen is inside the launcher proper: signed in, and past
        // the Discord check.
        return "main_screen";
    }

private:
    LauncherActivity() = default;

    mutable std::mutex mutex_;
    std::string screen_;
    std::string installId_;
    std::set<std::string> steps_;
    int pingMs_ = -1;
    int lossPercent_ = -1;
    std::string hostBase_;
};

}  // namespace cs
