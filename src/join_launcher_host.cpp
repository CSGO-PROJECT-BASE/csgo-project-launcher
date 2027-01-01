// ---------------------------------------------------------------------------
// Join in the launcher, no code (27 Dec 2026): the host asks the Discord bot.
// See join_launcher_host.hpp, join_launcher_rules.hpp and the one format page.
//
// Every request first passes InventoryManager::verify_join_sender (service
// token, this PC's Steam sign-in, ban gate, no account yet, setting on). The
// form's answers go to the Discord bot and are not kept on the host. Since
// 29 Dec 2026 the Discord bot fetches them itself (join_bot_line.hpp).
//
// 30 Dec 2026: many people at once wait in line, nobody is refused for it
// (join_waiting_room.hpp). Two answers are new for the launcher:
//   again=<seconds>   ask again then, with "wait" and with a state "checking"
//   ontheway=1        with "checking": the form is here, the Discord bot hasn't
//                     taken it yet, so the launcher should stay open
//   result=wait       nothing is known yet: send the same request again. A
//                     launcher from before this says "can't check right now"
//                     and does that by itself after a minute.
//   result=closed     signing up is switched off for now. A launcher from
//                     before this says "can't check right now".
// ---------------------------------------------------------------------------

#include "csgo_project/join_launcher_host.hpp"

#include "csgo_project/app_host.hpp"
#include "csgo_project/inventory_manager.hpp"
#include "csgo_project/join_bot_line.hpp"
#include "csgo_project/join_launcher_rules.hpp"
#include "csgo_project/join_waiting_room.hpp"
#include "csgo_project/launcher_activity.hpp"
#include "csgo_project/local_coordinator.hpp"
#include "csgo_project/host_web_service.hpp"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace cs {
namespace join_launcher_host {

namespace {

std::vector<std::string> lines_of(const std::string& body)
{
    std::vector<std::string> out;
    std::istringstream in(body);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        out.push_back(line);
    }
    return out;
}

std::string value_of(const std::vector<std::string>& lines, const std::string& key)
{
    const std::string prefix = key + "=";
    for (const std::string& line : lines) {
        if (line.rfind(prefix, 0) == 0) {
            const std::string value = line.substr(prefix.size());
            return value == "<empty>" ? std::string() : value;
        }
    }
    return std::string();
}

constexpr long long kYesFreshMs = 10000;
constexpr long long kLastKnownSeconds = 600;
constexpr int kOnTheWaySeconds = 15;

std::string one_line(std::string text)
{
    for (char& c : text) {
        if (c == '\n' || c == '\r' || c == '\t') {
            c = ' ';
        }
    }
    return text;
}

std::string result_line(const std::string& result)
{
    return "ok=1\nresult=" + result + "\n";
}

// The last answer is used again for this long: 3 seconds, and longer only
// while they are being checked and many people sign up.
long long reuse_seconds(const join_launcher::State& state, int again)
{
    return state.status == "checking" ? (std::max)(join_launcher::kStateReuseSeconds, static_cast<long long>(again / 2))
                                      : join_launcher::kStateReuseSeconds;
}

std::string state_lines(const join_launcher::State& state, int again, bool onTheWay = false)
{
    return "ok=1\nresult=state\nstate=" + one_line(join_launcher::state_for_launcher(state)) + "\nagain=" +
           std::to_string(again) + (onTheWay ? "\nontheway=1\n" : "\n");
}

std::string wait_lines(int again)
{
    return result_line("wait") + "again=" + std::to_string(again) + "\n";
}

struct Known {
    join_launcher::State state;
    long long at = 0;
};

std::mutex g_mutex;
std::unordered_map<unsigned long long, Known> g_states;  // per Steam id, the Discord bot's last answer

join_waiting_room::Crowd g_crowd;
join_waiting_room::Passes g_passes;
join_waiting_room::Door g_door;

// The last answer for this Steam account if it is fresh enough.
bool reuse(unsigned long long steamId, long long now, int again, join_launcher::State& out)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    const auto found = g_states.find(steamId);
    if (found == g_states.end() || now < found->second.at ||
        now - found->second.at >= reuse_seconds(found->second.state, again)) {
        return false;
    }
    out = found->second.state;
    return true;
}

void keep(unsigned long long steamId, const join_launcher::State& state, long long now)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_states.size() > 20000) {
        g_states.clear();
    }
    g_states[steamId] = Known{state, now};
}

std::string last_known(unsigned long long steamId, long long now)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    const auto found = g_states.find(steamId);
    return found != g_states.end() && now - found->second.at < kLastKnownSeconds ? found->second.state.status : std::string();
}

std::unordered_map<std::string, long long> g_tries;  // key -> when

// Not too many tries from one launcher or one account.
bool apply_allowed(const std::string& install, unsigned long long steamId, long long now)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_tries.size() > 20000) {
        g_tries.clear();
    }
    std::vector<std::string> keys = {"s:" + std::to_string(steamId)};
    if (!install.empty()) {
        keys.push_back("i:" + install);
    }
    for (const std::string& key : keys) {
        const auto found = g_tries.find(key);
        if (found != g_tries.end() && now >= found->second && now - found->second < join_launcher::kApplyEverySeconds) {
            return false;
        }
    }
    for (const std::string& key : keys) {
        g_tries[key] = now;
    }
    return true;
}

// The question has its place, but there is no answer yet.
std::string not_yet(unsigned long long steamId, const join_bot_line::Reply& response, long long now, int again)
{
    join_launcher::State state;
    if (response.what == "state") {
        // Where they were a moment ago still stands while the answer is on its way.
        std::lock_guard<std::mutex> lock(g_mutex);
        const auto found = g_states.find(steamId);
        if (found != g_states.end() && now >= found->second.at && now - found->second.at < kLastKnownSeconds &&
            (found->second.state.status == "checking" || found->second.state.status == "review")) {
            return state_lines(found->second.state, again);
        }
        return wait_lines(again);
    }
    if (response.what != "apply") {
        return wait_lines(again);
    }
    state.ok = true;
    state.status = "checking";
    // Soon again: the launcher has to stay open until the check has the form.
    return state_lines(state, (std::min)(again, kOnTheWaySeconds), true);
}

// Reads the Discord bot's answer. Returns the lines for the launcher.
std::string from_bot(AppHost& host, unsigned long long steamId, const join_bot_line::Reply& response, long long now,
                     int again)
{
    if (response.closed) {
        return result_line("closed");
    }
    if (response.waiting) {
        return not_yet(steamId, response, now, again);
    }
    if (response.answered && response.status == 400) {
        std::string parseError;
        const json::Value v = json::parse(response.body, parseError);
        const std::string error = v["error"].as_string();
        return result_line(error == "too_young" ? "too_young" : "missing_answers");
    }
    if (response.answered && response.status == 409) {
        return result_line("no_question");
    }
    if (response.answered && response.status == 503) {
        std::string parseError;
        return result_line(json::parse(response.body, parseError)["error"].as_string() == "switched_off" ? "closed" : "down");
    }
    join_launcher::State state;
    if (!response.answered || response.status != 200 || !join_launcher::parse_state(response.body, state)) {
        return result_line("down");
    }
    // The safety net: the yes may have been lost on the way.
    bool banned = false;
    const bool counts = state.status != "approved" ||
                        host.inventory().join_mark_from_state(steamId, state.application, state.via, state.approvedAt, banned);
    if (banned) {
        g_passes.take_back(steamId);  // banned while they waited: no more reading either
        return result_line("banned");
    }
    if (!counts) {
        // It no longer counts: the form again, with a new check.
        state = join_launcher::State();
        state.ok = true;
        state.status = "not_applied";
    }
    keep(steamId, state, now);
    return state_lines(state, again);
}

// How far is it. A yes that lay here for a while is asked for once more, so
// one that staff took back in the meantime is never passed on.
std::string ask_state(AppHost& host, unsigned long long steamId, long long now, int again)
{
    const std::string steamText = std::to_string(steamId);
    join_bot_line::Reply response = join_bot_line::Line::instance().ask(HostWebService::random_hex(16), steamText,
                                                                        "state", "{}");
    if (response.answered && response.ageMs > kYesFreshMs) {
        join_launcher::State state;
        if (join_launcher::parse_state(response.body, state) && state.status == "approved") {
            response = join_bot_line::Line::instance().ask(HostWebService::random_hex(16), steamText, "state", "{}");
            again = join_waiting_room::Crowd::kSoonest;
        }
    }
    return from_bot(host, steamId, response, now, again);
}

}  // namespace

bool handles(const std::string& action)
{
    return action == "join_apply" || action == "join_state" || action == "join_answer";
}

// Every request about signing up comes in here.
std::string handle_service_request(AppHost& host, const std::string& action, const std::string& body)
{
    const long long now = static_cast<long long>(std::time(nullptr));
    const std::vector<std::string> lines = lines_of(body);

    // Asking again while they wait: this launcher went through every check
    // below, and only its own state is read (join_waiting_room.hpp).
    const std::string claimed = value_of(lines, "steam");
    const std::string passKey = HostWebService::sha256_hex("cs-join-pass:" + value_of(lines, "token") + "\n" + claimed + "\n" +
                                                          value_of(lines, "claimcode") + "\n" + value_of(lines, "claimverifier"));
    if (action == "join_state" && join_launcher::valid_steam_text(claimed)) {
        const unsigned long long known = std::strtoull(claimed.c_str(), nullptr, 10);
        if (g_passes.good(known, passKey, now)) {
            g_crowd.seen(known, now);
            const int again = g_crowd.again(now);
            join_launcher::State state;
            return reuse(known, now, again, state) ? state_lines(state, again) : ask_state(host, known, now, again);
        }
    }

    unsigned long long steamId = 0;
    std::string install;
    std::string error;
    // Password and Steam sign-in first: they need no database, so a script
    // without them never stands in anybody's way at the door.
    unsigned long long who = 0;
    if (!host.inventory().join_sender_known(body, who, error)) {
        return error == "off" ? result_line(error) : "ok=0\nerror=" + one_line(error) + "\n";
    }
    if (host.web().check_launcher_proof(who, value_of(lines, "claimcode"), value_of(lines, "claimverifier"), false) !=
        HostWebService::LauncherProof::Good) {
        return result_line("proof");
    }
    bool checked = false;
    {
        const join_waiting_room::Door::Turn turn(g_door, who);
        if (!turn.in()) {
            return wait_lines(turn.twice() ? join_waiting_room::Crowd::kSoonest : g_crowd.turned_away(now));
        }
        checked = host.inventory().verify_join_sender(body, steamId, install, error);
    }
    if (!checked) {
        // These come after the Steam sign-in was found good: no more reading.
        if ((error == "banned" || error == "player") &&
            join_launcher::valid_steam_text(claimed)) {
            g_passes.take_back(std::strtoull(claimed.c_str(), nullptr, 10));
        }
        if (error == "off" || error == "proof" || error == "banned" || error == "player") {
            return result_line(error);
        }
        return "ok=0\nerror=" + one_line(error) + "\n";
    }
    // Only a real install code (32 letters) is kept or counted.
    if (!LauncherActivity::valid_install_id(install)) {
        install.clear();
    }
    g_passes.give(steamId, passKey, now);
    g_crowd.seen(steamId, now);
    const int again = g_crowd.again(now);
    const std::string steamText = std::to_string(steamId);
    const std::string peer = LocalCoordinator::current_peer_address();

    if (action == "join_state") {
        join_launcher::State state;
        return reuse(steamId, now, again, state) ? state_lines(state, again) : ask_state(host, steamId, now, again);
    }

    // The same form or answer that is still on its way is no second one: a
    // double press, or the launcher coming back for its result.
    const std::string what = action == "join_apply" ? "apply" : "answer";
    if (!join_bot_line::Line::instance().has(steamText, what) && !apply_allowed(install, steamId, now)) {
        if (what == "apply" && last_known(steamId, now) == "checking") {
            // Pressed twice, or sent again by the launcher: they are being checked.
            join_launcher::State state;
            return reuse(steamId, now, again, state) ? state_lines(state, again) : ask_state(host, steamId, now, again);
        }
        // Too soon: its own answer, so the screen says so and never "sent"
        // (review round 1). Nothing went to the Discord bot.
        return result_line("too_soon");
    }

    std::string requestBody;
    if (action == "join_apply") {
        join_launcher::Answers answers;
        answers.over13 = value_of(lines, "over13") == "1";
        answers.country = value_of(lines, "country");
        answers.found = value_of(lines, "found");
        answers.hopes = value_of(lines, "hopes");
        answers.faceit = value_of(lines, "faceit");
        answers.fastcup = value_of(lines, "fastcup");
        const std::string problem = join_launcher::check_answers(answers);
        if (!problem.empty()) {
            return result_line(problem);  // nothing is sent or kept
        }
        // The install's code never leaves the host as it is (agreed with web-bot).
        const std::string pc = install.empty() ? std::string() : HostWebService::sha256_hex("cs-join-pc:" + install);
        requestBody = join_launcher::apply_body(steamText, value_of(lines, "persona"), peer, answers, pc);
    } else {
        const std::string text = join_launcher::clean_text(value_of(lines, "text"), join_launcher::kMostAnswer);
        if (text.empty()) {
            return result_line("missing_answers");
        }
        requestBody = join_launcher::answer_body(steamText, text);
    }
    const join_bot_line::Reply response =
        join_bot_line::Line::instance().ask(HostWebService::random_hex(16), steamText, what, requestBody);
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_states.erase(steamId);  // the next state is asked fresh
    }
    return from_bot(host, steamId, response, now, again);
}

}  // namespace join_launcher_host
}  // namespace cs
