#pragma once
// ---------------------------------------------------------------------------
// What the website's answer about one won membership means (30 Dec 2026).
//
// POST /host/gift answers a refusal with 400, 409 or 429 AND a line that says
// why. The HTTP client calls every answer that is not 2xx "not a success", and
// the host stopped reading there: a player who once took a payment back
// ("chargeback") looked like "the website is away", so nobody after them in the
// list got their week. The number and the words are read here instead.
//
// For good only when the website itself says so in its own words (ok=0 and an
// error). Anything else, such as a page from something in between, is "later":
// a week may come late, but is never lost over a guess. No network, no file.
// ---------------------------------------------------------------------------

#include <map>
#include <string>

namespace cs {
namespace cup_extras {

enum GiftAnswer { GiftRefused = -1, GiftLater = 0, GiftGiven = 1, GiftTomorrow = 2 };

/**
 * `statusCode` is the answer's number (0 = no answer), `lines` its key=value
 * lines, `ref` the reference that was sent. `noteOut` gets when it runs until,
 * or the website's word for the refusal.
 */
inline GiftAnswer read_gift_answer(long statusCode, const std::map<std::string, std::string>& lines,
                                   const std::string& ref, std::string& noteOut)
{
    noteOut.clear();
    const auto field = [&](const char* key) {
        const auto found = lines.find(key);
        return found == lines.end() ? std::string() : found->second;
    };
    if (statusCode == 200) {
        if (field("ok") != "1" || field("ref") != ref) return GiftLater;
        const std::string state = field("state");
        const std::string until = field("until");
        if (state == "waiting") {
            noteOut = "starting after the membership you have now";
        } else if (state == "saved") {
            noteOut = "kept for you until the membership you pay for ends";
        } else if (!until.empty()) {
            noteOut = "until " + until;
        }
        return GiftGiven;
    }
    if (field("ok") != "0" || field("error").empty()) return GiftLater;
    noteOut = field("error");
    if (statusCode == 429) return noteOut == "daily_limit" ? GiftTomorrow : GiftLater;
    if (statusCode == 400 || statusCode == 409) return GiftRefused;  // bad_*, different_gift, chargeback
    return GiftLater;  // 401, 404, 5xx, migration_needed
}

}  // namespace cup_extras
}  // namespace cs
