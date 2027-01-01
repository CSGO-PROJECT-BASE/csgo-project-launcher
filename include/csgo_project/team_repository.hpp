#pragma once
// ---------------------------------------------------------------------------
// TeamRepository: every table the 5v5 team mode owns, and every query against
// them, on its own MariaDB connection.
//
// Its own connection (the EloService pattern) rather than a set of methods on
// InventoryRepository, for two reasons: InventoryRepository already runs to
// ten thousand lines and every one of its calls serialises behind
// InventoryManager::backendMutex_, so a team read would queue behind a 366 KB
// inventory save; and the team tables reference the inventory's tables
// (players, wallet_ledger, admin_whitelist, elo_history) only by id, which is
// exactly the coupling a separate connection can afford.
//
// Schema: the same convention as inventory_repository.cpp -- a list of
// CREATE TABLE IF NOT EXISTS statements run at connect, then a list of
// ALTERs whose failures are logged, not fatal. sql/csgo_project_schema.sql
// mirrors every table for a fresh install, and tools/sql_shape_check.py reads
// this file's DDL against its own INSERTs.
//
// Everything here is the DATABASE HALF: no authorisation, no gate, no
// business rule beyond what a transaction needs to stay consistent. Those
// live in TeamService, which is the only caller.
// ---------------------------------------------------------------------------

#include "csgo_project/database_manager.hpp"
#include "csgo_project/database_settings.hpp"
#include "csgo_project/season.hpp"
#include "csgo_project/team_rewards.hpp"

#include <map>
#include <string>
#include <vector>

namespace cs {

// ---- rows -----------------------------------------------------------------

struct TeamRow {
    unsigned long long teamId = 0;
    std::string name;
    std::string tag;
    std::string logoPath;
    unsigned long long ownerSteamId = 0;
    long long createdAt = 0;
    long long disbandedAt = 0;      // 0 = active
    unsigned long long createdSeasonId = 0;
    long long renamedAt = 0;        // 0 = never renamed
    long long logoUpdatedAt = 0;
    int memberCount = 0;            // filled by list/get helpers that join
    bool disbanded() const { return disbandedAt != 0; }
};

struct TeamMemberRow {
    unsigned long long teamId = 0;
    unsigned long long steamId = 0;
    std::string role;               // owner | manager | member
    long long joinedAt = 0;
    std::string shownName;          // COALESCE(display_name, persona_name)
    long long lastSeenAt = 0;
    long long lastLoginAt = 0;
    int skillRating = 0;            // player_elo.skill_rating (0 = none)
    int placementMatches = 0;
};

struct TeamJoinRequestRow {
    unsigned long long requestId = 0;
    unsigned long long teamId = 0;
    unsigned long long steamId = 0;
    long long createdAt = 0;
    std::string status;             // pending | accepted | declined | cancelled
    std::string shownName;          // requester
    std::string teamName;           // for a player's own list
    std::string teamTag;
};

struct TeamInviteRow {
    unsigned long long inviteId = 0;
    unsigned long long teamId = 0;
    unsigned long long steamId = 0;
    unsigned long long invitedBy = 0;
    long long createdAt = 0;
    long long expiresAt = 0;
    std::string status;             // pending | accepted | declined | cancelled | expired
    std::string shownName;          // invitee
    std::string invitedByName;
    std::string teamName;
    std::string teamTag;
};

struct TeamCooldownRow {
    unsigned long long steamId = 0;
    long long untilAt = 0;
    int rung = 0;                   // which ladder step produced it
    std::string reason;             // left | kicked | admin
    long long setAt = 0;
};

struct PlayerLftRow {
    unsigned long long steamId = 0;
    bool enabled = false;
    std::string note;
    long long updatedAt = 0;
    std::string shownName;
    long long lastLoginAt = 0;
    long long lastSeenAt = 0;
    int skillRating = 0;
    int placementMatches = 0;
    int gamesPlayed = 0;
};

struct TeamSeasonRow {
    unsigned long long seasonId = 0;
    std::string name;
    long long startsAt = 0;
    long long endsAt = 0;
    std::string status;             // upcoming | running | finished
    unsigned long long majorId = 0;
    long long createdAt = 0;
    unsigned long long createdBy = 0;   // 0 = the rollover
    long long updatedAt = 0;
    unsigned long long updatedBy = 0;
};

struct TeamAvailabilityRow {
    int dayOfWeek = 0;              // 0 = Sunday .. 6 = Saturday, UTC
    int startMinute = 0;            // minutes from 00:00 UTC
    int endMinute = 0;              // exclusive
};

struct TeamNotificationRow {
    unsigned long long notificationId = 0;
    unsigned long long steamId = 0;
    std::string kind;
    std::string title;
    std::string detail;
    std::string payload;            // JSON text, free-form per kind
    long long createdAt = 0;
    long long seenAt = 0;
};

struct TeamAdminFlags {
    bool isAdmin = false;           // a row in admin_whitelist at all
    bool spawnItems = false;
    bool banPlayers = false;
    bool manageInvites = false;
    bool moderateReports = false;
    bool creditWallet = false;
};

// ---- matches (step 3) -----------------------------------------------------

struct TeamLobbyRow {
    std::string lobbyId;
    unsigned long long teamAId = 0;
    unsigned long long teamBId = 0;
    long long formedAt = 0;
    std::string source;             // queue | challenge | major
    unsigned long long majorMatchId = 0;
    std::vector<unsigned long long> playersA;
    std::vector<unsigned long long> playersB;
};

// A League match two teams agreed to play at a set date and time
// (25 Oct 2026). One team proposes a time, the other accepts, declines or
// proposes another. Once accepted, the two teams are paired with each other
// when both queue with League from 15 minutes before the time to
// 30 minutes after it.
struct TeamScheduledChallengeRow {
    unsigned long long challengeId = 0;
    unsigned long long fromTeamId = 0;
    unsigned long long toTeamId = 0;
    unsigned long long createdBy = 0;
    long long scheduledAt = 0;
    unsigned long long awaitingTeamId = 0;  // the team that has to answer; 0 once accepted or closed
    std::string status = "pending";         // pending | accepted | declined | withdrawn | called_off | played | missed | expired
    std::string note;
    long long createdAt = 0;
    long long updatedAt = 0;
    int reminded = 0;                       // bit 1: the hour-before reminder, bit 2: "queue now"
    std::string lobbyId;
};

struct TeamMatchRow {
    unsigned long long matchId = 0;
    unsigned long long seasonId = 0;
    unsigned long long teamAId = 0;
    unsigned long long teamBId = 0;
    std::string map;
    int roundsA = 0;
    int roundsB = 0;
    unsigned long long winnerTeamId = 0;   // 0 = tie / no winner
    int pointsDeltaA = 0;
    int pointsDeltaB = 0;
    long long playedAt = 0;
    std::string source;             // queue | challenge | major
    std::string serverMatchId;      // elo_history.match_id ("<lobby>#m<n>")
    std::string lobbyId;
    bool farmed = false;            // scored 0 by the farm cap
    long long voidedAt = 0;
    unsigned long long voidedBy = 0;
    std::string voidReason;
    // Filled by list_matches: the two names/tags for display.
    std::string teamAName, teamATag, teamBName, teamBTag;
};

struct TeamMatchPlayerRow {
    unsigned long long matchId = 0;
    unsigned long long teamId = 0;
    unsigned long long steamId = 0;
    int kills = 0, deaths = 0, headshots = 0, damage = 0, roundsWon = 0, roundsLost = 0;
    bool disconnected = false;
};

struct TeamSeasonPointsRow {
    unsigned long long teamId = 0;
    unsigned long long seasonId = 0;
    long long points = 0;           // raw (may be negative)
    int wins = 0;
    int losses = 0;
    int roundDiff = 0;
    int matchesPlayed = 0;
    long long updatedAt = 0;
    // Joined for the leaderboard.
    std::string name, tag;
    long long createdAt = 0;
    long long disbandedAt = 0;
    int memberCount = 0;
};

struct TeamMapStat {
    std::string map;
    int games = 0;
    int wins = 0;
};

struct TeamPlayerStat {
    unsigned long long steamId = 0;
    int matches = 0;
    int kills = 0, deaths = 0, headshots = 0, damage = 0, rounds = 0;
};

/** What the wipe removed, for the audit line and the panel. */
struct TeamWipeSummary {
    long long teams = 0;
    long long members = 0;
    long long requests = 0;
    long long invites = 0;
    long long seasons = 0;
    long long matches = 0;
    long long majors = 0;
    long long notifications = 0;
};

// ---- the repository -------------------------------------------------------

class TeamRepository {
public:
    TeamRepository() = default;
    TeamRepository(const TeamRepository&) = delete;
    TeamRepository& operator=(const TeamRepository&) = delete;

    void configure(DatabaseSettings settings);
    const DatabaseSettings& settings() const { return settings_; }

    /** Connects and runs the schema once; cheap when already connected. */
    bool ensure_connected(std::string& errorOut);
    bool is_connected() const { return database_.is_connected(); }
    const std::string& last_error() const { return database_.last_error(); }
    DatabaseManager& database() { return database_; }

    // --- config ---------------------------------------------------------
    bool load_config(std::map<std::string, std::string>& valuesOut);
    bool set_config(const std::string& key, const std::string& value, unsigned long long by);

    // --- identity / other tables (read-only, except last_seen) ----------
    bool get_player_auth_token(unsigned long long steamId, std::string& tokenOut);
    bool get_admin_flags(unsigned long long steamId, TeamAdminFlags& flagsOut);
    /** True (bannedOut) when the account or launcher scope is banned right now. */
    bool is_player_banned(unsigned long long steamId, long long now, bool& bannedOut);
    bool player_exists(unsigned long long steamId, bool& existsOut);
    bool get_shown_name(unsigned long long steamId, std::string& nameOut);
    bool get_shown_names(const std::vector<unsigned long long>& steamIds,
                         std::map<unsigned long long, std::string>& namesOut);
    /** Matches the missions definition: elo_history rows with disconnected = 0. */
    bool count_completed_games(unsigned long long steamId, int& gamesOut);
    bool get_last_login(unsigned long long steamId, long long& lastLoginOut);
    void touch_last_seen(unsigned long long steamId, long long now);
    bool audit_admin_action(unsigned long long actorSteamId, const std::string& action,
                            unsigned long long targetSteamId, const std::string& detail);

    // --- teams ----------------------------------------------------------
    /**
     * Creates the team, charges the fee and seats the owner, in ONE
     * transaction. A fee of 0 writes no ledger row. `errorOut` is a sentence
     * for the player when the wallet is short or the name/tag is taken.
     */
    bool create_team(const std::string& name, const std::string& tag,
                     unsigned long long ownerSteamId, unsigned long long seasonId,
                     long long feeCents, long long now, TeamRow& teamOut,
                     long long& balanceAfterOut, std::string& errorOut);
    bool get_team(unsigned long long teamId, TeamRow& teamOut, bool& foundOut);
    bool find_team_by_name(const std::string& name, TeamRow& teamOut, bool& foundOut);
    bool find_team_by_tag(const std::string& tag, TeamRow& teamOut, bool& foundOut);
    bool list_teams(const std::string& search, bool includeDisbanded, int limit,
                    std::vector<TeamRow>& teamsOut);
    bool count_active_teams(long long& countOut);
    /** Rename (and re-tag) inside a transaction that also charges `feeCents`. */
    bool rename_team(unsigned long long teamId, const std::string& name, const std::string& tag,
                     unsigned long long payerSteamId, long long feeCents, long long now,
                     long long& balanceAfterOut, std::string& errorOut);
    bool set_team_logo(unsigned long long teamId, const std::string& logoPath, long long now);
    bool set_team_owner(unsigned long long teamId, unsigned long long newOwner,
                        unsigned long long previousOwner, long long now);
    /** Marks the team disbanded and moves every member to the log (no cooldown). */
    bool disband_team(unsigned long long teamId, long long now, std::string& errorOut);

    // --- logos (team_logos: base64 PNG text, 256 and 64 px) -------------
    bool set_logo(unsigned long long teamId, const std::string& png256Base64, const std::string& png64Base64,
                  unsigned long long by, long long now);
    bool clear_logo(unsigned long long teamId, long long now);
    /** The 256 px logo, or empty when the team has none. */
    bool get_logo(unsigned long long teamId, std::string& png256Base64Out);
    /** 64 px thumbs for a set of teams (absent = no logo). */
    bool get_logo_thumbs(const std::vector<unsigned long long>& teamIds,
                         std::map<unsigned long long, std::string>& thumbsOut);

    // --- other players (reads against the inventory's tables) -----------
    /** Name search over players, shown name first; at most `limit` rows. */
    bool search_players(const std::string& query, int limit,
                        std::vector<std::pair<unsigned long long, std::string>>& playersOut);
    bool get_wallet_balance(unsigned long long steamId, long long& centsOut);

    // --- members --------------------------------------------------------
    bool list_members(unsigned long long teamId, std::vector<TeamMemberRow>& membersOut);
    /** The player's active membership, if any. */
    bool membership_of(unsigned long long steamId, TeamMemberRow& memberOut, bool& foundOut);
    bool count_members(unsigned long long teamId, int& countOut);
    bool count_role(unsigned long long teamId, const std::string& role, int& countOut);
    /**
     * Seats a player: membership row + log row, and cancels every other
     * pending request and invite the player holds, in one transaction.
     */
    bool add_member(unsigned long long teamId, unsigned long long steamId, const std::string& role,
                    long long now, std::string& errorOut);
    /**
     * Removes a player: closes the log row with `reason` (left | kicked |
     * disbanded | admin), and writes the cooldown row when `cooldownUntil`
     * is non-zero -- one transaction.
     */
    bool remove_member(unsigned long long teamId, unsigned long long steamId,
                       const std::string& reason, long long now, long long cooldownUntil,
                       int cooldownRung, std::string& errorOut);
    bool set_member_role(unsigned long long teamId, unsigned long long steamId,
                         const std::string& role);
    /** Log rows for a player, newest first (the cooldown ladder reads these). */
    bool count_leaves_since(unsigned long long steamId, long long since, int& leavesOut);
    bool membership_history(unsigned long long steamId, int limit,
                            std::vector<TeamMemberRow>& rowsOut);

    // --- join requests --------------------------------------------------
    bool create_join_request(unsigned long long teamId, unsigned long long steamId, long long now,
                             unsigned long long& requestIdOut, std::string& errorOut);
    bool list_join_requests_for_team(unsigned long long teamId,
                                     std::vector<TeamJoinRequestRow>& rowsOut);
    bool list_join_requests_for_player(unsigned long long steamId,
                                       std::vector<TeamJoinRequestRow>& rowsOut);
    bool get_join_request(unsigned long long requestId, TeamJoinRequestRow& rowOut, bool& foundOut);
    bool count_pending_requests(unsigned long long steamId, int& countOut);
    bool resolve_join_request(unsigned long long requestId, const std::string& status,
                              unsigned long long resolvedBy, long long now);

    // --- invites --------------------------------------------------------
    bool create_invite(unsigned long long teamId, unsigned long long steamId,
                       unsigned long long invitedBy, long long now, long long expiresAt,
                       unsigned long long& inviteIdOut, std::string& errorOut);
    bool list_invites_for_team(unsigned long long teamId, std::vector<TeamInviteRow>& rowsOut);
    bool list_invites_for_player(unsigned long long steamId, long long now,
                                 std::vector<TeamInviteRow>& rowsOut);
    bool get_invite(unsigned long long inviteId, TeamInviteRow& rowOut, bool& foundOut);
    bool resolve_invite(unsigned long long inviteId, const std::string& status, long long now);
    /** Flips every pending invite past its expiry to 'expired'. */
    bool expire_invites(long long now, int& expiredOut);

    // --- cooldowns ------------------------------------------------------
    bool get_cooldown(unsigned long long steamId, TeamCooldownRow& rowOut, bool& foundOut);
    bool set_cooldown(const TeamCooldownRow& row);
    bool clear_cooldown(unsigned long long steamId);

    // --- looking for a team --------------------------------------------
    bool get_lft(unsigned long long steamId, PlayerLftRow& rowOut);
    bool set_lft(unsigned long long steamId, bool enabled, const std::string& note, long long now);
    /** Every enabled LFT player with the profile columns the Players tab shows. */
    bool list_lft(long long now, std::vector<PlayerLftRow>& rowsOut);
    /** Switches off LFT for players whose last login is older than `cutoff`. */
    bool expire_lft(long long cutoff, long long now, int& expiredOut);

    // --- availability ---------------------------------------------------
    bool get_availability(unsigned long long teamId, std::vector<TeamAvailabilityRow>& rowsOut);
    bool replace_availability(unsigned long long teamId, const std::vector<TeamAvailabilityRow>& rows,
                              unsigned long long setBy, long long now);

    // --- team seasons ---------------------------------------------------
    bool list_seasons(std::vector<TeamSeasonRow>& rowsOut);
    bool get_season(unsigned long long seasonId, TeamSeasonRow& rowOut, bool& foundOut);
    /** The season whose window contains `now` (status running), if any. */
    bool current_season(long long now, TeamSeasonRow& rowOut, bool& foundOut);
    /** The latest season by ends_at, whatever its status. */
    bool latest_season(TeamSeasonRow& rowOut, bool& foundOut);
    bool create_season(const std::string& name, long long startsAt, long long endsAt,
                       const std::string& status, unsigned long long createdBy, long long now,
                       TeamSeasonRow& rowOut, std::string& errorOut);
    bool update_season(unsigned long long seasonId, const std::string& name, long long startsAt,
                       long long endsAt, unsigned long long updatedBy, long long now);
    bool set_season_status(unsigned long long seasonId, const std::string& status,
                           unsigned long long updatedBy, long long now);
    bool set_season_major(unsigned long long seasonId, unsigned long long majorId);

    // ---- the Major (10 Nov 2026) ----------------------------------------
    // One row per season that had a Major, its whole state as JSON (the
    // bracket, the captains' times, each match's time and result), the way
    // the Weekly Cup keeps its cups. The Major's id IS the season's id.
    /** Creates the row; `createdOut` false when the season already has one. */
    /** The normal seasons' stored windows (shop_seasons), from the given number on. */
    bool list_normal_seasons(int fromNumber, std::map<int, SeasonWindow>& windowsOut);
    bool insert_major(unsigned long long seasonId, const std::string& status, const std::string& stateJson,
                      long long now, bool& createdOut);
    bool save_major(unsigned long long seasonId, const std::string& status, const std::string& stateJson,
                    long long now);
    bool get_major(unsigned long long seasonId, std::string& stateJsonOut, std::string& statusOut, bool& foundOut);
    /** Every Major that is not finished or cancelled: (season id, state JSON). */
    bool list_open_majors(std::vector<std::pair<unsigned long long, std::string>>& out);
    /** The newest Major of any status. */
    bool latest_major(unsigned long long& seasonIdOut, std::string& stateJsonOut, bool& foundOut);
    bool delete_season(unsigned long long seasonId, std::string& errorOut);

    // --- notifications --------------------------------------------------
    bool add_notification(unsigned long long steamId, const std::string& kind,
                          const std::string& title, const std::string& detail,
                          const std::string& payload, long long now);
    bool list_notifications(unsigned long long steamId, int limit,
                            std::vector<TeamNotificationRow>& rowsOut);
    bool mark_notifications_seen(unsigned long long steamId, long long now);
    bool prune_notifications(long long cutoff, int& removedOut);

    // --- discord outbox -------------------------------------------------
    bool enqueue_discord(const std::string& kind, const std::string& payload, long long now);

    // --- scheduled challenges (25 Oct 2026) -----------------------------
    bool insert_scheduled_challenge(TeamScheduledChallengeRow& row);
    bool update_scheduled_challenge(const TeamScheduledChallengeRow& row);
    bool get_scheduled_challenge(unsigned long long challengeId, TeamScheduledChallengeRow& rowOut, bool& foundOut);
    /** Every pending or accepted one, oldest time first (the maintenance tick). */
    bool list_open_scheduled_challenges(std::vector<TeamScheduledChallengeRow>& rowsOut);
    /** One team's, open ones and any that closed since `closedSince`, by time. */
    bool list_team_scheduled_challenges(unsigned long long teamId, long long closedSince,
                                        std::vector<TeamScheduledChallengeRow>& rowsOut);

    // --- team matches (step 3) ------------------------------------------
    bool insert_lobby(const TeamLobbyRow& lobby);
    bool get_lobby(const std::string& lobbyId, TeamLobbyRow& lobbyOut, bool& foundOut);
    bool match_exists(const std::string& serverMatchId, bool& existsOut);
    /** Scored (non-farmed, non-voided) matches between two teams since `since`. */
    bool count_pair_matches_since(unsigned long long teamA, unsigned long long teamB, long long since,
                                  int& countOut);
    /** Writes the match and its player lines, then recomputes both teams' season rows. One transaction. */
    bool record_match(TeamMatchRow& match, const std::vector<TeamMatchPlayerRow>& players, std::string& errorOut);
    bool get_match(unsigned long long matchId, TeamMatchRow& matchOut, bool& foundOut);
    /** Marks a match void and recomputes both teams. */
    bool void_match(unsigned long long matchId, unsigned long long by, const std::string& reason, long long now,
                    std::string& errorOut);
    bool add_points_adjustment(unsigned long long teamId, unsigned long long seasonId, long long delta,
                               const std::string& reason, unsigned long long actor, long long now);
    /** team_season_points from team_matches + adjustments. Idempotent. */
    bool recompute_season_points(unsigned long long teamId, unsigned long long seasonId);
    bool get_season_points(unsigned long long teamId, unsigned long long seasonId, TeamSeasonPointsRow& rowOut,
                           bool& foundOut);
    /** Every team with a row for the season, joined with the team. Unordered; the service sorts. */
    bool list_season_points(unsigned long long seasonId, std::vector<TeamSeasonPointsRow>& rowsOut);
    /** A team's matches, newest first; seasonId 0 = every season. */
    bool list_matches(unsigned long long teamId, unsigned long long seasonId, int offset, int limit,
                      std::vector<TeamMatchRow>& rowsOut, int& totalOut);
    bool map_stats(unsigned long long teamId, unsigned long long seasonId, std::vector<TeamMapStat>& statsOut);
    bool player_stats(unsigned long long teamId, unsigned long long seasonId, std::vector<TeamPlayerStat>& statsOut);
    /** Every player line of one match (both sides), for the match page. */
    bool list_match_players(unsigned long long matchId, std::vector<TeamMatchPlayerRow>& rowsOut);
    /** What the same map did to each player's Elo (elo_history by the match's server_match_id). */
    struct EloChange {
        int before = 0, after = 0, delta = 0;
        bool placement = false;
    };
    bool elo_changes_for_match(const std::string& serverMatchId,
                               std::map<unsigned long long, EloChange>& changesOut);
    /** played_at of the team's matches since `since` (for the activity heatmap). */
    bool played_at_since(unsigned long long teamId, long long since, std::vector<long long>& timesOut);
    /** The newest scored match involving any of `steamIds`' teams, if played after `since`. */
    bool latest_match_for_team(unsigned long long teamId, long long since, TeamMatchRow& matchOut, bool& foundOut);

    // --- League rewards (8 Oct 2026) --------------------------
    /** The placements of one table (`league` | `major`), by placement. */
    bool list_reward_tiers(const std::string& kind, std::vector<TeamRewardTier>& tiersOut);
    /** Replaces every row of `kind` with `tiers`, in one transaction. */
    bool replace_reward_tiers(const std::string& kind, const std::vector<TeamRewardTier>& tiers,
                              unsigned long long by, long long now, std::string& errorOut);
    /**
     * INSERT IGNORE, then read back: afterwards `rowInOut` is the STORED row,
     * which on a retry carries the roll and the flags of the first attempt.
     */
    bool claim_reward_grant(TeamRewardGrantRow& rowInOut, bool& insertedOut);
    bool update_reward_grant(const TeamRewardGrantRow& row);
    /** Every ledger row of a season; `kind` empty = both tables. */
    bool list_reward_grants(unsigned long long seasonId, const std::string& kind,
                            std::vector<TeamRewardGrantRow>& rowsOut);

    // --- the wipe -------------------------------------------------------
    /** Empties every team-mode table except team_config. One transaction. */
    bool wipe_all(TeamWipeSummary& summaryOut, std::string& errorOut);

private:
    bool ensure_schema();
    bool debit_wallet_locked(unsigned long long steamId, long long cents, const std::string& reason,
                             const std::string& refKey, unsigned long long actor,
                             const std::string& note, long long now, long long& balanceAfterOut,
                             std::string& errorOut);
    bool read_team_rows(const std::string& sql, const std::vector<DbValue>& params,
                        std::vector<TeamRow>& rowsOut);

    DatabaseSettings settings_;
    DatabaseManager database_;
    bool schemaReady_ = false;
};

/** Lower-cases ASCII; the key the name/tag uniqueness is checked on. */
std::string team_name_key(const std::string& name);

}  // namespace cs
