// The launcher's own copy of the last matchmaking answer, and sending intents.
// What other files may use from here is listed in matchmaking_session.hpp.

#include "csgo_project/matchmaking_session.hpp"

#include "csgo_project/coordinator_api_client.hpp"
#include "csgo_project/coordinator_settings.hpp"
#include "csgo_project/search_steps.hpp"

#include <chrono>
#include <ctime>
#include <fstream>
#include <limits>
#include <string>
#include <system_error>
#include <utility>

namespace cs {
namespace {

// The party endpoints answer with a party snapshot; everything else answers
// with a matchmaking one. Keyed on the action rather than on what came back,
// so a malformed reply cannot be mistaken for the other kind.
bool is_party_action(const std::string& action)
{
    return action.rfind("party_", 0) == 0;
}

}  // namespace

// ptoken= and country= lines sent ahead of every request's own lines.
std::string MatchmakingSession::credential_lines() const
{
    std::string lines;
    const std::string token = config_.ptoken ? config_.ptoken() : std::string();
    if (!token.empty()) {
        lines += "ptoken=" + token + "\n";
    }
    const std::string country = config_.country ? config_.country() : std::string();
    if (country.size() == 2) {
        lines += "country=" + country + "\n";
    }
    if (config_.activity) {
        lines += config_.activity();
    }
    return lines;
}

MatchmakingSession::MatchmakingSession(Config config)
    : config_(std::move(config))
{
}

bool MatchmakingSession::post(const std::string& action, const std::string& extra,
                              std::string& errorOut, bool* noAnswer)
{
    if (action != "search" && action != "state" && action != "party_state") {
        // Before it is sent: a search waiting for its answer must see it at once.
        std::lock_guard<std::mutex> lock(mutex_);
        ++(is_party_action(action) || action == "team_chat" ? partyActed_ : acted_);
    }
    const std::string identity = config_.identity ? config_.identity() : std::string();
    if (identity.empty()) {
        errorOut = is_party_action(action) ? "Sign in before using parties."
                                           : "Sign in before using matchmaking.";
        return false;
    }

    CoordinatorSettings settings;
    settings.coordinatorUrl = config_.baseUrl ? config_.baseUrl() : std::string();
    const CoordinatorApiClient client(settings);

    const std::string body = mmproto::intent_body(
        identity, config_.displayName ? config_.displayName() : std::string("Player"), credential_lines() + extra);
    const CoordinatorApiResult<std::string> response =
        // A search is worth waiting a little longer for (28 Dec 2026).
        client.post("/v1/mm/" + action, body, action == "search" ? 8000 : 4000);
    if (!response.ok) {
        if (noAnswer != nullptr) {
            *noAnswer = true;
        }
        errorOut = response.errorMessage.empty()
            ? (is_party_action(action) ? "Party host unreachable." : "Matchmaking host unreachable.")
            : response.errorMessage;
        return false;
    }

    const std::string defaultError = is_party_action(action) ? "Party request failed."
                                                             : "Matchmaking request failed.";
    const mmproto::Envelope envelope = mmproto::parse_envelope(response.data, defaultError);
    if (!envelope.ok) {
        errorOut = envelope.error;
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (is_party_action(action)) {
        party_ = mmproto::party_from(envelope.values);
    } else {
        // Stamped for every non-party action, not just "state": search,
        // cancel, accept and decline all adopt a fresh matchmaking snapshot,
        // so all of them make the cached one current.
        matchmakingAt_ = std::chrono::steady_clock::now();
        matchmakingStamped_ = true;
        // The previous snapshot is what supplies the carry-forward fields the
        // host omits -- the queue counters and the map pool. Reading it under
        // the same lock that replaces it is what stops a concurrent refresh
        // from carrying forward a value that has already been superseded.
        matchmaking_ = mmproto::matchmaking_from(envelope.values, matchmaking_);
        if (search_steps::in_queue_or_starting(matchmaking_.phase)) {
            ++seen_;
        }
        // How far the host's clock is from this PC's. A PC whose clock is set
        // by hand can be minutes out, and every deadline the host sends is on
        // the host's clock.
        if (matchmaking_.hostNow > 0) {
            const long long localNow = static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(
                                                                  std::chrono::system_clock::now().time_since_epoch())
                                                                  .count());
            // 18 Nov 2026: only taken when it moved by 2 seconds or more.
            // Both clocks are whole seconds and the answer takes a moment to
            // arrive, so the measurement wobbles by a second from one answer
            // to the next; following every wobble made the accept countdown
            // repeat or skip a number while team-mates accepted.
            const long long measured = matchmaking_.hostNow - localNow;
            if (measured - matchmaking_.hostClockOffset >= 2 || matchmaking_.hostClockOffset - measured >= 2) {
                matchmaking_.hostClockOffset = measured;
            }
        }
        // AFTER the snapshot is adopted, because the decision depends on the
        // phase that just arrived and on what the previous snapshot carried
        // forward into it.
        stamp_queue_clock_locked(matchmaking_);
    }
    known_ = true;
    return true;
}

// POSTs /v1/mm/<action> and hands back the reply's key/value pairs. For requests
// whose answer is NOT a snapshot -- the admin views of the matchmaking penalty
// ladder.
bool MatchmakingSession::raw_post(const std::string& action, const std::string& extra,
                                  mmproto::Fields& valuesOut, std::string& errorOut) const
{
    valuesOut.clear();
    const std::string identity = config_.identity ? config_.identity() : std::string();
    if (identity.empty()) {
        errorOut = "Sign in first.";
        return false;
    }

    CoordinatorSettings settings;
    settings.coordinatorUrl = config_.baseUrl ? config_.baseUrl() : std::string();
    const CoordinatorApiClient client(settings);

    const std::string body = mmproto::intent_body(
        identity, config_.displayName ? config_.displayName() : std::string("Player"), credential_lines() + extra);
    const CoordinatorApiResult<std::string> response = client.post("/v1/mm/" + action, body, 4000);
    if (!response.ok) {
        errorOut = response.errorMessage.empty() ? "Matchmaking host unreachable."
                                                 : response.errorMessage;
        return false;
    }

    const mmproto::Envelope envelope =
        mmproto::parse_envelope(response.data, "Matchmaking request failed.");
    if (!envelope.ok) {
        errorOut = envelope.error;
        return false;
    }
    valuesOut = envelope.values;
    return true;
}

// Stamps the queue's start instant onto `snapshot` when nothing else has. Called
// under `mutex_`, with the snapshot the host just answered with. Three cases, in
// order: searching, already stamped -- left alone.
void MatchmakingSession::stamp_queue_clock_locked(mmproto::MatchmakingSnapshot& snapshot)
{
    const std::string identity = config_.identity ? config_.identity() : std::string();

    if (!snapshot.searching()) {
        // Not in a queue, so there is no queue clock. Clearing the file as
        // well as the field is what stops the NEXT queue from inheriting this
        // one's start time -- which would show a player who has just pressed
        // Find Match that they have been searching for an hour.
        if (queueStamp_ != 0) {
            queueStamp_ = 0;
            remember_queue_stamp(identity, 0);
        }
        snapshot.searchStartedAt = 0;
        return;
    }

    // The host's own value wins outright where it sends one: it is the
    // authority on when it put this player in a queue, and it is the same
    // number for every launcher the player might be looking at.
    if (snapshot.searchStartedAt > 0) {
        if (snapshot.searchStartedAt != queueStamp_) {
            queueStamp_ = snapshot.searchStartedAt;
            remember_queue_stamp(identity, queueStamp_);
        }
        return;
    }

    if (queueStamp_ == 0) {
        // First snapshot of this queue. A remembered stamp for THIS player is
        // a relaunch mid-queue and is adopted; anything else -- a different
        // account, no file, a stamp from a queue that has since ended -- reads
        // the clock, which is the moment the launcher found out.
        const long long remembered = remembered_queue_stamp(identity);
        const long long nowSeconds =
            static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(
                                       std::chrono::system_clock::now().time_since_epoch())
                                       .count());
        // A remembered stamp in the future, or older than a day, is not a
        // queue -- it is a clock that moved or a file nobody cleaned up.
        const bool usable =
            remembered > 0 && remembered <= nowSeconds && (nowSeconds - remembered) < 86400;
        // On the host's clock, like every other time the page is handed.
        queueStamp_ = usable ? remembered : nowSeconds + snapshot.hostClockOffset;
        remember_queue_stamp(identity, queueStamp_);
    }

    snapshot.searchStartedAt = queueStamp_;
}

// Reads back a stamp written by this player. 0 for anything else.
long long MatchmakingSession::remembered_queue_stamp(const std::string& identity) const
{
    if (config_.queueStampPath.empty() || identity.empty()) {
        return 0;
    }
    std::ifstream in(config_.queueStampPath);
    if (!in) {
        return 0;
    }
    std::string line;
    if (!std::getline(in, line)) {
        return 0;
    }
    const std::size_t separator = line.find('\t');
    if (separator == std::string::npos) {
        return 0;
    }
    // The identity guard is the point of writing it: a stamp is one player's
    // queue, and a shared machine must not hand it to the next person to
    // sign in.
    if (line.substr(0, separator) != identity) {
        return 0;
    }
    try {
        return std::stoll(line.substr(separator + 1));
    } catch (...) {
        return 0;
    }
}

// Writes, or clears when `startedAt` is 0. Failures are ignored: a queue clock
// that cannot be remembered is worth less than a launcher that refuses to queue.
void MatchmakingSession::remember_queue_stamp(const std::string& identity,
                                              long long startedAt) const
{
    if (config_.queueStampPath.empty()) {
        return;
    }
    if (startedAt <= 0 || identity.empty()) {
        std::error_code ignored;
        std::filesystem::remove(config_.queueStampPath, ignored);
        return;
    }
    std::ofstream out(config_.queueStampPath, std::ios::trunc);
    if (!out) {
        return;
    }
    out << identity << '\t' << startedAt << '\n';
}

mmproto::MatchmakingSnapshot MatchmakingSession::matchmaking() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return matchmaking_;
}

mmproto::PartySnapshot MatchmakingSession::party() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return party_;
}

MatchmakingSession::Moves MatchmakingSession::moves() const
{
    Moves now;
    now.identity = identity();
    std::lock_guard<std::mutex> lock(mutex_);
    now.acted = acted_;
    now.party = partyActed_;
    now.seen = seen_;
    return now;
}

std::string MatchmakingSession::identity() const
{
    return config_.identity ? config_.identity() : std::string();
}

std::string MatchmakingSession::server_ip() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return matchmaking_.serverIp;
}

bool MatchmakingSession::known() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return known_;
}

// How long ago the matchmaking snapshot was last adopted, in milliseconds.
// Exists so a caller can answer "what is the state" WITHOUT going back to the
// network when something else already asked a moment ago.
long long MatchmakingSession::snapshot_age_ms() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (!matchmakingStamped_) {
        // Never refreshed. Deliberately not 0: a caller asking "is this fresh
        // enough to serve" must get "no" from a session that has never spoken
        // to the host, not "yes, zero milliseconds old".
        return std::numeric_limits<long long>::max();
    }
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - matchmakingAt_)
        .count();
}

}  // namespace cs
