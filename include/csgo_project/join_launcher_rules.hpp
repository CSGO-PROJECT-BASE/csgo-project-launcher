#pragma once
// ---------------------------------------------------------------------------
// Join in the launcher, no code (27 Dec 2026, the owner's yes to Q321).
//
// A new player signs in through Steam, answers the join form in the launcher
// and the Discord bot runs the same check as for Discord and the website.
//
// Pure rules only (no network, no database), so
// tools/join_launcher_rules_tests.cpp can press them many times. Used by
// join_launcher_host.cpp (the host's side) and inventory_manager_join.cpp.
//
//   host -> bot   POST /v1/verify/launcher/apply   (apply_body)
//                 GET  /v1/verify/launcher/state   (parse_state)
//                 POST /v1/verify/launcher/answer  (answer_body)
//   bot -> host   POST /v1/bot/join-approved       (parse_approved)
// ---------------------------------------------------------------------------

#include "csgo_project/json.hpp"

#include <cstdlib>
#include <string>
#include <vector>

namespace cs {
namespace join_launcher {

constexpr std::size_t kMostName = 64;
constexpr std::size_t kMostFound = 200;
constexpr std::size_t kMostHopes = 500;
constexpr std::size_t kMostProfile = 200;
constexpr std::size_t kMostAnswer = 500;
constexpr std::size_t kMostReasons = 10;
constexpr std::size_t kMostReasonText = 300;
// The host asks the Discord bot about one Steam account at most this often;
// a launcher asking faster gets the last answer again.
constexpr long long kStateReuseSeconds = 3;
constexpr long long kApprovalSeconds = 7LL * 24LL * 60LL * 60LL;

// When it was approved: missing, 0 or in the future counts as now.
inline long long approval_time(long long at, long long now)
{
    return at > 0 && at < now ? at : now;
}

inline bool approval_runs(long long approvedAt, long long now)
{
    return now < approvedAt + kApprovalSeconds;
}
// One apply (or answer) every 25 seconds from one PC and one Steam account
// (review round 1: the Discord bot keeps its own waits, 30 s after a fix).
constexpr long long kApplyEverySeconds = 25;

struct Answers {
    bool over13 = false;
    std::string country;  // two capital letters
    std::string found;
    std::string hopes;
    std::string faceit;   // optional
    std::string fastcup;  // optional
};

struct State {
    bool ok = false;
    std::string status;   // not_applied checking fix review denied approved
    std::string application;
    std::vector<std::string> reasons;
    std::vector<std::string> reasonCodes;
    long long nextTryAt = 0;
    long long retryAt = 0;
    std::string questionText;
    long long questionAt = 0;
    bool answered = false;
    std::string language;
    std::string friendUrl;  // with add_our_steam: our Steam account page
    std::string via;        // launcher, discord or website once approved; "" = not said
    long long approvedAt = 0;  // "at", with approved: the moment of the approval
};

// Text a player typed: control signs become spaces, ends trimmed, at most
// `most` letters without cutting a UTF-8 sign in half.
inline std::string clean_text(const std::string& text, std::size_t most)
{
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        const unsigned char u = static_cast<unsigned char>(c);
        out.push_back(u < 0x20 || u == 0x7F ? ' ' : c);
    }
    const std::size_t first = out.find_first_not_of(' ');
    if (first == std::string::npos) {
        return std::string();
    }
    out = out.substr(first, out.find_last_not_of(' ') - first + 1);
    // "most" counts letters (characters), as the screen and the Discord bot
    // do, not bytes: 500 Russian letters stay 500 (review round 1).
    std::size_t letters = 0;
    std::size_t cut = 0;
    while (cut < out.size()) {
        std::size_t next = cut + 1;
        // At most 4 bytes a letter, so broken text can't be longer than it looks.
        while (next < out.size() && next - cut < 4 && (static_cast<unsigned char>(out[next]) & 0xC0) == 0x80) {
            ++next;
        }
        if (letters == most) {
            break;
        }
        ++letters;
        cut = next;
    }
    if (cut < out.size()) {
        out.resize(cut);
        while (!out.empty() && out.back() == ' ') {
            out.pop_back();
        }
    }
    return out;
}

inline bool valid_country(const std::string& code)
{
    return code.size() == 2 && code[0] >= 'A' && code[0] <= 'Z' && code[1] >= 'A' && code[1] <= 'Z';
}

inline bool valid_steam_text(const std::string& text)
{
    if (text.size() != 17 || text.rfind("7656", 0) != 0) {
        return false;
    }
    return text.find_first_not_of("0123456789") == std::string::npos;
}

// Checks and cleans the launcher's answers. Returns "" when they may be sent,
// otherwise the word for what is wrong: too_young, missing_answers.
inline std::string check_answers(Answers& answers)
{
    if (!answers.over13) {
        return "too_young";
    }
    for (char& c : answers.country) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    answers.found = clean_text(answers.found, kMostFound);
    answers.hopes = clean_text(answers.hopes, kMostHopes);
    answers.faceit = clean_text(answers.faceit, kMostProfile);
    answers.fastcup = clean_text(answers.fastcup, kMostProfile);
    if (!valid_country(answers.country) || answers.found.empty()) {
        return "missing_answers";
    }
    return std::string();
}

// pc: a one-way scramble of this launcher install's code, made on the host,
// so the Discord bot counts applications by PC (agreed with web-bot 27 Dec
// 2026). Left out when empty; the Discord bot then counts by ip.
inline std::string apply_body(const std::string& steamId, const std::string& steamName, const std::string& ip,
                              const Answers& answers, const std::string& pc = std::string())
{
    json::Value inner = json::Value::object();
    inner.set("country", answers.country);
    inner.set("found", answers.found);
    inner.set("hopes", answers.hopes);
    inner.set("faceit", answers.faceit);
    inner.set("fastcup", answers.fastcup);
    json::Value out = json::Value::object();
    out.set("steamId", steamId);
    out.set("steamName", clean_text(steamName, kMostName));
    out.set("ip", ip);
    if (!pc.empty() && pc.size() <= 128) {
        out.set("pc", pc);
    }
    out.set("over13", answers.over13);
    out.set("answers", std::move(inner));
    return out.serialize();
}

inline std::string answer_body(const std::string& steamId, const std::string& text)
{
    json::Value out = json::Value::object();
    out.set("steamId", steamId);
    out.set("text", clean_text(text, kMostAnswer));
    return out.serialize();
}

inline bool known_status(const std::string& status)
{
    return status == "not_applied" || status == "checking" || status == "fix" || status == "review" ||
           status == "denied" || status == "approved";
}

// The words the launcher has its own text for. Anything else becomes "other".
inline bool known_reason_code(const std::string& code)
{
    static const char* const kCodes[] = {"private_profile", "private_games", "add_our_steam", "several_bans",
                                         "vac_live",        "too_few_hours", "rank_too_low",  "crossban",
                                         "denied_in_discord", "staff",       "other"};
    for (const char* known : kCodes) {
        if (code == known) {
            return true;
        }
    }
    return false;
}

// The lead's rule (27 Dec 2026): no English line from the check may show how a
// cheat check works, a trust score or a ban list's name. For these words the
// player sees only the launcher's own fixed text.
inline bool english_line_allowed(const std::string& code)
{
    return !(code == "several_bans" || code == "vac_live" || code == "crossban" || code == "denied_in_discord");
}

// The Discord bot's state. False for an answer that is not one: the launcher
// then says "we can't check right now". Reasons are cut to 10, each to 300
// bytes; codes line up with reasons ("other" where the bot sent none).
inline bool parse_state(const std::string& body, State& out)
{
    out = State();
    std::string parseError;
    const json::Value v = json::parse(body, parseError);
    if (!parseError.empty() || !v.is_object() || !v["ok"].as_bool(false)) {
        return false;
    }
    const std::string status = v["status"].as_string();
    if (!known_status(status)) {
        return false;
    }
    out.status = status;
    out.application = clean_text(v["application"].as_string(), 64);
    const json::Value& reasons = v["reasons"];
    const json::Value& codes = v["reasonCodes"];
    if (reasons.is_array()) {
        for (std::size_t i = 0; i < reasons.size() && out.reasons.size() < kMostReasons; ++i) {
            out.reasons.push_back(clean_text(reasons[i].as_string(), kMostReasonText));
            std::string code = codes.is_array() && i < codes.size() ? codes[i].as_string() : std::string();
            out.reasonCodes.push_back(known_reason_code(code) ? code : std::string("other"));
        }
    }
    out.nextTryAt = v["nextTryAt"].as_integer(0);
    out.retryAt = v["retryAt"].as_integer(0);
    const json::Value& question = v["question"];
    if (question.is_object()) {
        out.questionText = clean_text(question["text"].as_string(), kMostAnswer * 2);
        out.questionAt = question["at"].as_integer(0);
    }
    out.answered = v["answered"].as_bool(false);
    out.approvedAt = status == "approved" ? v["at"].as_integer(0) : 0;
    const std::string language = v["language"].as_string();
    if (language.size() == 2 && language.find_first_not_of("abcdefghijklmnopqrstuvwxyz") == std::string::npos) {
        out.language = language;
    }
    const std::string via = v["via"].as_string();
    if (via == "launcher" || via == "discord" || via == "website") {
        out.via = via;
    }
    const std::string friendUrl = v["friendUrl"].as_string();
    if (friendUrl.rfind("https://steamcommunity.com/", 0) == 0 && friendUrl.size() <= 200 &&
        friendUrl.find_first_of(" \"<>\\") == std::string::npos) {
        out.friendUrl = friendUrl;
    }
    out.ok = true;
    return true;
}

// What the launcher's screen gets: the state as JSON, with the English lines
// the lead does not allow taken out (an empty string in their place).
inline std::string state_for_launcher(const State& state)
{
    json::Value out = json::Value::object();
    out.set("status", state.status);
    out.set("application", state.application);
    json::Value reasons = json::Value::array();
    json::Value codes = json::Value::array();
    for (std::size_t i = 0; i < state.reasons.size(); ++i) {
        const std::string& code = state.reasonCodes[i];
        reasons.push_back(english_line_allowed(code) ? state.reasons[i] : std::string());
        codes.push_back(code);
    }
    out.set("reasons", std::move(reasons));
    out.set("reasonCodes", std::move(codes));
    out.set("nextTryAt", state.nextTryAt);
    out.set("retryAt", state.retryAt);
    // The screen reads {text, at}, or null when there is no question (review round 1).
    if (state.questionText.empty()) {
        out.set("question", json::Value(nullptr));
    } else {
        json::Value question = json::Value::object();
        question.set("text", state.questionText);
        question.set("at", state.questionAt);
        out.set("question", std::move(question));
    }
    out.set("answered", state.answered);
    out.set("language", state.language);
    out.set("friendUrl", state.friendUrl);
    return out.serialize();
}

struct Approved {
    unsigned long long steamId = 0;
    std::string application;
    long long at = 0;
    bool allowed = true;
};

// POST /v1/bot/join-approved {"steamId","application","at","allowed"}. A
// missing "allowed" means true; anything but a clear true or false is refused.
inline bool parse_approved(const std::string& body, Approved& out, std::string& errorOut)
{
    out = Approved();
    std::string parseError;
    const json::Value v = json::parse(body, parseError);
    const std::string steamText = v["steamId"].as_string();
    if (!parseError.empty() || !v.is_object() || !valid_steam_text(steamText)) {
        errorOut = "steamId (17 digits, as text) is needed.";
        return false;
    }
    const json::Value& allowed = v["allowed"];
    if (!allowed.is_null() && !allowed.is_bool()) {
        errorOut = "allowed must be true or false.";
        return false;
    }
    out.steamId = std::strtoull(steamText.c_str(), nullptr, 10);
    out.application = clean_text(v["application"].as_string(), 64);
    out.at = v["at"].as_integer(0);
    out.allowed = allowed.is_null() ? true : allowed.as_bool(true);
    return true;
}

// The Discord bot's errors on apply and answer that mean "the player waits":
// 503 (switched_off, not_set_up), no answer, any other 5xx.
// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
inline bool bot_down(int statusCode, bool answered)
{
    return !answered || statusCode >= 500 || statusCode == 0;
}

}  // namespace join_launcher
}  // namespace cs
