#pragma once
// ---------------------------------------------------------------------------
// THE ADDRESS OF EACH PLAYER'S STEAM PICTURE (23 Dec 2026).
//
// So the website never has to ask Steam. Kept in players.steam_avatar_url,
// only the address as text, never the picture. "" means none known.
//
//   * The host asks Steam's public profile page itself. An address sent by a
//     launcher is never used.
//   * It happens on the upkeep thread within a few minutes of a sign-in, at most
//     about once a day for each player. A sign-in never waits for it.
//   * Players who have not been here lately are filled in once, two every two
//     minutes.
//   * Only https addresses on Steam's own picture hosts are saved.
//
// REMOVING A PLAYER'S DATA. Deleting the players row takes it along. When the
// row stays, run:
//   UPDATE players SET steam_avatar_url = '', steam_avatar_checked_at = UNIX_TIMESTAMP()
//   WHERE steam_id = ...
// The time matters: with 0 the one-time fill would fetch it again. After that
// it only comes back if the player signs in again.
//
// See tools/steam_pictures_tests.cpp.
// ---------------------------------------------------------------------------

#include <cstddef>
#include <functional>
#include <string>

namespace cs {
class DatabaseManager;
}

namespace cs::steam_pictures {

constexpr long long kAskAgainSeconds = 20 * 3600;
constexpr long long kSignedInEachPass = 12;
constexpr long long kFillEachPass = 2;
constexpr long long kSlowMs = 3000;
constexpr long long kPassMs = 20000;
constexpr int kStepMs = 2000;
constexpr std::size_t kMostLetters = 190;  // the size of the column

bool good_address(const std::string& url);

struct Answer {
    int status = 0;  // 0: no answer
    std::string body;
};
using Ask = std::function<Answer(unsigned long long steamId)>;

// Steam's public profile page for one player.
Answer ask_steam(unsigned long long steamId);

struct PassResult {
    int asked = 0;
    int saved = 0;
    long long restSeconds = 0;  // Steam is down or wants fewer questions
    std::string error;          // the database said no
};

PassResult pass(DatabaseManager& database, const Ask& ask, const std::function<bool()>& keepGoing, long long now,
                int pauseMs = 500, long long slowMs = kSlowMs, long long passMs = kPassMs);

}  // namespace cs::steam_pictures
