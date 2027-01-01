// NOT BUILT: an older way of showing your status through Discord's own kit,
// which is not in this release. The working one is discord_status.cpp.

#define DISCORDPP_IMPLEMENTATION
#include "discord.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <utility>

namespace csgoproject {

namespace {

std::string trimToDiscordField(const std::string& input, std::size_t maxLength = 128) {
    if (input.size() <= maxLength) {
        return input;
    }

    if (maxLength <= 3) {
        return input.substr(0, maxLength);
    }

    return input.substr(0, maxLength - 3) + "...";
}

std::string formatPercent(double value) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(1) << value << "%";
    return out.str();
}

std::string formatKd(double value) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(2) << value;
    return out.str();
}

} // namespace

DiscordPresence::DiscordPresence() = default;

DiscordPresence::~DiscordPresence() {
    shutdown();
}

// Starts Discord's kit.
bool DiscordPresence::initialize(std::uint64_t applicationId) {
    std::lock_guard<std::mutex> lock(mutex_);

    if (initialized_) {
        return true;
    }

    if (applicationId == 0) {
        std::cerr << "[Discord] No application ID configured.\n";
        return false;
    }

    applicationId_ = applicationId;

    try {
        client_ = std::make_shared<discordpp::Client>();

        client_->AddLogCallback(
            [](auto message, auto severity) {
                std::cerr << "[Discord] "
                          << discordpp::EnumToString(severity)
                          << ": " << message << '\n';
            },
            discordpp::LoggingSeverity::Warning
        );

        // Rich Presence can be used directly over Discord RPC without
        // OAuth/account linking. The Discord desktop client must be running.
        //
        // NOTE: because we take the RPC-only path (no Connect(), no
        // authentication), the client never transitions to Status::Ready.
        // Publishing must therefore NOT be gated on ready_ -- see tick(),
        // publishIfDirty() and isReady().
        client_->SetApplicationId(applicationId_);

        client_->SetStatusChangedCallback(
            [this](discordpp::Client::Status status,
                   discordpp::Client::Error error,
                   int32_t errorDetail) {
                std::lock_guard<std::mutex> callbackLock(mutex_);

                ready_ = (status == discordpp::Client::Status::Ready);

                if (error != discordpp::Client::Error::None) {
                    std::cerr << "[Discord] Connection error: "
                              << discordpp::Client::ErrorToString(error)
                              << " (" << errorDetail << ")\n";
                }

                // Discord may disappear/restart while the launcher is alive.
                // Mark the current state dirty so it gets re-published once
                // Discord becomes available again. (In the RPC-only path this
                // callback may never fire; recovery is primarily handled by
                // re-arming dirty_ on a failed UpdateRichPresence result.)
                if (ready_) {
                    dirty_ = true;
                }
            }
        );

        initialized_ = true;
        dirty_ = true;
        clearPending_ = false;

        std::cerr << "[Discord] Rich Presence initialized.\n";
        return true;
    } catch (const std::exception& ex) {
        std::cerr << "[Discord] Initialization failed: "
                  << ex.what() << '\n';

        client_.reset();
        initialized_ = false;
        ready_ = false;
        return false;
    }
}

bool DiscordPresence::initialize() {
#ifdef CSGO_PROJECT_DISCORD_APPLICATION_ID
    return initialize(
        static_cast<std::uint64_t>(
            CSGO_PROJECT_DISCORD_APPLICATION_ID
        )
    );
#else
    std::cerr << "[Discord] CSGO_PROJECT_DISCORD_APPLICATION_ID "
                 "is not defined.\n";
    return false;
#endif
}

// Stops it and clears the status.
void DiscordPresence::shutdown() {
    std::lock_guard<std::mutex> lock(mutex_);

    if (!initialized_) {
        return;
    }

    // Clear the presence before destroying the client where possible.
    if (client_) {
        try {
            discordpp::Activity emptyActivity;
            client_->UpdateRichPresence(
                emptyActivity,
                [](const discordpp::ClientResult&) {}
            );
        } catch (...) {
            // Discord must never be allowed to crash the launcher during exit.
        }
    }

    client_.reset();
    initialized_ = false;
    ready_ = false;
    dirty_ = false;
    clearPending_ = false;
    publishedGeneration_ = 0;
}

// Has to run often, or Discord's kit does nothing.
void DiscordPresence::tick() {
    bool shouldPublish = false;

    {
        std::lock_guard<std::mutex> lock(mutex_);

        if (!initialized_ || !client_) {
            return;
        }
    }

    // SDK callbacks must be pumped regularly.
    try {
        discordpp::RunCallbacks();
    } catch (...) {
        // Never allow Discord SDK errors to take down the launcher.
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        // RPC-only Rich Presence never reaches Status::Ready -- that belongs to
        // the authenticated Connect() flow, which this module deliberately does
        // not use. Gating on ready_ here would block publishing forever, so we
        // only require that we're initialized and have pending changes.
        shouldPublish = initialized_ && dirty_;
    }

    if (shouldPublish) {
        publishIfDirty();
    }
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool DiscordPresence::isInitialized() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return initialized_;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool DiscordPresence::isReady() const {
    std::lock_guard<std::mutex> lock(mutex_);
    // In the RPC-only path the SDK does not transition to Status::Ready, so
    // "ready to publish" simply means the client has been initialized.
    return initialized_;
}

void DiscordPresence::markDirtyLocked() {
    ++snapshot_.generation;
    dirty_ = true;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
void DiscordPresence::setPlayerStats(const DiscordPlayerStats& stats) {
    std::lock_guard<std::mutex> lock(mutex_);
    snapshot_.stats = stats;
    markDirtyLocked();
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
void DiscordPresence::clearPlayerStats() {
    std::lock_guard<std::mutex> lock(mutex_);
    snapshot_.stats = {};
    markDirtyLocked();
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
void DiscordPresence::setState(DiscordPresenceState state) {
    std::lock_guard<std::mutex> lock(mutex_);
    snapshot_.state = state;
    markDirtyLocked();
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
void DiscordPresence::setLauncher() {
    std::lock_guard<std::mutex> lock(mutex_);
    snapshot_.state = DiscordPresenceState::Launcher;
    snapshot_.queueName = "Competitive";
    snapshot_.match = {};
    snapshot_.postMatchResult.clear();
    snapshot_.postMatchSrDelta = 0;
    markDirtyLocked();
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
void DiscordPresence::setParty(const DiscordPartyInfo& party) {
    std::lock_guard<std::mutex> lock(mutex_);
    snapshot_.state = DiscordPresenceState::Party;
    snapshot_.party = party;
    markDirtyLocked();
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
void DiscordPresence::setQueueing(const std::string& queueName) {
    std::lock_guard<std::mutex> lock(mutex_);
    snapshot_.state = DiscordPresenceState::Queueing;
    snapshot_.queueName = queueName.empty() ? "Competitive" : queueName;
    markDirtyLocked();
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
void DiscordPresence::setInGame(const DiscordMatchInfo& match) {
    std::lock_guard<std::mutex> lock(mutex_);
    snapshot_.state = DiscordPresenceState::InGame;
    snapshot_.match = match;
    markDirtyLocked();
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
void DiscordPresence::setPostMatch(const std::string& result, int srDelta) {
    std::lock_guard<std::mutex> lock(mutex_);
    snapshot_.state = DiscordPresenceState::PostMatch;
    snapshot_.postMatchResult = result;
    snapshot_.postMatchSrDelta = srDelta;
    markDirtyLocked();
}

void DiscordPresence::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    clearPending_ = true;
    dirty_ = true;
    ++snapshot_.generation;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
void DiscordPresence::requestUpdate() {
    std::lock_guard<std::mutex> lock(mutex_);
    dirty_ = true;
}

std::string DiscordPresence::formatRankAndRating(
    const DiscordPlayerStats& stats
) {
    if (!stats.valid) {
        return "Competitive";
    }

    std::ostringstream out;

    if (!stats.rank.empty()) {
        out << stats.rank;
    } else {
        out << "Unranked";
    }

    out << " • SR " << stats.skillRating;
    return trimToDiscordField(out.str());
}

std::string DiscordPresence::formatStats(
    const DiscordPlayerStats& stats
) {
    if (!stats.valid) {
        return "Stats unavailable";
    }

    std::ostringstream out;
    out << "K/D " << formatKd(stats.kd)
        << " • Win " << formatPercent(stats.winPercent);

    return trimToDiscordField(out.str());
}

void DiscordPresence::publishIfDirty() {
    Snapshot localSnapshot;

    {
        std::lock_guard<std::mutex> lock(mutex_);

        // No ready_ check: the RPC-only path never reaches Status::Ready.
        if (!initialized_ || !client_ || !dirty_) {
            return;
        }

        localSnapshot = snapshot_;
        dirty_ = false;
        clearPending_ = false;
        publishedGeneration_ = localSnapshot.generation;
    }

    publishSnapshot(localSnapshot);
}

// Shows what the player is doing.
void DiscordPresence::publishSnapshot(const Snapshot& snapshot) {
    std::shared_ptr<discordpp::Client> client;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        client = client_;
    }

    if (!client) {
        return;
    }

    try {
        discordpp::Activity activity;
        activity.SetType(discordpp::ActivityTypes::Playing);
        activity.SetName("CS:GO Project");

        // Keep the player's persistent stats visible in every normal state.
        const std::string rankAndRating =
            formatRankAndRating(snapshot.stats);

        const std::string stats =
            formatStats(snapshot.stats);

        switch (snapshot.state) {
        case DiscordPresenceState::Launcher:
            activity.SetDetails(rankAndRating);
            activity.SetState(stats);
            break;

        case DiscordPresenceState::Party: {
            activity.SetDetails("In Party • " + rankAndRating);
            activity.SetState(stats);

            if (snapshot.party.valid &&
                snapshot.party.maxSize > 0) {
                discordpp::ActivityParty party;
                party.SetId(
                    snapshot.party.id.empty()
                        ? "csgo-project-party"
                        : snapshot.party.id
                );
                party.SetCurrentSize(
                    std::max(0, snapshot.party.currentSize)
                );
                party.SetMaxSize(
                    std::max(
                        snapshot.party.currentSize,
                        snapshot.party.maxSize
                    )
                );
                activity.SetParty(party);
            }
            break;
        }

        case DiscordPresenceState::Queueing:
            activity.SetDetails(
                "Searching • " +
                trimToDiscordField(snapshot.queueName, 48)
            );
            activity.SetState(rankAndRating);
            break;

        case DiscordPresenceState::InGame: {
            if (snapshot.match.valid &&
                !snapshot.match.map.empty()) {
                std::string details =
                    "Competitive • " +
                    trimToDiscordField(snapshot.match.map, 48);

                if (!snapshot.match.score.empty()) {
                    details += " • " +
                               trimToDiscordField(snapshot.match.score, 24);
                }

                activity.SetDetails(trimToDiscordField(details));
            } else {
                activity.SetDetails("Competitive Match");
            }

            std::string state = stats;

            if (!snapshot.match.round.empty()) {
                state += " • " +
                         trimToDiscordField(snapshot.match.round, 32);
            }

            activity.SetState(trimToDiscordField(state));

            // If the match service supplied a start timestamp, Discord will
            // display a live elapsed timer.
            if (snapshot.match.startedAtUnix > 0) {
                discordpp::ActivityTimestamps timestamps;
                timestamps.SetStart(snapshot.match.startedAtUnix);
                activity.SetTimestamps(timestamps);
            }

            break;
        }

        case DiscordPresenceState::PostMatch: {
            std::string details =
                snapshot.postMatchResult.empty()
                    ? "Match Complete"
                    : trimToDiscordField(snapshot.postMatchResult, 64);

            if (snapshot.postMatchSrDelta != 0) {
                details += " • ";

                if (snapshot.postMatchSrDelta > 0) {
                    details += "+";
                }

                details += std::to_string(snapshot.postMatchSrDelta);
                details += " SR";
            }

            activity.SetDetails(trimToDiscordField(details));
            activity.SetState(rankAndRating);
            break;
        }
        }

        // CS:GO Project branding. Upload these asset keys in the Discord
        // Developer Portal, then change the names here if desired.
        discordpp::ActivityAssets assets;
        assets.SetLargeImage("csgoproject");
        assets.SetLargeText("CS:GO Project");

        if (!snapshot.stats.rank.empty()) {
            assets.SetSmallText(snapshot.stats.rank);
        }

        activity.SetAssets(assets);

        client->UpdateRichPresence(
            activity,
            [this](const discordpp::ClientResult& result) {
                if (!result.Successful()) {
                    // The RPC socket to the local Discord client may not be up
                    // yet (Discord still starting, briefly restarting, asset
                    // key rejected, etc.). This failure arrives via the result
                    // callback, NOT as a thrown exception, so re-arm the dirty
                    // flag to retry on the next tick instead of silently
                    // giving up on a single failed attempt.
                    std::cerr << "[Discord] Rich Presence update failed; "
                                 "will retry.\n";
                    std::lock_guard<std::mutex> lock(mutex_);
                    dirty_ = true;
                }
            }
        );
    } catch (const std::exception& ex) {
        std::cerr << "[Discord] Failed to publish presence: "
                  << ex.what() << '\n';

        std::lock_guard<std::mutex> lock(mutex_);
        dirty_ = true;
    } catch (...) {
        std::cerr << "[Discord] Unknown error while publishing presence.\n";

        std::lock_guard<std::mutex> lock(mutex_);
        dirty_ = true;
    }
}

} // namespace csgoproject
