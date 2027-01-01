#pragma once

// CS:GO Project - Discord Rich Presence
//
// This module intentionally does NOT talk directly to the VPS/database.
// Feed it the player data returned by the existing coordinator/VPS code.
//
// Requires the Discord Social SDK C++ header:
//     discordpp.h
//
// The SDK's discordpp::RunCallbacks() must be called regularly from the
// application's event loop. Call DiscordPresence::tick() from the host's loop.
//
// Discord Application ID can be supplied to initialize(), or taken from the
// default below.
//
// This is the CS:GO Project Discord application's CLIENT ID. It is a public
// identifier -- it is sent to Discord by every client that connects and appears
// in the OAuth URL a player is shown -- so it lives in the source rather than
// in a config file. The application's client SECRET is a different thing
// entirely and must never appear in the launcher: the OAuth exchange happens on
// the backend, which is why discord/connect hands the player a URL rather than
// doing the exchange itself.
#ifndef CSGO_PROJECT_DISCORD_APPLICATION_ID
#define CSGO_PROJECT_DISCORD_APPLICATION_ID 0ULL  // your own Discord application id
#endif

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "discordpp.h"

namespace csgoproject {

struct DiscordPlayerStats {
    std::string rank;          // e.g. "Global Elite"
    int skillRating = 0;       // e.g. 2184
    double kd = 0.0;            // e.g. 1.34
    double winPercent = 0.0;    // e.g. 57.0
    bool valid = false;
};

struct DiscordPartyInfo {
    std::string id;
    int currentSize = 0;
    int maxSize = 0;
    bool valid = false;
};

enum class DiscordPresenceState {
    Launcher,
    Party,
    Queueing,
    InGame,
    PostMatch
};

struct DiscordMatchInfo {
    std::string map;
    std::string score;          // e.g. "8 - 5"
    std::string round;          // e.g. "Round 14"
    std::string matchId;
    std::int64_t startedAtUnix = 0;
    bool valid = false;
};

class DiscordPresence final {
public:
    DiscordPresence();
    ~DiscordPresence();

    DiscordPresence(const DiscordPresence&) = delete;
    DiscordPresence& operator=(const DiscordPresence&) = delete;

    // Safe to call when Discord is not installed/running.
    // Rich Presence simply remains unavailable in that case.
    bool initialize(std::uint64_t applicationId);

    // Convenience overload if CSGO_PROJECT_DISCORD_APPLICATION_ID
    // is defined at compile time.
    bool initialize();

    void shutdown();

    // Must be called regularly by the launcher/game event loop.
    // The Discord SDK documentation recommends doing this around every 10ms.
    void tick();

    bool isInitialized() const;
    bool isReady() const;

    // Feed these values from the existing VPS/coordinator/database-backed
    // player data. This module never needs database credentials.
    void setPlayerStats(const DiscordPlayerStats& stats);
    void clearPlayerStats();

    void setState(DiscordPresenceState state);

    // Launcher/menu state.
    void setLauncher();

    // Party/lobby state.
    void setParty(const DiscordPartyInfo& party);

    // Matchmaking/queue state.
    void setQueueing(const std::string& queueName = "Competitive");

    // In-game state.
    void setInGame(const DiscordMatchInfo& match);

    // Optional post-match state. Keeps the final stats visible briefly.
    void setPostMatch(const std::string& result, int srDelta = 0);

    // Clears the activity from Discord.
    void clear();

    // Useful when your existing application state changes and you want an
    // immediate update rather than waiting for the normal dirty-state tick.
    void requestUpdate();

private:
    struct Snapshot {
        DiscordPresenceState state = DiscordPresenceState::Launcher;
        DiscordPlayerStats stats;
        DiscordPartyInfo party;
        DiscordMatchInfo match;
        std::string queueName = "Competitive";
        std::string postMatchResult;
        int postMatchSrDelta = 0;
        std::uint64_t generation = 0;
    };

    void markDirtyLocked();
    void publishSnapshot(const Snapshot& snapshot);
    void publishIfDirty();

    static std::string formatStats(const DiscordPlayerStats& stats);
    static std::string formatRankAndRating(const DiscordPlayerStats& stats);

    std::shared_ptr<discordpp::Client> client_;

    mutable std::mutex mutex_;
    Snapshot snapshot_;
    bool initialized_ = false;
    bool ready_ = false;
    bool dirty_ = false;
    bool clearPending_ = false;
    std::uint64_t publishedGeneration_ = 0;
    std::uint64_t applicationId_ = 0;
};

} // namespace csgoproject
