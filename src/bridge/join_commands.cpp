// ---------------------------------------------------------------------------
// Join in the launcher, no code (27 Dec 2026): "auth/join-...".
//
//   auth/join-state   {}                         where this Steam account is up to
//   auth/join-apply   {over13, country, found, hopes, faceit, fastcup}
//   auth/join-answer  {text}                     the answer to a moderator's question
//
// Each answers {result, state}. result is one of: state, off, proof, banned,
// player, down, too_young, missing_answers, no_question, too_soon, wait (send
// the same again after "again" seconds). With "state", state
// is the screen's JSON (join_launcher_rules.hpp, state_for_launcher). The host
// passes it on from the Discord bot. "off" (or an older host that does not
// know the action) keeps the old code screen.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

#include "csgo_project/join_launcher_rules.hpp"

namespace cs {
namespace bridge {

namespace {

std::string field(const std::string& text)
{
    std::string out = text;
    for (char& c : out) {
        if (c == '\n' || c == '\r' || c == '\t') {
            c = ' ';
        }
    }
    return out.empty() ? std::string("<empty>") : out;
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

// Asks the host something about signing up and hands the answer to the page.
void answer(AppHost& host, const std::string& action, const std::string& extra, Responder& responder)
{
    std::vector<std::string> lines;
    std::string error;
    json::Value result = json::Value::object();
    if (!host.inventory().join_call(action, extra, lines, error)) {
        // An older host does not know the action: the old code screen stays.
        const bool unknown = error.find("Unknown action") != std::string::npos ||
                             error.find("unknown action") != std::string::npos;
        result.set("result", error == "proof" ? "proof" : unknown ? "off" : "down");
        result.set("error", error);
        responder.ok(std::move(result));
        return;
    }
    const std::string word = value_of(lines, "result");
    result.set("result", word.empty() ? std::string("down") : word);
    // Many people at once (30 Dec 2026): when to ask again, and whether the
    // form is still on its way to the check.
    result.set("again", static_cast<long long>(std::strtoll(value_of(lines, "again").c_str(), nullptr, 10)));
    result.set("onTheWay", value_of(lines, "ontheway") == "1");
    if (word == "state") {
        std::string parseError;
        json::Value state = json::parse(value_of(lines, "state"), parseError);
        if (!parseError.empty() || !state.is_object()) {
            result.set("result", "down");
        } else {
            result.set("state", std::move(state));
        }
    }
    responder.ok(std::move(result));
}

}  // namespace

// join in the launcher, 27 Dec 2026.
void register_join_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;

    dispatcher.register_command("auth/join-state", Thread::Background,
        [&host](const json::Value&, Responder responder) {
            answer(host, "join_state", std::string(), responder);
        });

    dispatcher.register_command("auth/join-apply", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            // The 13 or older tick is checked here too: under 13, nothing leaves the PC.
            if (!params["over13"].as_bool(false)) {
                json::Value result = json::Value::object();
                result.set("result", "too_young");
                responder.ok(std::move(result));
                return;
            }
            const std::string extra = "over13=1\ncountry=" + field(params["country"].as_string()) +
                                      "\nfound=" + field(params["found"].as_string()) +
                                      "\nhopes=" + field(params["hopes"].as_string()) +
                                      "\nfaceit=" + field(params["faceit"].as_string()) +
                                      "\nfastcup=" + field(params["fastcup"].as_string()) + "\n";
            answer(host, "join_apply", extra, responder);
        });

    dispatcher.register_command("auth/join-answer", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            answer(host, "join_answer", "text=" + field(params["text"].as_string()) + "\n", responder);
        });
}

}  // namespace bridge
}  // namespace cs
