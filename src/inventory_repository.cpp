// The players', items' and tables' database code: making and moving on the
// tables, and the shared parts. Each feature's reads and writes are in
// src/inventory_repository. What other files may use from here is listed in
// inventory_repository.hpp.

#include "inventory_repository/inventory_repository_internal.hpp"

#include "csgo_project/admin_proof.hpp"
#include "csgo_project/admin_seed.hpp"

namespace cs {

namespace {

const char* const kSchemaStatements[] = {
    // Commends: one click after a match, one per teammate per match. The
    // table sits first only because the list is long; nothing references it.
    "CREATE TABLE IF NOT EXISTS player_commends ("
    " match_id VARCHAR(190) NOT NULL,"
    " from_steam_id BIGINT UNSIGNED NOT NULL,"
    " to_steam_id BIGINT UNSIGNED NOT NULL,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (match_id, from_steam_id, to_steam_id),"
    " KEY ix_player_commends_to (to_steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
    // Referrals: every player's own friend code, and who brought whom in.
    // Both players are paid once the new player has finished five matches.
    // joined_case and invited_case say what each side got; since 20 Dec 2026
    // the cases themselves are in referral_reward_cases.
    // Match recordings the game servers finished. The plugin reports each
    // one (event demo_finished) to the Elo event route; the upload script on
    // the game server copies the file to cloud storage. match_key is the
    // same key elo_history uses ("<match id>#m<map number>"), so a report
    // filed from a scoreboard finds its demo with one lookup.
    "CREATE TABLE IF NOT EXISTS match_demos ("
    " filename VARCHAR(190) NOT NULL,"
    " match_key VARCHAR(190) NOT NULL DEFAULT '',"
    " server_address VARCHAR(64) NOT NULL DEFAULT '',"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (filename),"
    " KEY ix_match_demos_match (match_key)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
    "CREATE TABLE IF NOT EXISTS referral_codes ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " code VARCHAR(16) NOT NULL,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id),"
    " UNIQUE KEY uq_referral_codes_code (code)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
    "CREATE TABLE IF NOT EXISTS referrals ("
    " new_steam_id BIGINT UNSIGNED NOT NULL,"
    " referrer_steam_id BIGINT UNSIGNED NOT NULL,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " rewarded_at BIGINT NOT NULL DEFAULT 0,"
    " via_code VARCHAR(16) NOT NULL DEFAULT '',"
    " joined_case VARCHAR(190) NOT NULL DEFAULT '',"
    " invited_case VARCHAR(190) NOT NULL DEFAULT '',"
    " PRIMARY KEY (new_steam_id),"
    " KEY ix_referrals_referrer (referrer_steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
    // The reward of one used code (20 Dec 2026, referral_rewards.hpp): what was
    // decided and how far handing it out has come. outcome is 'paying', 'paid'
    // or 'refused' (then refused_why says why). money_ref and each case's
    // case_uid are made before anything is handed out, so nothing is paid
    // twice. Rows of rewards paid before that day do not exist.
    "CREATE TABLE IF NOT EXISTS referral_rewards ("
    " new_steam_id BIGINT UNSIGNED NOT NULL,"
    " inviter_steam_id BIGINT UNSIGNED NOT NULL,"
    " outcome VARCHAR(16) NOT NULL DEFAULT 'paying',"
    " refused_why VARCHAR(32) NOT NULL DEFAULT '',"
    " creator TINYINT(1) NOT NULL DEFAULT 0,"
    " creator_cents BIGINT NOT NULL DEFAULT 0,"
    " money_ref VARCHAR(48) NOT NULL DEFAULT '',"
    " money_paid TINYINT(1) NOT NULL DEFAULT 0,"
    " decided_at BIGINT NOT NULL DEFAULT 0,"
    " paid_at BIGINT NOT NULL DEFAULT 0,"
    " taken_at BIGINT NOT NULL DEFAULT 0,"
    " taken_ban_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " PRIMARY KEY (new_steam_id),"
    " KEY ix_referral_rewards_inviter (inviter_steam_id, paid_at),"
    " KEY ix_referral_rewards_outcome (outcome)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
    "CREATE TABLE IF NOT EXISTS referral_reward_cases ("
    " new_steam_id BIGINT UNSIGNED NOT NULL,"
    " side VARCHAR(8) NOT NULL COMMENT 'joined or invited',"
    " position INT NOT NULL,"
    " receiver_steam_id BIGINT UNSIGNED NOT NULL,"
    " case_name VARCHAR(190) NOT NULL,"
    " case_uid VARCHAR(32) NOT NULL,"
    " item_id BIGINT NOT NULL DEFAULT 0,"
    " state TINYINT NOT NULL DEFAULT 0 COMMENT '0 waiting, 1 given, 2 as money, 3 taken back, 4 gone',"
    " PRIMARY KEY (new_steam_id, side, position),"
    " UNIQUE KEY uq_referral_reward_cases_uid (case_uid)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
    "CREATE TABLE IF NOT EXISTS referral_alerts ("
    " alert_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " ref VARCHAR(64) NOT NULL,"
    " kind VARCHAR(16) NOT NULL,"
    " inviter_steam_id BIGINT UNSIGNED NOT NULL,"
    " new_steam_id BIGINT UNSIGNED NOT NULL,"
    " creator TINYINT(1) NOT NULL DEFAULT 0,"
    " paid_count INT NOT NULL DEFAULT 0,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (alert_id),"
    " UNIQUE KEY uq_referral_alerts_ref (ref)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
    // Creator codes: a custom friend code (for example FOXIE) that staff make
    // for a video maker's account. It works exactly like a friend code, and
    // referrals.via_code records which one was used so each can be counted.
    "CREATE TABLE IF NOT EXISTS creator_codes ("
    " code VARCHAR(16) NOT NULL,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " label VARCHAR(64) NOT NULL DEFAULT '',"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " created_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " PRIMARY KEY (code),"
    " KEY ix_creator_codes_owner (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
    "CREATE TABLE IF NOT EXISTS players ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " persona_name VARCHAR(128) NOT NULL DEFAULT '',"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " last_login_at BIGINT NOT NULL DEFAULT 0,"
    " last_seen_at BIGINT NOT NULL DEFAULT 0,"
    " inventory_version INT NOT NULL DEFAULT 0,"
    " wallet_credits INT NOT NULL DEFAULT 2500,"
    " wallet_balance_cents BIGINT NOT NULL DEFAULT 2500,"
    " auth_token VARCHAR(64) NOT NULL DEFAULT '',"
    // The profile blurb. Public to anyone who can open the profile; empty is
    // the normal state and means "none written", not "unknown".
    " bio VARCHAR(240) NOT NULL DEFAULT '',"
    " socials VARCHAR(600) NOT NULL DEFAULT '',"
    // The name the player CHOSE, shown everywhere in place of the Steam
    // persona while it is non-empty. persona_name keeps following Steam.
    " display_name VARCHAR(48) NOT NULL DEFAULT '',"
    " display_name_changed_at BIGINT NOT NULL DEFAULT 0,"
    // Where the player's Steam picture is, as the host heard it from Steam
    // (steam_pictures.hpp). Only the address. The website reads it.
    " steam_avatar_url VARCHAR(190) NOT NULL DEFAULT '',"
    " steam_avatar_checked_at BIGINT NOT NULL DEFAULT 0,"
    // Who may send this player a trade offer: 0 anyone, 1 friends only,
    // 2 nobody. Enforced by create_trade and honoured by the Looking-for
    // matcher; blocks apply on top of it.
    " offers_from TINYINT NOT NULL DEFAULT 0,"
    // Whether the Looking-for tab also shows who is looking for THIS
    // player's items. Opt-in: nobody is listed as an owner until they say so.
    " wants_reverse_view TINYINT(1) NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Steam names a player used before (20 Dec 2026), so a moderator who only
    // knows the old one still finds them. Written when a player signs in with
    // a Steam name different from the stored one (upsert_player). The launcher
    // names they paid to change are in wallet_ledger already.
    "CREATE TABLE IF NOT EXISTS player_earlier_names ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " name VARCHAR(128) NOT NULL,"
    " last_used_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id, name)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Migrations for databases created before these columns existed.
    "ALTER TABLE players ADD COLUMN IF NOT EXISTS auth_token VARCHAR(64) NOT NULL DEFAULT ''",
    "ALTER TABLE players ADD COLUMN IF NOT EXISTS wallet_credits INT NOT NULL DEFAULT 2500",
    "ALTER TABLE players ADD COLUMN IF NOT EXISTS last_seen_at BIGINT NOT NULL DEFAULT 0",

    "CREATE TABLE IF NOT EXISTS item_definitions ("
    " definition_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " display_name VARCHAR(190) NOT NULL,"
    " def_index INT NOT NULL DEFAULT 0,"
    " paint_kit INT NOT NULL DEFAULT 0,"
    " rarity TINYINT NOT NULL DEFAULT 0,"
    " item_type TINYINT NOT NULL DEFAULT 0,"
    " collection_name VARCHAR(190) NOT NULL DEFAULT '',"
    " model_path VARCHAR(255) NOT NULL DEFAULT '',"
    " icon_path VARCHAR(255) NOT NULL DEFAULT '',"
    " PRIMARY KEY (definition_id),"
    " UNIQUE KEY uq_item_definitions_name (display_name),"
    " KEY ix_item_definitions_def_paint (def_index, paint_kit)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS item_instances ("
    " item_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " definition_id BIGINT UNSIGNED NOT NULL,"
    " owner_steam_id BIGINT UNSIGNED NOT NULL,"
    " float_value DOUBLE NOT NULL DEFAULT 0,"
    " paint_seed INT NOT NULL DEFAULT 0,"
    " paint_kit_override INT NOT NULL DEFAULT 0,"
    " stattrak_count INT NOT NULL DEFAULT -1,"
    " nametag VARCHAR(64) DEFAULT NULL,"
    " souvenir TINYINT(1) NOT NULL DEFAULT 0,"
    " tournament_event_id INT NOT NULL DEFAULT 0,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " trade_lock_until BIGINT NOT NULL DEFAULT 0,"
    " origin VARCHAR(32) NOT NULL DEFAULT 'unknown',"
    " deleted TINYINT(1) NOT NULL DEFAULT 0,"
    " PRIMARY KEY (item_id),"
    " KEY ix_item_instances_owner (owner_steam_id, deleted),"
    " KEY ix_item_instances_definition (definition_id),"
    " CONSTRAINT fk_instances_definition FOREIGN KEY (definition_id) REFERENCES item_definitions (definition_id),"
    " CONSTRAINT fk_instances_owner FOREIGN KEY (owner_steam_id) REFERENCES players (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Idempotency key for launcher saves. A save whose response never reaches
    // the launcher (host dropout) leaves the item at dbItemId == 0 locally
    // while the row is already committed here; without a stable client-side
    // identity the next push inserts the same item again. The unique index
    // makes that impossible — NULL is allowed many times over, so rows created
    // before this column (and server-side grants) are unaffected.
    "ALTER TABLE item_instances ADD COLUMN IF NOT EXISTS client_uid VARCHAR(32) DEFAULT NULL",

    // C2: the csgo_gc file key. Losing it on a DB round-trip re-keyed the item
    // in inventory.txt and was the fuel pump of the duplication loop.
    "ALTER TABLE item_instances ADD COLUMN IF NOT EXISTS gc_item_id BIGINT UNSIGNED NOT NULL DEFAULT 0",
    // M23 (2026-09-06): the player's padlock, on the ROW. It lived only in
    // the launcher's TSV, so a lost-and-restored item came back unlocked and
    // the next Clear Inventory took it. The row keeps it through a soft
    // delete, so a restore brings the lock back with the item.
    "ALTER TABLE item_instances ADD COLUMN IF NOT EXISTS locked TINYINT(1) NOT NULL DEFAULT 0",
    "CREATE UNIQUE INDEX IF NOT EXISTS uq_item_instances_client_uid ON item_instances (client_uid)",

    "CREATE TABLE IF NOT EXISTS storage_units ("
    " storage_unit_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " owner_steam_id BIGINT UNSIGNED NOT NULL,"
    " unit_name VARCHAR(64) NOT NULL DEFAULT 'Storage Unit',"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " casket_item_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " PRIMARY KEY (storage_unit_id),"
    " KEY ix_storage_units_owner (owner_steam_id),"
    " KEY ix_storage_units_casket (casket_item_id),"
    " CONSTRAINT fk_storage_units_owner FOREIGN KEY (owner_steam_id) REFERENCES players (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Migration for databases created before the casket link existed.
    "ALTER TABLE storage_units ADD COLUMN IF NOT EXISTS casket_item_id BIGINT UNSIGNED NOT NULL DEFAULT 0",

    "CREATE TABLE IF NOT EXISTS inventories ("
    " entry_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " item_id BIGINT UNSIGNED NOT NULL,"
    " position INT NOT NULL DEFAULT 0,"
    " storage_unit_id BIGINT UNSIGNED DEFAULT NULL,"
    " PRIMARY KEY (entry_id),"
    " UNIQUE KEY uq_inventories_item (item_id),"
    " KEY ix_inventories_owner (steam_id),"
    " KEY ix_inventories_storage (storage_unit_id),"
    " CONSTRAINT fk_inventories_owner FOREIGN KEY (steam_id) REFERENCES players (steam_id),"
    " CONSTRAINT fk_inventories_item FOREIGN KEY (item_id) REFERENCES item_instances (item_id) ON DELETE CASCADE,"
    " CONSTRAINT fk_inventories_storage FOREIGN KEY (storage_unit_id) REFERENCES storage_units (storage_unit_id) ON DELETE SET NULL"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS item_stickers ("
    " item_id BIGINT UNSIGNED NOT NULL,"
    " slot TINYINT NOT NULL,"
    " sticker_def INT NOT NULL,"
    " wear FLOAT NOT NULL DEFAULT 0,"
    " rotation FLOAT NOT NULL DEFAULT 0,"
    " offset_x FLOAT NOT NULL DEFAULT 0,"
    " offset_y FLOAT NOT NULL DEFAULT 0,"
    " scale FLOAT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (item_id, slot),"
    " CONSTRAINT fk_item_stickers_item FOREIGN KEY (item_id) REFERENCES item_instances (item_id) ON DELETE CASCADE"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS player_loadouts ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " team TINYINT NOT NULL,"
    " slot_name VARCHAR(48) NOT NULL,"
    " item_id BIGINT UNSIGNED NOT NULL,"
    " PRIMARY KEY (steam_id, team, slot_name),"
    " KEY ix_player_loadouts_item (item_id),"
    " CONSTRAINT fk_loadouts_owner FOREIGN KEY (steam_id) REFERENCES players (steam_id),"
    " CONSTRAINT fk_loadouts_item FOREIGN KEY (item_id) REFERENCES item_instances (item_id) ON DELETE CASCADE"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // csgo_gc default_equips: "equip the stock item of definition X in slot Y"
    // (e.g. M4A1-S over M4A4). No item instance involved.
    "CREATE TABLE IF NOT EXISTS player_default_equips ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " item_definition INT NOT NULL,"
    " class_id TINYINT NOT NULL,"
    " slot_id INT NOT NULL,"
    " PRIMARY KEY (steam_id, class_id, slot_id),"
    " CONSTRAINT fk_default_equips_owner FOREIGN KEY (steam_id) REFERENCES players (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // 30 Nov 2026: three loadouts to switch between (loadout_sets.hpp). One
    // row per loadout a player has used. The loadout that is on lives in
    // player_loadouts / player_default_equips as before; a row here holds the
    // text of a loadout that is off ("team:slot:item id" pieces, and
    // "definition:team:slot" pieces for the stock weapon choices).
    //
    // No link to item_instances on purpose: the text names items by id and an
    // id that has gone is skipped when the loadout is put on, so deleting an
    // item never has to look in here.
    //
    // Sizes: an item piece is at most 1 + 1 + 3 + 1 + 19 + 1 = 26 characters
    // and there are at most 200, so 5,200 fits in 6,000; a stock weapon piece
    // is at most 6 + 1 + 1 + 1 + 3 + 1 = 13 and there are at most 60, so 780
    // fits in 1,200. A real full loadout is about 1,000 characters.
    //
    // pending_apply = 1 means the host has switched to this loadout but the
    // launcher has not yet said it put it on (its answer may have been lost on
    // the way), so what is equipped is not this loadout yet and must not be
    // saved over any other one.
    "CREATE TABLE IF NOT EXISTS player_loadout_sets ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " set_no TINYINT NOT NULL,"
    " is_active TINYINT NOT NULL DEFAULT 0,"
    " pending_apply TINYINT NOT NULL DEFAULT 0,"
    " equips VARCHAR(6000) NOT NULL DEFAULT '',"
    " default_equips VARCHAR(1200) NOT NULL DEFAULT '',"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    // used = 0: the row only exists because the player named a loadout they
    // have never switched to, so it still starts as a copy of what is on.
    " used TINYINT NOT NULL DEFAULT 1,"
    // The player's own name for the loadout (up to 24 characters; only they
    // see it). Empty means not named.
    " name VARCHAR(32) NOT NULL DEFAULT '',"
    " PRIMARY KEY (steam_id, set_no)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // G4: player_stats intentionally not created — stats live in the launcher TSV
    // only and no code ever wrote that table. Existing hosts keep their (empty)
    // copy; drop it manually if desired.

    "CREATE TABLE IF NOT EXISTS friends ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " friend_steam_id BIGINT UNSIGNED NOT NULL,"
    " status TINYINT NOT NULL DEFAULT 0,"
    " added_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id, friend_steam_id),"
    " CONSTRAINT fk_friends_owner FOREIGN KEY (steam_id) REFERENCES players (steam_id),"
    " CONSTRAINT fk_friends_friend FOREIGN KEY (friend_steam_id) REFERENCES players (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS trade_history ("
    " trade_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " player_a BIGINT UNSIGNED NOT NULL,"
    " player_b BIGINT UNSIGNED NOT NULL,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " resolved_at BIGINT NOT NULL DEFAULT 0,"
    " status TINYINT NOT NULL DEFAULT 0,"
    // Money in the offer. A FIELD, not a trade_items row: cash has no
    // instance, no owner history and no artwork, and giving it a fake item_id
    // would put a non-item into the table whose job is to name real ones.
    " player_a_cents BIGINT NOT NULL DEFAULT 0,"
    " player_b_cents BIGINT NOT NULL DEFAULT 0,"
    // Why a trade stopped, when nobody stopped it: a unit trade cancels
    // ITSELF when the unit's contents change under it (see
    // trade_unit_contents). '' for every trade a person resolved.
    " cancel_reason VARCHAR(96) NOT NULL DEFAULT '',"
    // When a pending offer stops being one (status 4 = expired). 0 only on a
    // row written before the column existed; ensure_schema backfills those.
    " expires_at BIGINT NOT NULL DEFAULT 0,"
    // Up to 200 characters the sender attached to the offer.
    " note VARCHAR(200) NOT NULL DEFAULT '',"
    // The offer this one answered (status 5 = countered on that row), or 0.
    " counter_of_trade_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " PRIMARY KEY (trade_id),"
    " KEY ix_trade_history_a (player_a),"
    " KEY ix_trade_history_b (player_b),"
    " CONSTRAINT fk_trade_history_a FOREIGN KEY (player_a) REFERENCES players (steam_id),"
    " CONSTRAINT fk_trade_history_b FOREIGN KEY (player_b) REFERENCES players (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Migration for databases created before resolved_at existed.
    "ALTER TABLE trade_history ADD COLUMN IF NOT EXISTS resolved_at BIGINT NOT NULL DEFAULT 0",

    // Trades overhaul (2026-09-14). One row per DIRECTION a block was
    // created in; "blocked either way" is an EXISTS on either ordering. Not
    // built on friends.status 2, which the schema reserved and nothing ever
    // used: a friends row is one row per pair with request semantics, and a
    // block has to outlive an unfriend.
    "CREATE TABLE IF NOT EXISTS player_blocks ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " blocked_steam_id BIGINT UNSIGNED NOT NULL,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id, blocked_steam_id),"
    " KEY ix_player_blocks_blocked (blocked_steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // The Looking-for board: a skin a player wants, as a definition (the
    // display name is UNIQUE on item_definitions, which is what they search
    // by) plus the float bounds of the wear buckets they ticked and a
    // StatTrak choice. Capped per player in add_want.
    "CREATE TABLE IF NOT EXISTS trade_wants ("
    " want_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " definition_id BIGINT UNSIGNED NOT NULL,"
    " wear_min DOUBLE NOT NULL DEFAULT 0,"
    " wear_max DOUBLE NOT NULL DEFAULT 1,"
    " stattrak TINYINT NOT NULL DEFAULT -1,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (want_id),"
    " KEY ix_trade_wants_owner (steam_id),"
    " KEY ix_trade_wants_definition (definition_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Items a player wants no offers for. Keyed by OWNER on purpose: when
    // the item changes hands the row is stale and every reader joins it to
    // the live owner, so it simply stops matching; accept_trade deletes the
    // rows for the items it moved.
    "CREATE TABLE IF NOT EXISTS trade_no_offers ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " item_id BIGINT UNSIGNED NOT NULL,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id, item_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS trade_items ("
    " trade_id BIGINT UNSIGNED NOT NULL,"
    " item_id BIGINT UNSIGNED NOT NULL,"
    " original_owner BIGINT UNSIGNED NOT NULL,"
    " new_owner BIGINT UNSIGNED NOT NULL,"
    " PRIMARY KEY (trade_id, item_id),"
    " KEY ix_trade_items_item (item_id),"
    " CONSTRAINT fk_trade_items_trade FOREIGN KEY (trade_id) REFERENCES trade_history (trade_id) ON DELETE CASCADE,"
    " CONSTRAINT fk_trade_items_item FOREIGN KEY (item_id) REFERENCES item_instances (item_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // What a storage unit HELD when it was offered. A unit in a trade travels
    // with its contents, and the receiver accepts what they were shown -- so
    // the offer records the contents at that instant, and accept_trade
    // compares the live contents against this. A difference cancels the
    // trade (owner's decision: cancel, not refuse). unit_item_id is the
    // unit's own item_id, the same id trade_items names for it; a row here
    // is never a trade_items row of its own.
    "CREATE TABLE IF NOT EXISTS trade_unit_contents ("
    " trade_id BIGINT UNSIGNED NOT NULL,"
    " unit_item_id BIGINT UNSIGNED NOT NULL,"
    " item_id BIGINT UNSIGNED NOT NULL,"
    " PRIMARY KEY (trade_id, item_id),"
    " KEY ix_trade_unit_contents_unit (unit_item_id),"
    " CONSTRAINT fk_trade_unit_contents_trade FOREIGN KEY (trade_id) REFERENCES trade_history (trade_id) ON DELETE CASCADE,"
    " CONSTRAINT fk_trade_unit_contents_unit FOREIGN KEY (unit_item_id) REFERENCES item_instances (item_id),"
    " CONSTRAINT fk_trade_unit_contents_item FOREIGN KEY (item_id) REFERENCES item_instances (item_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // G4: market_listings / market_sales intentionally not created — no market
    // exists and nothing reads or writes them. Existing hosts keep their (empty)
    // copies; drop them manually if desired.

    "CREATE TABLE IF NOT EXISTS ownership_history ("
    " history_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " item_id BIGINT UNSIGNED NOT NULL,"
    " previous_owner BIGINT UNSIGNED DEFAULT NULL,"
    " new_owner BIGINT UNSIGNED NOT NULL,"
    " changed_at BIGINT NOT NULL DEFAULT 0,"
    " reason VARCHAR(32) NOT NULL DEFAULT 'unknown',"
    " PRIMARY KEY (history_id),"
    " KEY ix_ownership_history_item (item_id),"
    " KEY ix_ownership_history_owner (new_owner),"
    " CONSTRAINT fk_ownership_history_item FOREIGN KEY (item_id) REFERENCES item_instances (item_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Skill rating (EloService). Deliberately no FK to players: rows arrive
    // from game-server match reports, which must never fail on a Steam id
    // the launcher has not registered (yet).
    "CREATE TABLE IF NOT EXISTS player_elo ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " skill_rating INT NOT NULL DEFAULT 1000,"
    " placement_matches_played INT NOT NULL DEFAULT 0,"
    " last_updated BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // The Wingman skill rating (added 24 Sep 2026). The same shape and rules
    // as player_elo -- same starting rating, same ten placements, same
    // calculation -- kept in its own table so a Wingman map never moves the
    // competitive rating and the two ladders stay apart.
    "CREATE TABLE IF NOT EXISTS player_elo_wingman ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " skill_rating INT NOT NULL DEFAULT 1000,"
    " placement_matches_played INT NOT NULL DEFAULT 0,"
    " last_updated BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Append-only per-map Elo audit trail: rows are only ever INSERTed, and
    // the (match_id, steam_id) key is the duplicate-report idempotency guard.
    "CREATE TABLE IF NOT EXISTS elo_history ("
    " match_id VARCHAR(190) NOT NULL,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " elo_before INT NOT NULL,"
    " elo_after INT NOT NULL,"
    " elo_delta INT NOT NULL,"
    " kills INT NOT NULL DEFAULT 0,"
    " deaths INT NOT NULL DEFAULT 0,"
    " headshots INT NOT NULL DEFAULT 0,"
    " damage INT NOT NULL DEFAULT 0,"
    " rounds_won INT NOT NULL DEFAULT 0,"
    " rounds_lost INT NOT NULL DEFAULT 0,"
    " disconnected TINYINT(1) NOT NULL DEFAULT 0,"
    " was_placement_match TINYINT(1) NOT NULL DEFAULT 0,"
    " timestamp BIGINT NOT NULL DEFAULT 0,"
    " map_name VARCHAR(64) NOT NULL DEFAULT '',"
    " mvps INT NOT NULL DEFAULT 0,"
    " mode VARCHAR(16) NOT NULL DEFAULT 'competitive',"
    " PRIMARY KEY (match_id, steam_id),"
    " KEY ix_elo_history_player (steam_id, timestamp)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Server-side admin whitelist: the ONLY source of admin authority. Every
    // privileged service request re-reads the sender's row — launcher builds,
    // config tokens and client-reported roles are never trusted.
    "CREATE TABLE IF NOT EXISTS admin_whitelist ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " can_spawn_items TINYINT(1) NOT NULL DEFAULT 0,"
    " can_ban_players TINYINT(1) NOT NULL DEFAULT 0,"
    " can_manage_invites TINYINT(1) NOT NULL DEFAULT 0,"
    " can_moderate_reports TINYINT(1) NOT NULL DEFAULT 0,"
    " can_credit_wallet TINYINT(1) NOT NULL DEFAULT 0,"
    " odds_boost TINYINT(1) NOT NULL DEFAULT 1,"
    " added_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " added_at BIGINT NOT NULL DEFAULT 0,"
    " note VARCHAR(128) NOT NULL DEFAULT '',"
    " PRIMARY KEY (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Append-only audit trail for every privileged action. Rows are only ever
    // INSERTed by the code; disputes and abuse investigations depend on it.
    "CREATE TABLE IF NOT EXISTS admin_audit_log ("
    " audit_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " actor_steam_id BIGINT UNSIGNED NOT NULL,"
    " action VARCHAR(32) NOT NULL,"
    " target_steam_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " detail VARCHAR(1024) NOT NULL DEFAULT '',"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (audit_id),"
    " KEY ix_admin_audit_actor (actor_steam_id, created_at),"
    " KEY ix_admin_audit_target (target_steam_id, created_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Bans. Active = lifted_at 0 AND (expires_at 0 OR expires_at > now).
    // Rows are never deleted; unban sets lifted_at/lifted_by.
    "CREATE TABLE IF NOT EXISTS player_bans ("
    " ban_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " reason VARCHAR(255) NOT NULL DEFAULT '',"
    " scope VARCHAR(16) NOT NULL DEFAULT 'all',"
    " banned_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " expires_at BIGINT NOT NULL DEFAULT 0,"
    " lifted_at BIGINT NOT NULL DEFAULT 0,"
    " lifted_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " PRIMARY KEY (ban_id),"
    " KEY ix_player_bans_steam (steam_id, lifted_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // The Discord account each player linked (11 Nov 2026). The Discord bot
    // keeps the link; the host saves what the bot tells it, so a ban can be
    // matched to the right Discord account even if the bot's record is wrong
    // or gone. A row is never deleted: an unlink sets unlinked_at and keeps
    // the id. Not UNIQUE on discord_user_id, so the old row of a Discord
    // account that moved to another Steam account is kept for the same reason.
    // (sql/csgo_project_schema.sql has always described this table; the
    // host only creates it from 11 Nov 2026, and the ALTERs below bring an
    // older copy of it up to date.)
    "CREATE TABLE IF NOT EXISTS player_discord ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " discord_user_id BIGINT UNSIGNED NOT NULL,"
    " discord_username VARCHAR(64) NOT NULL DEFAULT '',"
    " discord_global_name VARCHAR(64) NOT NULL DEFAULT '',"
    " linked_at BIGINT NOT NULL DEFAULT 0,"
    " guild_nickname_synced_at BIGINT NOT NULL DEFAULT 0,"
    " last_confirmed_at BIGINT NOT NULL DEFAULT 0,"
    " unlinked_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id),"
    " KEY ix_player_discord_user (discord_user_id),"
    " CONSTRAINT fk_player_discord_owner FOREIGN KEY (steam_id) REFERENCES players (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Invitation codes (single-use by default; max_uses set at generation).
    //
    // expires_at is the idle deadline: a code dies a week after the last thing
    // that happened to it, which is its creation until somebody redeems it and
    // each redemption thereafter. 0 means no deadline, which is what every row
    // written before this column existed carries.
    "CREATE TABLE IF NOT EXISTS invite_codes ("
    " code VARCHAR(32) NOT NULL,"
    " created_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " max_uses INT NOT NULL DEFAULT 1,"
    " use_count INT NOT NULL DEFAULT 0,"
    " revoked_at BIGINT NOT NULL DEFAULT 0,"
    " expires_at BIGINT NOT NULL DEFAULT 0,"
    " for_steam_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " PRIMARY KEY (code)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Who consumed which code, when. One redemption per steam id (an account
    // is only ever created once). No FK to players: the redemption is written
    // BEFORE the player row exists.
    "CREATE TABLE IF NOT EXISTS invite_redemptions ("
    " redemption_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " code VARCHAR(32) NOT NULL,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " redeemed_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (redemption_id),"
    " UNIQUE KEY uq_invite_redemptions_steam (steam_id),"
    " KEY ix_invite_redemptions_code (code)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // 22 Dec 2026: where a new player's Discord check is up to, as the bot last
    // told the host (POST /v1/invites/for-player with a "state"), for the
    // launcher's sign-up screen. One row a Steam account. state is checking,
    // staff, fix or denied; retry_at is when a denied player may try again
    // (0 = not said). The row goes when the bot makes their code.
    "CREATE TABLE IF NOT EXISTS invite_check_state ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " state VARCHAR(16) NOT NULL DEFAULT '',"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " retry_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // 22 Dec 2026: players whose code came from the website's check instead of
    // Discord (Discord is blocked in Russia). The bot marks them when it asks
    // for their code (POST /v1/invites/for-player with "via": "web"). They may
    // skip the launcher's Discord link step. Decided by how they verified,
    // never by country or by anything the launcher says.
    "CREATE TABLE IF NOT EXISTS invite_web_verified ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " verified_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // 23 Dec 2026: the codes the bot asked for through the website's check
    // ("via": "web"). Only these can later prove the website mark
    // (POST /v1/bot/web-verified), never a code that came from Discord.
    "CREATE TABLE IF NOT EXISTS invite_web_codes ("
    " code VARCHAR(32) NOT NULL,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " made_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (code)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Player reports (backend-backed; replaces the old local demo reports).
    "CREATE TABLE IF NOT EXISTS player_reports ("
    " report_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " reporter_steam_id BIGINT UNSIGNED NOT NULL,"
    " subject_steam_id BIGINT UNSIGNED NOT NULL,"
    " reason VARCHAR(512) NOT NULL DEFAULT '',"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " resolved_at BIGINT NOT NULL DEFAULT 0,"
    " resolved_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " match_id VARCHAR(190) NOT NULL DEFAULT '',"
    " ref VARCHAR(64) CHARACTER SET ascii COLLATE ascii_bin DEFAULT NULL,"
    " PRIMARY KEY (report_id),"
    " UNIQUE KEY uq_player_reports_ref (ref),"
    " KEY ix_player_reports_open (resolved_at, created_at),"
    " KEY ix_player_reports_subject (subject_steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Chat messages for abusive chat reports (9 Dec 2026, report_chat.hpp):
    // what players typed in game and in the veto lobby, kept 7 days, and the
    // copy a chat report keeps of the reported player's last messages.
    report_chat::kChatTableSql,
    report_chat::kReportChatTableSql,

    // Season windows. Derived from the calendar by cs::season_for(), written
    // here so season-scoped rows (the shop rotation today, rank rewards later)
    // have a key to hang off and so a past season stays answerable.
    // `overridden` is the whole of "derived until somebody decides otherwise":
    // 0 means this row records what the calendar said and ensure_season keeps
    // re-asserting it; 1 means an admin moved it and the arithmetic must never
    // write over it again.
    "CREATE TABLE IF NOT EXISTS shop_seasons ("
    " season_number INT NOT NULL,"
    " starts_at BIGINT NOT NULL DEFAULT 0,"
    " ends_at BIGINT NOT NULL DEFAULT 0,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " overridden TINYINT(1) NOT NULL DEFAULT 0,"
    " updated_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    // Empty = derive the name from the number, which is what it has always
    // done and what every row written before this column means.
    " display_name VARCHAR(64) NOT NULL DEFAULT \'\',"
    " PRIMARY KEY (season_number)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // What the shop stocks, per season. No rows for a season means "not
    // stocked", and the launcher falls back to its built-in shelf -- which is
    // what every season before this table existed did. (Since 6 Nov 2026 the
    // shop stocks every priced container and reads neither this table nor
    // the per-player `player_shop` one that the 22 Oct refresh tokens added;
    // player_shop is no longer created or read, and may be dropped by hand.)
    "CREATE TABLE IF NOT EXISTS shop_rotation ("
    " season_number INT NOT NULL,"
    " kind VARCHAR(16) NOT NULL,"
    " slot INT NOT NULL DEFAULT 0,"
    " item_name VARCHAR(255) NOT NULL,"
    " price INT NOT NULL DEFAULT 0,"
    " price_offset_percent INT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (season_number, kind, slot)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Flash rounds. stock_sold is a count across EVERY player on this backend:
    // the scarcity is global, which is why it lives in one row on the host and
    // is claimed under a row lock rather than counted anywhere else.
    "CREATE TABLE IF NOT EXISTS shop_flash_rounds ("
    " flash_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " season_number INT NOT NULL DEFAULT 0,"
    " item_name VARCHAR(255) NOT NULL,"
    " price INT NOT NULL DEFAULT 0,"
    " price_offset_percent INT NOT NULL DEFAULT 0,"
    " stock_total INT NOT NULL DEFAULT 0,"
    " stock_sold INT NOT NULL DEFAULT 0,"
    " starts_at BIGINT NOT NULL DEFAULT 0,"
    " ends_at BIGINT NOT NULL DEFAULT 0,"
    " created_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " cancelled_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (flash_id),"
    " KEY ix_shop_flash_window (cancelled_at, starts_at, ends_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Who took which unit, and when. Not what enforces the cap -- stock_sold
    // does, under the lock -- but the record that says who the cap went to,
    // which is the question asked the moment a round sells out in nine seconds.
    "CREATE TABLE IF NOT EXISTS shop_flash_purchases ("
    " purchase_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " flash_id BIGINT UNSIGNED NOT NULL,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " bought_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (purchase_id),"
    " KEY ix_shop_flash_purchases_round (flash_id, bought_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // ---------------------------------------------------------------------
    // End-of-season rank rewards (schema sections 27-30) and the wallet
    // ledger (31). See sql/csgo_project_schema.sql for the long form of
    // why each of these exists; the short form is that the season boundary is
    // OBSERVED rather than scheduled, so the rollover has to be lazy and
    // idempotent, and every guarantee that makes that safe is a key here.
    // ---------------------------------------------------------------------

    // THE POLICY: what a tier is worth right now. Keyed by the tier string,
    // because tiers are derived on read and never stored as an id.
    "CREATE TABLE IF NOT EXISTS season_reward_tiers ("
    " tier VARCHAR(8) NOT NULL,"
    " expensive_cases INT NOT NULL DEFAULT 0,"
    " medium_cases INT NOT NULL DEFAULT 0,"
    " cheap_cases INT NOT NULL DEFAULT 0,"
    " money_cents BIGINT NOT NULL DEFAULT 0,"
    " updated_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (tier)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Seeded so a fresh database pays correctly before an admin ever opens the
    // panel. INSERT IGNORE, so re-applying the schema never undoes an edit.
    // Money is US cents -- the wallet's unit and the price sheet's.
    "INSERT IGNORE INTO season_reward_tiers"
    " (tier, expensive_cases, medium_cases, cheap_cases, money_cents, updated_by, updated_at)"
    " VALUES"
    " ('Star',2,5,10,5000,0,0),"
    " ('A1',1,5,8,3000,0,0),"
    " ('A2',1,5,8,2000,0,0),"
    " ('A3',1,5,8,1500,0,0),"
    " ('B1',1,4,8,1500,0,0),"
    " ('B2',0,5,8,1500,0,0),"
    " ('B3',0,5,6,1000,0,0),"
    " ('C1',0,5,5,500,0,0),"
    " ('C2',0,5,4,500,0,0),"
    " ('C3',0,4,4,500,0,0),"
    " ('D1',0,3,4,0,0,0),"
    " ('D2',0,2,4,0,0,0),"
    " ('D3',0,1,4,0,0,0),"
    " ('E1',0,0,4,0,0,0),"
    " ('E2',0,0,3,0,0,0),"
    " ('E3',0,0,2,0,0,0)",

    // What "cheap" means, in the price sheet's own cents. Half-open
    // [min, max): a case at exactly 500 is medium. A case above the top band
    // or with no sheet price at all is in NO band and never rolls.
    "CREATE TABLE IF NOT EXISTS season_reward_bands ("
    " band VARCHAR(16) NOT NULL,"
    " sort_order INT NOT NULL DEFAULT 0,"
    " min_cents BIGINT NOT NULL DEFAULT 0,"
    " max_cents BIGINT NOT NULL DEFAULT 0,"
    " updated_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (band)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "INSERT IGNORE INTO season_reward_bands"
    " (band, sort_order, min_cents, max_cents, updated_by, updated_at)"
    " VALUES"
    " ('cheap',0,0,500,0,0),"
    " ('medium',1,500,1000,0,0),"
    " ('expensive',2,1000,2000,0,0)",

    // THE LEDGER. PRIMARY KEY (season_number, steam_id) is not an index, it is
    // the once-only rule: ten launchers noticing one season boundary produce
    // one winning INSERT and nine correct refusals. cases_json is the roll
    // written down BEFORE it is paid, so a retry re-grants the same bundle.
    // items_granted and money_credited complete separately because "partly
    // paid" is a real state, and a status enum that cannot express it is how a
    // retry double-credits.
    "CREATE TABLE IF NOT EXISTS season_reward_grants ("
    " season_number INT NOT NULL,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " tier VARCHAR(8) NOT NULL DEFAULT '',"
    " rating_at_close INT NOT NULL DEFAULT 0,"
    " money_cents BIGINT NOT NULL DEFAULT 0,"
    " cases_json TEXT,"
    " status TINYINT NOT NULL DEFAULT 0,"
    " items_granted TINYINT(1) NOT NULL DEFAULT 0,"
    " money_credited TINYINT(1) NOT NULL DEFAULT 0,"
    " error VARCHAR(255) NOT NULL DEFAULT '',"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " completed_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (season_number, steam_id),"
    " KEY ix_season_reward_grants_status (season_number, status)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // One row per closed season: the claim that keeps a second launcher out,
    // and the receipt the admin panel reads. A run with an old started_at and
    // no finished_at is a CRASHED run and the next launcher takes it over --
    // which is safe only because the table above makes repeating work free.
    "CREATE TABLE IF NOT EXISTS season_reward_runs ("
    " season_number INT NOT NULL,"
    " started_at BIGINT NOT NULL DEFAULT 0,"
    " finished_at BIGINT NOT NULL DEFAULT 0,"
    " player_count INT NOT NULL DEFAULT 0,"
    " granted_count INT NOT NULL DEFAULT 0,"
    " failed_count INT NOT NULL DEFAULT 0,"
    " skipped_count INT NOT NULL DEFAULT 0,"
    " run_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " error VARCHAR(255) NOT NULL DEFAULT '',"
    " PRIMARY KEY (season_number)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Every movement of money and the reason for it. The wallet was a single
    // mutable number with no history; two features here needed one.
    //
    // ref_key IS the idempotency key and the UNIQUE index is what makes
    // "credit once" true rather than intended: a season reward's key is
    // 'season:<n>:<steam id>', so a retried rollover collides with its own
    // earlier credit and the database refuses it -- not a flag somebody
    // remembered to check. An admin top-up mints a fresh key, because two
    // identical top-ups a minute apart are two real top-ups.
    "CREATE TABLE IF NOT EXISTS wallet_ledger ("
    " entry_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " delta_cents BIGINT NOT NULL,"
    " balance_after BIGINT NOT NULL DEFAULT 0,"
    " reason VARCHAR(32) NOT NULL DEFAULT '',"
    " ref_key VARCHAR(64) NOT NULL,"
    " actor_steam_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " note VARCHAR(255) NOT NULL DEFAULT '',"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (entry_id),"
    " UNIQUE KEY uq_wallet_ledger_ref (ref_key),"
    " KEY ix_wallet_ledger_player (steam_id, created_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Founding admins (full permissions). INSERT IGNORE keeps later manual
    // permission changes intact across restarts.
    //
    // IT NAMES ONLY THE ORIGINAL FOUR CAPABILITIES, and that is not an
    // oversight -- it is the rule this list has to obey. CREATE TABLE IF NOT
    // EXISTS does NOTHING to a table that already exists, so on any database
    // older than a column, the CREATE above is a no-op and the column is not
    // there yet; the ALTER that adds it lives in kMigrationStatements, which
    // runs AFTER this list. An INSERT here naming a newer column therefore
    // fails with "Unknown column ... in 'INSERT INTO'" on precisely the
    // databases that matter -- and a failure in THIS list is fatal, so the
    // whole schema setup gives up and the host falls back to local inventory.
    //
    // can_credit_wallet is granted instead by the one-time backfill at the end
    // of ensure_schema, which covers a fresh install and an upgrade alike.
    //
    // 22 Dec 2026: five accounts used to be put back at EVERY start, so an admin
    // who was removed came straight back, and one who had never signed in stayed
    // open to being claimed by somebody else. Now only the main owner's own, and
    // only when it is missing. See admin_seed.hpp.
    admin_seed::kMainOwner,
    admin_proof::kTable,

    // Retire key rows. Keys are not ownable items: write_gc_inventory derives
    // one per case the player holds, so a key row in the database is always an
    // orphan left by the old catalog that let keys be searched and spawned.
    // Both statements are idempotent and re-run harmlessly on every startup.
    // --- 2026-08-30: minting moved to the host -----------------------------
    //
    // mint_events is the LEDGER for item creation, in the same spirit as
    // wallet_ledger for money: one row per request, written inside the same
    // transaction that consumed the inputs and inserted the result. It is what
    // makes "which admin was on the 2x profile when that knife appeared" a
    // query rather than an argument, and it is the input to the streak
    // detector.
    "CREATE TABLE IF NOT EXISTS mint_events ("
    " mint_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " steam_id BIGINT UNSIGNED NOT NULL COMMENT 'The requester, not necessarily the owner (gifts)',"
    " kind VARCHAR(24) NOT NULL DEFAULT '' COMMENT 'unbox | tradeup | red_tradeup | purchase | gift',"
    " odds_profile VARCHAR(16) NOT NULL DEFAULT 'base' COMMENT 'base | admin2x',"
    " consumed_count INT NOT NULL DEFAULT 0,"
    " produced_count INT NOT NULL DEFAULT 0,"
    " top_rarity TINYINT NOT NULL DEFAULT 0 COMMENT 'Highest rarity produced; 99 = rare special',"
    " client_uid VARCHAR(32) NULL COMMENT 'The first result uid, for tracing a replay',"
    " price_cents BIGINT NOT NULL DEFAULT 0,"
    " detail VARCHAR(255) NOT NULL DEFAULT '',"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (mint_id),"
    " KEY ix_mint_events_player (steam_id, created_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // integrity_events is the ALERT table. Every refusal on the save path, and
    // every implausible item found on a path that still accepts a description
    // from outside the roll, lands here. The launcher's host panel reads it,
    // the coordinator pushes integrity.event to online admins, and the Discord
    // bot polls it (docs/MINT_INTEGRITY.md documents the schema for that
    // consumer, which lives in another repository).
    "CREATE TABLE IF NOT EXISTS integrity_events ("
    " event_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " kind VARCHAR(32) NOT NULL DEFAULT '' COMMENT 'refused_new_item | refused_attr_change |"
    " refused_balance | mint_replay | implausible_item | rate_anomaly',"
    " detail TEXT NULL,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " resolved_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " resolved_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (event_id),"
    " KEY ix_integrity_events_player (steam_id, created_at),"
    " KEY ix_integrity_events_open (resolved_at, created_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // THE WATCH LIST FOR STAFF. One row per case that players looked at in Watch
    // and called cheating or griefing, for staff to decide. Nobody is banned
    // from it by itself. proof is a small JSON note: the case, the answers and
    // the recording.
    "CREATE TABLE IF NOT EXISTS watch_staff_list ("
    " entry_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " steam_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " username VARCHAR(64) NOT NULL DEFAULT '' COMMENT 'The launcher name at the time',"
    " status VARCHAR(20) NOT NULL DEFAULT '' COMMENT 'open | banned | dismissed',"
    " rule VARCHAR(32) NOT NULL DEFAULT '' COMMENT 'cheating | griefing',"
    " proof_key VARCHAR(190) NOT NULL DEFAULT '',"
    " reason VARCHAR(255) NOT NULL DEFAULT '',"
    " ban_id BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'The player_bans row it led to, 0 for none',"
    " proof MEDIUMTEXT NULL,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (entry_id),"
    " UNIQUE KEY ux_watch_staff_list_proof (steam_id, proof_key),"
    " KEY ix_watch_staff_list_status (status, entry_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // M24 (Phase 3.3): the name-heal table. `old_name` is a display name an
    // older build stored (a renamed finish, a prefix that is no longer part of
    // the name); `catalog_name` is the name the catalogs know it by. Applied
    // when an inventory loads and when the definition repair runs, so a row
    // stored under the old name resolves to the catalog's numbers without
    // anyone editing item_definitions by hand. Rows are the operator's:
    // nothing in the launcher writes this table.
    "CREATE TABLE IF NOT EXISTS definition_aliases ("
    " old_name VARCHAR(191) NOT NULL,"
    " catalog_name VARCHAR(191) NOT NULL,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (old_name)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // M39: the profile showcase -- up to eight items a player picked, in
    // order. Read with a join to inventories, so a row whose item has since
    // moved on is skipped rather than shown or cleaned up.
    "CREATE TABLE IF NOT EXISTS profile_showcases ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " position TINYINT NOT NULL,"
    " item_id BIGINT UNSIGNED NOT NULL,"
    " PRIMARY KEY (steam_id, position),"
    " KEY ix_profile_showcases_item (item_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // economy_epoch is the community's START DATE, and the PRESENCE of its row
    // is the marker that the pre-mint wipe has already run. One row, ever.
    //
    // It is a table rather than a settings key because the counts belong with
    // the date: "the economy started on the 30th and 412 items from before it
    // were retired" is one fact, and an operator asked to justify a wipe should
    // be able to read it back rather than reconstruct it from row counts that
    // have since moved. See InventoryRepository::establish_economy_epoch.
    "CREATE TABLE IF NOT EXISTS economy_epoch ("
    " epoch_id TINYINT UNSIGNED NOT NULL DEFAULT 1,"
    " established_at BIGINT NOT NULL DEFAULT 0,"
    " retired_items BIGINT NOT NULL DEFAULT 0,"
    " retired_players BIGINT NOT NULL DEFAULT 0,"
    " note VARCHAR(255) NOT NULL DEFAULT '',"
    " PRIMARY KEY (epoch_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Host-wide switches. One row, id 1, exactly like economy_epoch above.
    //
    // admin_odds_enabled is the master switch for the admin unbox profile
    // (csgo_gc/case_opening.h, HostAdminRarityMultiplier). It can only ever
    // NARROW that profile: the multiplier's value and the three grades it
    // covers are compiled into the GC and unreachable from here, so this
    // decides whether a whitelisted admin rolls the admin table at all --
    // nothing more. DEFAULT 0, so a database that has never seen this column
    // boosts nobody, and a fresh host starts honest.
    //
    // season_pass_everyone (6 Nov 2026): the Season Pass is live for
    // every player, not only the admins (PASS_LINK_SPEC.md section 2,
    // "admins first, then an admin switch turns it on for everyone").
    "CREATE TABLE IF NOT EXISTS host_settings ("
    " settings_id TINYINT UNSIGNED NOT NULL DEFAULT 1,"
    " admin_odds_enabled TINYINT(1) NOT NULL DEFAULT 0,"
    " season_pass_everyone TINYINT(1) NOT NULL DEFAULT 0,"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " updated_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " PRIMARY KEY (settings_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // The inventory voucher secret (csgo_gc/voucher.h): the key the host
    // signs every player's inventory with, and the game servers check it
    // with. Generated by the host the first time it is needed and never
    // rotated on its own; the operator copies it into each game server's
    // csgo_gc/config.txt as "voucher_secret". Lives here rather than in a
    // file beside the exe so every host process on this database signs the
    // same way.
    "ALTER TABLE host_settings ADD COLUMN IF NOT EXISTS voucher_secret VARCHAR(64) NOT NULL DEFAULT ''",

    // What a paid name change costs, in US cents (27 Sep 2026). Default 1250
    // = 10 pounds at the launcher's GBP rate; admins change it from Items &
    // Shop. See kDefaultNameChangePriceCents.
    "ALTER TABLE host_settings ADD COLUMN IF NOT EXISTS name_change_price_cents BIGINT NOT NULL DEFAULT 1250",

    // What the memberships give (7 Oct 2026): who may make clips, name
    // colours, and the end of match drops, as "name=value;" pieces. Empty
    // means the defaults. Admins change it from Admin, Donator perks. See
    // member_perks.hpp.
    "ALTER TABLE host_settings ADD COLUMN IF NOT EXISTS member_perks VARCHAR(512) NOT NULL DEFAULT ''",

    // What a used friend or creator code pays (20 Dec 2026), as "name=value;"
    // pieces. Empty means the defaults. See referral_rewards.hpp.
    "ALTER TABLE host_settings ADD COLUMN IF NOT EXISTS referral_reward VARCHAR(255) NOT NULL DEFAULT ''",

    // mission_rewards -- what a mission pays when an admin has said so.
    //
    // ONE ROW PER OVERRIDE, keyed by the catalog id in missions.hpp. An absent
    // row means the catalog's own figure, so a fresh database pays exactly
    // what the board has always paid and nothing here needs seeding. There is
    // deliberately no claims table beside it: a claim is a wallet_ledger row
    // whose ref_key is mission_claim_ref(), UNIQUE, so the ledger that moved
    // the money is also the record that it moved.
    //
    // 6 Nov 2026: reward_stars, the Season Pass Stars the mission pays.
    // NULL = the catalog's figure (MissionDef::rewardStars); 0 and up = an
    // admin's. A row can exist for its Stars alone, with reward_cents 0 --
    // "the catalog's money", as effective_mission_reward has always read it.
    "CREATE TABLE IF NOT EXISTS mission_rewards ("
    " mission_id INT NOT NULL,"
    " reward_cents INT NOT NULL DEFAULT 0,"
    " reward_stars INT NULL DEFAULT NULL,"
    " updated_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (mission_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // ---- the Season Pass (6 Nov 2026, PASS_LINK_SPEC.md) ---------------
    //
    // star_ledger: every Star that is not a match. Match Stars are COUNTED
    // from elo_history (season_pass::kStarsPerMatch per row with
    // disconnected = 0 in the season) and never written, so a re-sent result
    // cannot pay twice. earned_delta adds to "earned" (the pass's progress)
    // AND the balance; balance_delta to the balance only -- an Armory spend
    // (negative), a pass +5 tier, an admin's balance-only grant. ref_key is
    // UNIQUE and is the idempotency key of every row: "star:<wallet ref>" for
    // a mission, "pass:<steam>:<season>:<lap>:<tier>" for a +5 tier,
    // "armory:<uid>" for a spend, "admin:<random>" for an admin. 190
    // characters so the unique index fits utf8mb4's 767-byte key limit.
    "CREATE TABLE IF NOT EXISTS star_ledger ("
    " id BIGINT NOT NULL AUTO_INCREMENT,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " season INT NOT NULL DEFAULT 0,"
    " earned_delta INT NOT NULL DEFAULT 0,"
    " balance_delta INT NOT NULL DEFAULT 0,"
    " reason VARCHAR(32) NOT NULL DEFAULT '',"
    " ref_key VARCHAR(190) NOT NULL,"
    " actor_steam_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " note VARCHAR(255) NOT NULL DEFAULT '',"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (id),"
    " UNIQUE KEY ux_star_ledger_ref (ref_key),"
    " KEY ix_star_ledger_player (steam_id, season)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // pass_laps: the six cases of one (player, season, lap), catalog names
    // tab-separated in slot order (season_pass::join_lap_cases), rolled
    // ONCE when the lap is first seen and kept, so a price-sheet change never
    // changes a lap somebody has already been shown.
    "CREATE TABLE IF NOT EXISTS pass_laps ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " season INT NOT NULL,"
    " lap INT NOT NULL,"
    " cases VARCHAR(1024) NOT NULL DEFAULT '',"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id, season, lap)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // pass_claims: one row per tier given. The PRIMARY KEY is the "a drop is
    // given once" guarantee for both places a drop can be claimed (the
    // launcher page and the game's pass page): the grant transaction inserts
    // this row first and gives nothing when it is already there. auto = 1
    // for a tier given because its lap ended unclaimed.
    // clip_uses -- highlight clips made by players without a membership, one
    // row per player per UK day (19 Nov 2026, free and paid limits: 1 a day
    // unless the owners change it). day_start is the UK midnight the day
    // began at. Rows older than a week are cleared at start-up.
    "CREATE TABLE IF NOT EXISTS clip_uses ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " day_start BIGINT NOT NULL,"
    " uses INT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id, day_start)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS pass_claims ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " season INT NOT NULL,"
    " lap INT NOT NULL,"
    " tier INT NOT NULL,"
    " kind VARCHAR(16) NOT NULL DEFAULT '',"
    " auto TINYINT NOT NULL DEFAULT 0,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id, season, lap, tier)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Rating given back by a moderator (6 Dec 2026), one row per map per
    // player. The primary key is what makes it once only. See
    // elo_refund_give below.
    "CREATE TABLE IF NOT EXISTS elo_refunds ("
    " match_id VARCHAR(190) NOT NULL,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " amount INT NOT NULL DEFAULT 0,"
    " mode VARCHAR(16) NOT NULL DEFAULT 'competitive',"
    " given_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " reason VARCHAR(255) NOT NULL DEFAULT '',"
    " rating_before INT NOT NULL DEFAULT 0,"
    " rating_after INT NOT NULL DEFAULT 0,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (match_id, steam_id),"
    " KEY ix_elo_refunds_player (steam_id, created_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // item_type 5 == InventoryItemType::Key.
    //
    // Soft-delete, never DELETE: ownership_history references item_instances
    // with no cascade (history is immutable by design), so a hard delete of a
    // key row that was ever spawned fails the FK and aborted the whole schema
    // setup - which took the database host offline.
    //
    // 8 Nov 2026: written to START from the key definitions (a handful of
    // rows) and reach the items through ix_item_instances_definition. The
    // "item_id IN (SELECT ...)" form could be run by reading every item on the
    // host, and on a busy host it took 12 seconds and more at every start --
    // long enough on 8 Nov for the start-up to time out and the host not to
    // host. Same rows, same result.
    "DELETE inv FROM item_definitions d"
    " STRAIGHT_JOIN item_instances ii ON ii.definition_id = d.definition_id"
    " STRAIGHT_JOIN inventories inv ON inv.item_id = ii.item_id"
    " WHERE d.item_type = 5",
    "DELETE st FROM item_definitions d"
    " STRAIGHT_JOIN item_instances ii ON ii.definition_id = d.definition_id"
    " STRAIGHT_JOIN item_stickers st ON st.item_id = ii.item_id"
    " WHERE d.item_type = 5",
    "DELETE pl FROM item_definitions d"
    " STRAIGHT_JOIN item_instances ii ON ii.definition_id = d.definition_id"
    " STRAIGHT_JOIN player_loadouts pl ON pl.item_id = ii.item_id"
    " WHERE d.item_type = 5",
    "UPDATE item_definitions d"
    " STRAIGHT_JOIN item_instances ii ON ii.definition_id = d.definition_id"
    " SET ii.deleted = 1"
    " WHERE d.item_type = 5 AND ii.deleted = 0",
};

// ---------------------------------------------------------------------------
// Column migrations for tables that already exist.
//
// CREATE TABLE IF NOT EXISTS does NOTHING to a table that is already there, so
// a column added to kSchemaStatements above reaches a fresh install and no
// other. That gap is what broke match history: EloService's SELECT and INSERT
// both name `headshots`, the CREATE above did not, and the only migration ever
// written was for `map_name`. A host that upgraded its launcher upgraded the
// queries and not the table -- so /v1/elo/matches answered "Unknown column
// 'headshots' in 'field list'", which the coordinator reported as a 404, which
// the launcher reported as "this host does not serve match history yet". The
// INSERT failed the same way, so no new match was recorded either, silently.
//
// These run AFTER kSchemaStatements and their failures are LOGGED, NOT FATAL.
// A migration is a repair, and a repair that refuses to start the host is
// worse than the fault it fixes: ADD COLUMN IF NOT EXISTS is MariaDB syntax
// (MySQL 8 has no such clause and errors), the table may be locked, and the
// operator may have already added the column by hand from
// sql/csgo_project_schema.sql. None of those is a reason to take the
// community offline.
//
// RULE: every column any query names must appear here as well as in the CREATE
// above. Adding one in only one place is precisely the bug this list exists to
// stop happening a second time.
// ---------------------------------------------------------------------------
const char* const kMigrationStatements[] = {
    // 30 Nov 2026: loadout names (and the mark for a loadout that has a name
    // but has never been switched to). For a host that made the table before
    // names existed.
    "ALTER TABLE player_loadout_sets ADD COLUMN IF NOT EXISTS used TINYINT NOT NULL DEFAULT 1",
    "ALTER TABLE player_loadout_sets ADD COLUMN IF NOT EXISTS name VARCHAR(32) NOT NULL DEFAULT ''",
    // elo_history — every column EloService reads or writes.
    "ALTER TABLE elo_history ADD COLUMN IF NOT EXISTS elo_before INT NOT NULL DEFAULT 0",
    "ALTER TABLE elo_history ADD COLUMN IF NOT EXISTS elo_after INT NOT NULL DEFAULT 0",
    "ALTER TABLE elo_history ADD COLUMN IF NOT EXISTS elo_delta INT NOT NULL DEFAULT 0",
    "ALTER TABLE elo_history ADD COLUMN IF NOT EXISTS kills INT NOT NULL DEFAULT 0",
    "ALTER TABLE elo_history ADD COLUMN IF NOT EXISTS deaths INT NOT NULL DEFAULT 0",
    // The profile radar's HS%. Rows written before it existed keep 0, which
    // the launcher deliberately renders as "unavailable" rather than as 0%.
    "ALTER TABLE elo_history ADD COLUMN IF NOT EXISTS headshots INT NOT NULL DEFAULT 0",
    // Round MVPs per map, for the profile's MVP figure. Plugin 2.4 and later
    // send it; earlier maps keep 0.
    "ALTER TABLE elo_history ADD COLUMN IF NOT EXISTS mvps INT NOT NULL DEFAULT 0",
    "ALTER TABLE elo_history ADD COLUMN IF NOT EXISTS damage INT NOT NULL DEFAULT 0",
    "ALTER TABLE elo_history ADD COLUMN IF NOT EXISTS rounds_won INT NOT NULL DEFAULT 0",
    "ALTER TABLE elo_history ADD COLUMN IF NOT EXISTS rounds_lost INT NOT NULL DEFAULT 0",
    "ALTER TABLE elo_history ADD COLUMN IF NOT EXISTS disconnected TINYINT(1) NOT NULL DEFAULT 0",
    "ALTER TABLE elo_history ADD COLUMN IF NOT EXISTS was_placement_match TINYINT(1) NOT NULL DEFAULT 0",
    "ALTER TABLE elo_history ADD COLUMN IF NOT EXISTS timestamp BIGINT NOT NULL DEFAULT 0",
    // The plugin has always sent "map"; the Elo service simply did not store
    // it at first. '' renders as "Unknown map".
    "ALTER TABLE elo_history ADD COLUMN IF NOT EXISTS map_name VARCHAR(64) NOT NULL DEFAULT ''",
    // Which rating the map counted for: 'competitive' or 'wingman' (24 Sep
    // 2026). Every row written before it is 'competitive', which is true: a
    // Wingman map played before this change was scored on the competitive
    // rating, so that is the ladder it belongs to.
    "ALTER TABLE elo_history ADD COLUMN IF NOT EXISTS mode VARCHAR(16) NOT NULL DEFAULT 'competitive'",

    // item_stickers.scale -- the fourth number of a free sticker placement
    // (20 Oct 2026). rotation, offset_x and offset_y were in the table from
    // the start, waiting; a placed sticker now fills all four (csgo_gc's
    // client_stickers: across -> offset_x, up -> offset_y, degrees ->
    // rotation, size -> scale), and a sticker on its slot's own spot keeps
    // the defaults, which is how the two are told apart (scale 0 = not placed).
    "ALTER TABLE item_stickers ADD COLUMN IF NOT EXISTS scale FLOAT NOT NULL DEFAULT 0",

    // players.wallet_balance_cents — the wallet as MONEY, in US cents.
    //
    // A NEW column rather than a rewrite of wallet_credits, and that is the
    // whole migration strategy. ADD COLUMN ... DEFAULT 2500 fills every
    // existing row with $25.00, which IS the flat reset the conversion calls
    // for -- one statement, no UPDATE over the player table, and no window
    // where a balance is half-converted. The old wallet_credits column is
    // left exactly as it was: nothing reads it any more, nothing writes it,
    // and it stays as a record of what each account held if the rate ever
    // needs revisiting. Dropping it is a separate decision for a later day.
    "ALTER TABLE players ADD COLUMN IF NOT EXISTS wallet_balance_cents BIGINT NOT NULL DEFAULT 2500",
    // players.bio: the profile blurb. Empty on every existing row, which is
    // exactly what "has not written one" means, so nothing changes for anybody
    // until they write one.
    "ALTER TABLE players ADD COLUMN IF NOT EXISTS bio VARCHAR(240) NOT NULL DEFAULT ''",
    // 19 Nov 2026: the social media accounts from the launcher's Socials page
    // (player_socials.hpp).
    "ALTER TABLE players ADD COLUMN IF NOT EXISTS socials VARCHAR(600) NOT NULL DEFAULT ''",
    // players.display_name: a chosen name. Empty on every existing row, so
    // everybody keeps being called what Steam calls them until they pick one.
    "ALTER TABLE players ADD COLUMN IF NOT EXISTS display_name VARCHAR(48) NOT NULL DEFAULT ''",
    "ALTER TABLE players ADD COLUMN IF NOT EXISTS display_name_changed_at BIGINT NOT NULL DEFAULT 0",
    // 23 Dec 2026: the address of the Steam picture (steam_pictures.hpp).
    "ALTER TABLE players ADD COLUMN IF NOT EXISTS steam_avatar_url VARCHAR(190) NOT NULL DEFAULT ''",
    "ALTER TABLE players ADD COLUMN IF NOT EXISTS steam_avatar_checked_at BIGINT NOT NULL DEFAULT 0",

    // trade_history.player_a_cents / player_b_cents -- money in a trade.
    //
    // DEFAULT 0 is right for every existing row, INCLUDING a pending one: a
    // trade composed before this column existed carried no money, and 0 says
    // exactly that. No offer in flight changes meaning when the column appears
    // underneath it, which is why this needs no backfill and no data window.
    "ALTER TABLE trade_history ADD COLUMN IF NOT EXISTS player_a_cents BIGINT NOT NULL DEFAULT 0",
    "ALTER TABLE trade_history ADD COLUMN IF NOT EXISTS player_b_cents BIGINT NOT NULL DEFAULT 0",
    // trade_history.cancel_reason -- why a trade cancelled itself. '' on every
    // existing row, which is the truth: until now only a person could end one.
    "ALTER TABLE trade_history ADD COLUMN IF NOT EXISTS cancel_reason VARCHAR(96) NOT NULL DEFAULT ''",
    // Trades overhaul (2026-09-14). DEFAULT 0 / '' is right for every
    // resolved row. A PENDING row with expires_at 0 would never expire, so
    // ensure_schema backfills those once, AFTER these run, to a full 7 days
    // from that startup -- nobody's live offer vanishes on upgrade.
    "ALTER TABLE trade_history ADD COLUMN IF NOT EXISTS expires_at BIGINT NOT NULL DEFAULT 0",
    "ALTER TABLE trade_history ADD COLUMN IF NOT EXISTS note VARCHAR(200) NOT NULL DEFAULT ''",
    "ALTER TABLE trade_history ADD COLUMN IF NOT EXISTS counter_of_trade_id BIGINT UNSIGNED NOT NULL DEFAULT 0",
    // players.offers_from / wants_reverse_view: 0 on every existing row is
    // "anyone may offer" and "reverse view off", which is what everybody had.
    "ALTER TABLE players ADD COLUMN IF NOT EXISTS offers_from TINYINT NOT NULL DEFAULT 0",
    "ALTER TABLE players ADD COLUMN IF NOT EXISTS wants_reverse_view TINYINT(1) NOT NULL DEFAULT 0",

    // Four knives were named after the wrong internal names by the catalog
    // generator (2026-09-02): def 514 (weapon_knife_survival_bowie) is the
    // Bowie Knife, not "Survival Knife"; 517 (knife_cord) is the Paracord
    // Knife, not "Cord Knife"; 518 (knife_canis) IS the Survival Knife, not
    // "Canis Knife"; 521 (knife_outdoor) is the Nomad Knife, not "Paracord
    // Knife". Every stored definition is renamed by DEF INDEX, and in this
    // ORDER, because two of the names change hands: 514 must stop being
    // "Survival Knife" before 518 becomes it, and 521 must stop being
    // "Paracord Knife" before 517 becomes it. display_name is UNIQUE, so the
    // other order would collide and, being non-fatal, silently leave rows
    // under a name the catalog no longer has -- which the launcher would then
    // fail to write into the game.
    "UPDATE item_definitions SET display_name = CONCAT('Bowie Knife', SUBSTRING(display_name, 15))"
    " WHERE def_index = 514 AND display_name LIKE 'Survival Knife | %'",
    "UPDATE item_definitions SET display_name = CONCAT('Survival Knife', SUBSTRING(display_name, 12))"
    " WHERE def_index = 518 AND display_name LIKE 'Canis Knife | %'",
    "UPDATE item_definitions SET display_name = CONCAT('Nomad Knife', SUBSTRING(display_name, 15))"
    " WHERE def_index = 521 AND display_name LIKE 'Paracord Knife | %'",
    "UPDATE item_definitions SET display_name = CONCAT('Paracord Knife', SUBSTRING(display_name, 11))"
    " WHERE def_index = 517 AND display_name LIKE 'Cord Knife | %'",

    // Weapon skins saved as an agent or a graffiti (11 Nov 2026): "MP5-SD |
    // Agent", "Specialist Gloves | Field Agent" and "Desert Eagle |
    // Calligraffiti" were typed by a word in their finish name, so they could
    // not be traded up or quick sold and were left out of float medals and the
    // skins-only history. Agents and graffiti never have a paint kit; a skin
    // always does, which is what tells them apart here.
    "UPDATE item_definitions SET item_type = 0"
    " WHERE item_type IN (2, 3) AND paint_kit > 0"
    " AND collection_name NOT IN ('Agents', 'Graffiti')",

    // shop_rotation.price_offset_percent — the admin's nudge off the price
    // sheet. 0 on every existing row, which reads as "sheet price exactly":
    // the safe default, and the one an operator would have chosen.
    "ALTER TABLE shop_rotation ADD COLUMN IF NOT EXISTS price_offset_percent INT NOT NULL DEFAULT 0",

    // shop_flash_rounds.price_offset_percent -- the last hand-typed price in
    // the shop, converted to an offset off the sheet like everything else.
    // 0 on an existing row means "the sheet price exactly", which is NOT what
    // that round was sold at, so `price` survives as the fallback and a round
    // scheduled before this column keeps quoting what it was scheduled at.
    "ALTER TABLE shop_flash_rounds ADD COLUMN IF NOT EXISTS price_offset_percent INT NOT NULL DEFAULT 0",

    // shop_flash_purchases.claim_open (7 Oct 2026) -- 1 while a player is
    // HOLDING a unit they have not paid for yet, 0 once the purchase has used
    // it. 0 on every existing row, which is right: they are all finished
    // purchases. See claim_flash_stock, release_flash_stock and mint_items.
    "ALTER TABLE shop_flash_purchases ADD COLUMN IF NOT EXISTS claim_open TINYINT(1) NOT NULL DEFAULT 0",

    // shop_seasons: an admin-settable window. Every existing row came from the
    // calendar, so overridden = 0 is right for all of them and nothing changes
    // until somebody edits one.
    "ALTER TABLE shop_seasons ADD COLUMN IF NOT EXISTS overridden TINYINT(1) NOT NULL DEFAULT 0",
    "ALTER TABLE shop_seasons ADD COLUMN IF NOT EXISTS updated_by BIGINT UNSIGNED NOT NULL DEFAULT 0",
    "ALTER TABLE shop_seasons ADD COLUMN IF NOT EXISTS updated_at BIGINT NOT NULL DEFAULT 0",
    // shop_seasons: an admin-settable name. Empty means "derive it from the
    // number", which is what every existing row means and what the launcher
    // has always done -- so this migration renames nothing.
    "ALTER TABLE shop_seasons ADD COLUMN IF NOT EXISTS display_name VARCHAR(64) NOT NULL DEFAULT ''",

    // admin_whitelist.can_credit_wallet -- the fifth capability. Crediting a
    // wallet is not the same authority as granting an item: an item grant is
    // visible in an inventory and traceable to a catalog name, and money is
    // fungible. DEFAULT 0 is deliberate; the one-time backfill from
    // can_spawn_items happens in ensure_schema, and only for a database where
    // this column did not already exist.
    "ALTER TABLE admin_whitelist ADD COLUMN IF NOT EXISTS can_credit_wallet TINYINT(1) NOT NULL DEFAULT 0",
    // admin_whitelist.odds_boost -- each admin's OWN say over the boosted
    // unbox profile (2026-09-06). The host-wide switch decides whether the
    // profile exists on this host; this decides whether THIS admin rolls it.
    // ANDed with the switch and the whitelist, never ORed. DEFAULT 1 so an
    // admin who never visits the setting keeps the odds they had.
    "ALTER TABLE admin_whitelist ADD COLUMN IF NOT EXISTS odds_boost TINYINT(1) NOT NULL DEFAULT 1",

    // player_bans.scope -- where a ban bites. DEFAULT 'all' is what makes this
    // safe on a live database: every row written before scopes existed was an
    // everything ban, and that is exactly what it backfills to.
    "ALTER TABLE player_bans ADD COLUMN IF NOT EXISTS scope VARCHAR(16) NOT NULL DEFAULT 'all'",

    // invite_codes.expires_at -- the idle deadline. DEFAULT 0 means "no
    // deadline", so adding the column changes nothing about a code that is
    // already out there until the backfill below decides what to do with it.
    "ALTER TABLE invite_codes ADD COLUMN IF NOT EXISTS expires_at BIGINT NOT NULL DEFAULT 0",

    // invite_codes.for_steam_id (28 Sep 2026) -- the only Steam account that
    // may redeem the code. Set on the codes the Discord bot asks for; 0 on
    // every admin-made code, which is what every existing row backfills to,
    // so codes already handed out keep working for anybody exactly as before.
    "ALTER TABLE invite_codes ADD COLUMN IF NOT EXISTS for_steam_id BIGINT UNSIGNED NOT NULL DEFAULT 0",

    // player_reports.match_id: the match a report was filed from (the match
    // scoreboard's Report button). '' for a report filed from a profile.
    // Moderators use it to find the match and its recording.
    "ALTER TABLE player_reports ADD COLUMN IF NOT EXISTS match_id VARCHAR(190) NOT NULL DEFAULT ''",
    // The game server's own name for a !report (23 Dec 2026), the same on every
    // resend, so one whose answer was lost is never filed twice. Others: NULL.
    "ALTER TABLE player_reports ADD COLUMN IF NOT EXISTS ref VARCHAR(64) CHARACTER SET ascii COLLATE ascii_bin DEFAULT NULL",
    "CREATE UNIQUE INDEX IF NOT EXISTS uq_player_reports_ref ON player_reports (ref)",

    "ALTER TABLE ownership_history ADD INDEX IF NOT EXISTS ix_ownership_history_changed (changed_at)",
    // 28 Sep 2026: the Home page's big drops feed pages backwards through the
    // 'drop' rows by id; this keeps each page to the rows it returns.
    "ALTER TABLE ownership_history ADD INDEX IF NOT EXISTS ix_ownership_history_reason (reason, history_id)",

    "ALTER TABLE elo_history ADD INDEX IF NOT EXISTS ix_elo_history_time (timestamp, mode)",

    // Speed indexes (28 Sep 2026). All three are ADD INDEX IF NOT EXISTS, so
    // running them on every start costs nothing once they exist.
    //
    // trade_history (status, expires_at): every launcher's ten-second trade
    // poll first flips offers whose week is up (expire_due_trades). With only
    // the per-player keys that UPDATE read -- and locked -- every trade ever
    // made, under the host lock, for every online player every ten seconds.
    // This key takes it straight to the few pending offers.
    "ALTER TABLE trade_history ADD INDEX IF NOT EXISTS ix_trade_history_pending (status, expires_at)",
    // elo_history (mode, timestamp): the leaderboard's season list asks for
    // the first and last match of one mode, and whether a season has any
    // match of that mode. ix_elo_history_time starts with the time, so both
    // walked the whole table; this answers them straight away.
    "ALTER TABLE elo_history ADD INDEX IF NOT EXISTS ix_elo_history_mode_time (mode, timestamp)",
    // player_bans (lifted_at, expires_at), 10 Nov 2026: the Discord bot asks
    // for every permanent ban that is still in force every five minutes
    // (GET /v1/bot/bans). The bans table is small, so adding it is instant.
    "ALTER TABLE player_bans ADD INDEX IF NOT EXISTS ix_player_bans_open (lifted_at, expires_at)",
    // Why a ban was lifted (11 Dec 2026). Every lift by a person needs one: in
    // November two cheating bans were lifted within an hour and never put
    // back, and nothing said why. Empty for bans that simply ran out.
    "ALTER TABLE player_bans ADD COLUMN IF NOT EXISTS lift_reason VARCHAR(255) NOT NULL DEFAULT ''",

    // referrals.via_code: the creator code a new player typed ('' for a
    // player's own friend code), so each creator code can be counted.
    "ALTER TABLE referrals ADD COLUMN IF NOT EXISTS via_code VARCHAR(16) NOT NULL DEFAULT ''",
    // referrals.joined_case / invited_case: the case each of the two players
    // was given ('' = not yet). Each side is claimed on its own, so a case
    // that could not be created is retried without paying the other twice.
    "ALTER TABLE referrals ADD COLUMN IF NOT EXISTS joined_case VARCHAR(190) NOT NULL DEFAULT ''",
    "ALTER TABLE referrals ADD COLUMN IF NOT EXISTS invited_case VARCHAR(190) NOT NULL DEFAULT ''",

    // The backfill, and the ONE judgement call in this feature.
    //
    // Reading the rule literally -- a code dies a week after it was created --
    // would kill every code older than a week the moment this host restarts,
    // including ones handed out yesterday to people who have not got round to
    // using them. Nobody asked for codes to be cancelled; they asked for them
    // to stop lingering. So every code that is still live gets one full week
    // from now, and the rule applies properly from there on.
    //
    // Matches legacy rows only: a code written by the version that added this
    // column always carries a deadline, so it can never be caught by this.
    // Revoked and fully-used codes are left at 0 -- they are already dead, and
    // stamping a future deadline onto them would make them look alive.
    "UPDATE invite_codes SET expires_at = UNIX_TIMESTAMP() + 604800"
    " WHERE expires_at = 0 AND revoked_at = 0 AND use_count < max_uses",

    // The Season Pass (6 Nov 2026): two columns on tables that already
    // exist. The three pass tables are new and complete in their CREATEs.
    "ALTER TABLE mission_rewards ADD COLUMN IF NOT EXISTS reward_stars INT NULL DEFAULT NULL",
    "ALTER TABLE host_settings ADD COLUMN IF NOT EXISTS season_pass_everyone TINYINT(1) NOT NULL DEFAULT 0",
    // The new pass track and mission Stars (20 Dec 2026) start with this
    // normal season. 0 = not set yet: the host sets it, once, to the next
    // season to start (see InventoryRepository::new_pass_from_season).
    "ALTER TABLE host_settings ADD COLUMN IF NOT EXISTS new_pass_from_season INT NOT NULL DEFAULT 0",

    // player_discord (11 Nov 2026): a copy made from the schema file before
    // the host kept Discord links has neither column, and has a UNIQUE key on
    // discord_user_id that would refuse to keep an old row for matching bans.
    "ALTER TABLE player_discord ADD COLUMN IF NOT EXISTS last_confirmed_at BIGINT NOT NULL DEFAULT 0",
    "ALTER TABLE player_discord ADD COLUMN IF NOT EXISTS unlinked_at BIGINT NOT NULL DEFAULT 0",
    "ALTER TABLE player_discord DROP INDEX IF EXISTS uq_player_discord_user",
    "CREATE INDEX IF NOT EXISTS ix_player_discord_user ON player_discord (discord_user_id)",

    // NOTHING FOR THE SEASON-REWARD TABLES, deliberately.
    //
    // They ship complete, in one release, created by the CREATE statements
    // above with every column they have ever had. There is therefore no
    // database anywhere that holds season_reward_grants without money_credited
    // -- and adding "defensive" ALTERs for columns no table has ever lacked is
    // not free: it makes those columns look, to tools/schema_order_check.py and
    // to the next reader, like columns that a live database might be missing.
    // That is the difference between "this list is a repair log" and "this list
    // is a list of everything".
    //
    // When a column IS added to one of those tables later, its ALTER goes here
    // and the seed statements above must stop naming it. That is the rule the
    // check enforces, and it is the rule this feature broke on its first day.
};
}  // namespace

bool InventoryRepository::ensure_schema()
{
    // Whether the wallet capability existed BEFORE THIS FUNCTION TOUCHED
    // ANYTHING. It has to be asked first -- before the CREATE that would add it
    // to a fresh install and before the ALTER that adds it to an upgrade --
    // because afterwards "the column is there" no longer tells anyone whether
    // this database already had it.
    //
    // This is the one-time half of adding a permission flag. A host that has
    // been running since before this feature has admins who could already stock
    // the shop, and locking them out of a panel that appears in the same build
    // would be a silent downgrade. So the flag is backfilled from
    // can_spawn_items exactly ONCE, on the startup that introduces it -- which
    // on a fresh database is the same startup that seeds the founding admins,
    // so they get it too. An operator who later takes the flag away by hand
    // keeps it taken away.
    //
    // A failed probe reads as "already there", which skips the backfill. That
    // is the safe direction: not granting a permission is recoverable with one
    // UPDATE, and granting one nobody asked for is not.
    bool walletFlagExisted = true;
    {
        std::vector<DbRow> columnRows;
        if (database_.query(
                "SELECT COLUMN_NAME FROM information_schema.COLUMNS"
                " WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'admin_whitelist'"
                " AND COLUMN_NAME = 'can_credit_wallet'",
                {}, columnRows)) {
            walletFlagExisted = !columnRows.empty();
        }
    }

    for (const char* statement : kSchemaStatements) {
        if (!database_.execute(statement)) {
            return false;
        }
    }

    // Repairs for databases that predate a column. Never fatal, and the
    // return value is deliberately discarded — see the comment on
    // kMigrationStatements for why a repair must not be able to refuse to
    // start the host.
    //
    // Nothing is logged here because this class has no logger, and giving it
    // one to announce a failure nobody would read is the wrong repair. If a
    // migration really did not apply, the query that needs the column now says
    // so out loud: LocalCoordinator reports an Elo service error as a 503
    // carrying the database's own words, and the launcher shows them. That is
    // a better diagnostic than a line in a 10 MB log, and it is the half of
    // this bug that cost the most time to find.
    for (const char* statement : kMigrationStatements) {
        static_cast<void>(database_.execute(statement));
    }

    // The same repairs again, in the syntax MySQL 8 accepts.
    //
    // Every ADD COLUMN in kMigrationStatements above is re-run here through
    // ensure_column, which probes information_schema and adds the column with
    // a plain ALTER. On MariaDB the list already added it and this is a no-op.
    // This second pass exists for MySQL, where `ADD COLUMN IF NOT EXISTS` is a
    // syntax error and the whole statement is discarded -- see ensure_column.
    //
    // DERIVED FROM THE LIST, NOT COPIED FROM IT. This used to be four hand-
    // written calls -- can_credit_wallet and the three trade_history columns --
    // and every column added to the migrations after them was missed: the
    // shop_seasons window columns (overridden, updated_by, updated_at,
    // display_name) never reached a MySQL host, so its admin season editor
    // could read seasons (query_seasons falls back to the legacy SELECT) but
    // every save was "Unknown column 'overridden'". The rule on the migration
    // list -- every column any query names must appear there -- now covers
    // MySQL by construction rather than by remembering.
    ensure_migration_columns();

    // Trades overhaul: an offer that was pending before expires_at existed
    // gets a full TTL from THIS startup. Runs after the ALTERs above so the
    // column is there, and is idempotent -- a row with a non-zero expiry is
    // left alone, so a second startup changes nothing. Non-fatal for the
    // same reason as every repair here; a host where it failed simply has
    // offers that never expire until somebody answers them.
    if (trade_expiry_supported()) {
        static_cast<void>(database_.execute(
            "UPDATE trade_history SET expires_at = ? WHERE status = 0 AND expires_at = 0",
            {static_cast<long long>(std::time(nullptr)) + kTradeOfferTtlSeconds}));
    }

    if (!walletFlagExisted) {
        static_cast<void>(database_.execute(
            "UPDATE admin_whitelist SET can_credit_wallet = 1 WHERE can_spawn_items = 1"));
    }

    // THE REPAIR FOR A HOST WHERE THE BACKFILL ABOVE NEVER RAN.
    //
    // walletFlagExisted is answered by one probe on one startup, and there are
    // two ways it lies. On MySQL the column did not exist and could not be
    // added, so a later startup finds it present (added by ensure_column, just
    // now) and skips the backfill forever. And a probe that failed reads as
    // "already there" by design. Either way the outcome is identical and it is
    // the one this whole feature keeps hitting: the column is there, every row
    // in it is 0, and NOBODY can credit a wallet -- so the Wallet tab is
    // invisible to the same people who can already stock the shop.
    //
    // The condition is deliberately narrow: fire only when NO row holds the
    // flag AND at least one holds can_spawn_items. "Nobody at all" is not a
    // configuration an operator chooses -- revoking it from one admin leaves
    // the others, so a table with some holders is left completely alone, and
    // one admin who deliberately took it from everyone is indistinguishable
    // from the broken state this is fixing. That is the only case where this
    // does something an operator did not ask for, and it grants a permission
    // they can remove again with one UPDATE.
    {
        std::vector<DbRow> counts;
        if (database_.query(
                "SELECT SUM(can_credit_wallet = 1), SUM(can_spawn_items = 1) FROM admin_whitelist",
                {}, counts) &&
            !counts.empty() && counts.front().columns.size() >= 2) {
            const long long crediters = to_ll(counts.front().columns[0]);
            const long long spawners = to_ll(counts.front().columns[1]);
            if (crediters == 0 && spawners > 0) {
                static_cast<void>(database_.execute(
                    "UPDATE admin_whitelist SET can_credit_wallet = 1 WHERE can_spawn_items = 1"));
            }
        }
    }

    // D7: NULLs pass MariaDB unique indexes, so uid-less rows bypassed the
    // idempotency key entirely. Backfill (unique per row via the primary key),
    // then lock the column down. Neither step may block startup: an old host
    // that cannot run the ALTER still gets the code-side rejection of uid-less
    // inserts in save_inventory.
    database_.execute(
        "UPDATE item_instances SET client_uid = CONCAT('bf', LPAD(HEX(item_id), 30, '0'))"
        " WHERE client_uid IS NULL OR client_uid = ''");
    std::vector<DbRow> nullableRows;
    if (database_.query(
            "SELECT IS_NULLABLE FROM information_schema.COLUMNS"
            " WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'item_instances'"
            " AND COLUMN_NAME = 'client_uid'",
            {}, nullableRows)
        && !nullableRows.empty()
        && nullableRows.front().columns[0].value_or("") == "YES") {
        database_.execute("ALTER TABLE item_instances MODIFY client_uid VARCHAR(32) NOT NULL");
    }

    // STICKER GRADES. The generated catalog tagged every sticker, graffiti
    // and patch Consumer, so every definition minted or adopted through it
    // was stored at rarity 0 -- and a launcher that reloaded from the
    // database wrote the sticker back into the game at rarity 1, where it
    // had been rolled at rare / mythical / legendary. The catalog now carries
    // the kit's own rarity (from items_game's sticker_kits); this brings the
    // rows that already exist up to it. One read, then an UPDATE only where a
    // row disagrees, so it costs nothing once it has run. Never fatal.
    // 19 Dec 2026: in a few statements of 500 rows, not one for each row: the
    // start after 3,852 newer stickers got their grade has that many to put
    // right. Only this small list is written; the grade of an item is read
    // from here, so the items table is never touched.
    {
        std::unordered_map<std::string, int> catalogRarity;
        const auto index = [&catalogRarity](const auto& entries) {
            for (const auto& entry : entries) {
                if (entry.collection == "Stickers" || entry.collection == "Graffiti" ||
                    entry.collection == "Patches") {
                    catalogRarity.emplace(std::string(entry.name), static_cast<int>(entry.rarity));
                }
            }
        };
        index(cs::ITEM_CATALOG);
        index(cs::EXTRA_ITEM_CATALOG);
        index(cs::MISSING_SKINS_CATALOG);
        index(cs::ROLLED_ITEMS_CATALOG);
        std::vector<DbRow> definitionRows;
        if (database_.query(
                "SELECT definition_id, display_name, rarity FROM item_definitions"
                " WHERE collection_name IN ('Stickers', 'Graffiti', 'Patches')",
                {}, definitionRows)) {
            std::map<int, std::vector<DbValue>> idsByRarity;
            for (const auto& row : definitionRows) {
                const auto known = catalogRarity.find(row.columns[1].value_or(""));
                if (known == catalogRarity.end() || known->second == to_int(row.columns[2])) {
                    continue;
                }
                idsByRarity[known->second].emplace_back(to_ull(row.columns[0]));
            }
            constexpr std::size_t kRowsAtATime = 500;
            for (const auto& [rarity, ids] : idsByRarity) {
                for (std::size_t from = 0; from < ids.size(); from += kRowsAtATime) {
                    const std::size_t to = std::min(ids.size(), from + kRowsAtATime);
                    std::vector<DbValue> values{static_cast<long long>(rarity)};
                    values.insert(values.end(), ids.begin() + static_cast<std::ptrdiff_t>(from),
                                  ids.begin() + static_cast<std::ptrdiff_t>(to));
                    std::string marks = "?";
                    for (std::size_t i = from + 1; i < to; ++i) {
                        marks += ",?";
                    }
                    static_cast<void>(database_.execute(
                        "UPDATE item_definitions SET rarity = ? WHERE definition_id IN (" + marks + ")", values));
                }
            }
        }
    }

    // M24 (Phase 3.3): the operator's name aliases, read once per connect.
    load_definition_aliases();

    // Mojibake repair (2026-09-13): definitions whose display_name is a
    // double-encoded UTF-8 string ("Negev | MjÃ¶lnir") are renamed to what
    // they spell ("Negev | Mjölnir"). When a definition with the healed name
    // already exists -- the usual case, since a correctly minted copy of the
    // same skin was stored by the host -- the mangled row's instances are
    // re-pointed at it and the mangled row is dropped, so item_instances
    // never has two definitions for one skin. Runs BEFORE the numeric
    // backfill below so the healed name resolves there and gets its
    // def_index / paint_kit in the same start-up. The rows come from a write
    // path outside this process (the game server's drop plugin), so this
    // has to stay: it costs one SELECT once nothing is left to heal. Never
    // fatal.
    {
        std::vector<DbRow> nameRows;
        if (database_.query("SELECT definition_id, display_name FROM item_definitions", {}, nameRows)) {
            int renamed = 0;
            int merged = 0;
            std::string report;
            for (const auto& row : nameRows) {
                const unsigned long long definitionId = to_ull(row.columns[0]);
                const std::string storedName = row.columns[1].value_or("");
                std::string healedName = undo_utf8_mojibake(storedName);
                if (healedName.empty()) {
                    healedName = renamed_container(storedName);  // the two terminals, 20 Dec 2026
                }
                if (healedName.empty() || healedName == storedName) {
                    continue;
                }
                std::vector<DbRow> existingRows;
                if (!database_.query("SELECT definition_id FROM item_definitions WHERE display_name = ? LIMIT 1",
                                     {healedName}, existingRows)) {
                    continue;
                }
                bool done = false;
                if (!existingRows.empty() && to_ull(existingRows.front().columns[0]) != definitionId) {
                    const unsigned long long keepId = to_ull(existingRows.front().columns[0]);
                    // 20 Dec 2026: the "Looking for" wants go with the items, so none is
                    // left on a deleted row (old terminal names merged into a case).
                    if (database_.execute("UPDATE item_instances SET definition_id = ? WHERE definition_id = ?",
                                          {keepId, definitionId}) &&
                        database_.execute("UPDATE trade_wants SET definition_id = ? WHERE definition_id = ?",
                                          {keepId, definitionId}) &&
                        database_.execute("DELETE FROM item_definitions WHERE definition_id = ?", {definitionId})) {
                        ++merged;
                        done = true;
                    }
                } else if (database_.execute("UPDATE item_definitions SET display_name = ? WHERE definition_id = ?",
                                             {healedName, definitionId})) {
                    ++renamed;
                    done = true;
                }
                if (done && report.size() < 1500) {
                    report += (report.empty() ? "" : "; ") + storedName + " -> " + healedName;
                }
            }
            if (renamed > 0 || merged > 0) {
                log_info("db", "definition repair: healed " + std::to_string(renamed + merged) +
                                   " old or double-encoded display name(s) (" + std::to_string(renamed) + " renamed, " +
                                   std::to_string(merged) + " merged into an existing definition): " + report);
            }
        }
    }

    // M24 (Phase 3.2): DEFINITION REPAIR. Every definition stored with a zero
    // def_index or paint_kit whose name resolves in a catalog -- any of the
    // six, with the prefix heal -- is backfilled with the catalog's numbers.
    // These are the rows an older build's three-catalog lookup could not
    // name (Doppler phases, collectibles, vanilla knives, base weapons) and
    // the rows one old launcher's save zeroed (the pre-3.1 upsert); each one
    // was an item that loaded fine and then could not be used in a contract
    // or re-minted. The names that still resolve nowhere are recorded ONCE
    // per startup as a `definition_unresolved` integrity event (steam id 0,
    // the host's own), which is how the Minting tab lists them for the
    // operator. Only rows that are actually IN USE are reported, so a stale
    // definition nobody holds does not nag. Never fatal.
    {
        std::vector<DbRow> zeroRows;
        // 8 Nov 2026: no count in this read. It counted every live copy of
        // every definition with a zero kit -- that is every case, sticker and
        // base weapon, millions of rows on a 55 million row table -- and on
        // 8 Nov it took nearly five minutes at start-up. The count is only
        // used for the few names no catalog knows, so it is asked for those
        // alone, below, and capped.
        if (database_.query(
                "SELECT d.definition_id, d.display_name, d.def_index, d.paint_kit"
                " FROM item_definitions d WHERE d.def_index = 0 OR d.paint_kit = 0",
                {}, zeroRows)) {
            int repaired = 0;
            std::string unresolved;
            int unresolvedCount = 0;
            for (const auto& row : zeroRows) {
                std::string name = row.columns[1].value_or("");
                heal_definition_name(name);
                const ItemCatalogEntry* entry = find_catalog_entry(name);
                // A catalog hit whose own numbers are zero (a case, a sticker
                // capsule, a vanilla knife: kit 0 is the truth) is not a
                // repair and not a problem.
                if (entry == nullptr) {
                    long long liveRows = 0;
                    std::vector<DbRow> countRows;
                    if (database_.query("SELECT COUNT(*) FROM (SELECT 1 FROM item_instances"
                                        " WHERE definition_id = ? AND deleted = 0 LIMIT 1000) t",
                                        {to_ull(row.columns[0])}, countRows) &&
                        !countRows.empty() && !countRows[0].columns.empty()) {
                        liveRows = to_ll(countRows[0].columns[0]);
                    }
                    if (liveRows > 0) {
                        ++unresolvedCount;
                        if (unresolved.size() < 3500) {
                            unresolved += (unresolved.empty() ? "" : "; ") + name + " (x" +
                                          std::to_string(liveRows) + ")";
                        }
                    }
                    continue;
                }
                const int defIndex = to_int(row.columns[2]);
                const int paintKit = to_int(row.columns[3]);
                if ((defIndex != 0 || entry->defIndex == 0) && (paintKit != 0 || entry->paintKitId == 0)) {
                    continue;  // nothing the catalog knows better
                }
                if (database_.execute(
                        "UPDATE item_definitions SET def_index = IF(def_index = 0, ?, def_index),"
                        " paint_kit = IF(paint_kit = 0, ?, paint_kit) WHERE definition_id = ?",
                        {static_cast<long long>(entry->defIndex), static_cast<long long>(entry->paintKitId),
                         to_ull(row.columns[0])})) {
                    ++repaired;
                }
            }
            if (repaired > 0) {
                log_info("db", "definition repair: backfilled def_index/paint_kit on " +
                                   std::to_string(repaired) + " definition(s) from the catalogs");
            }
            if (unresolvedCount > 0) {
                log_warn("db", "definition repair: " + std::to_string(unresolvedCount) +
                                   " in-use definition(s) resolve in no catalog: " + unresolved);
                // One OPEN event per distinct list, not one per host restart:
                // the operator resolves it once the names are added to a
                // catalog, and a changed list is a new event.
                const std::string detail = std::to_string(unresolvedCount) +
                                           " in-use definition(s) with no catalog entry: " + unresolved;
                std::vector<DbRow> openRows;
                const bool alreadyOpen =
                    database_.query("SELECT 1 FROM integrity_events WHERE kind = 'definition_unresolved'"
                                    " AND resolved_at = 0 AND detail = ? LIMIT 1",
                                    {cut_utf8_bytes(detail, 4000)}, openRows) &&
                    !openRows.empty();
                if (!alreadyOpen) {
                    record_integrity_event(0, "definition_unresolved", detail);
                }
            }
        }
    }

    // THE CUTOVER. Last, and fatal if it fails.
    //
    // Last because it must run against the finished schema: it stamps `origin`
    // and reads `deleted`, and it writes a table the statements above create.
    //
    // Fatal because a host that has not established its epoch is a host where
    // pre-mint cases are still consumable -- and consuming a forged case to
    // mint a real knife is precisely the laundering path this whole strike
    // exists to close. Every other repair in this function is deliberately
    // non-fatal (see kMigrationStatements); this one is not a repair, it is
    // the boundary. Dropping to local inventory is the correct failure here.
    {
        EconomyEpoch epoch;
        if (!establish_economy_epoch(epoch)) {
            return false;
        }
    }

    return true;
}

// Inserts the player on first login or refreshes persona/last-login. Returns the
// player's current inventory_version.
bool InventoryRepository::upsert_player(unsigned long long steamId64, const std::string& personaName, int& inventoryVersionOut)
{
    const long long now = static_cast<long long>(std::time(nullptr));
    if (!personaName.empty()) {
        // 20 Dec 2026: the Steam name about to be written over is kept, for
        // the admin fill-in boxes. One read by primary key, and nothing is
        // written unless the name really changed. Never a reason to refuse a
        // sign-in, so a failure is ignored.
        static_cast<void>(database_.execute(
            "INSERT INTO player_earlier_names (steam_id, name, last_used_at) "
            "SELECT steam_id, persona_name, ? FROM players "
            "WHERE steam_id = ? AND persona_name <> '' AND persona_name <> ? "
            "ON DUPLICATE KEY UPDATE last_used_at = VALUES(last_used_at)",
            {now, steamId64, personaName}));
    }
    if (!database_.execute(
            "INSERT INTO players (steam_id, persona_name, created_at, last_login_at) "
            "VALUES (?,?,?,?) "
            // Keep the stored persona when the caller has none (e.g. an admin
            // spawn ensuring the target row exists never blanks the name).
            "ON DUPLICATE KEY UPDATE"
            " persona_name = IF(VALUES(persona_name) = '', persona_name, VALUES(persona_name)),"
            " last_login_at = VALUES(last_login_at)",
            {steamId64, personaName, now, now})) {
        return false;
    }

    std::vector<DbRow> rows;
    if (!database_.query("SELECT inventory_version FROM players WHERE steam_id = ?", {steamId64}, rows) || rows.empty()) {
        return false;
    }
    inventoryVersionOut = to_int(rows.front().columns[0]);
    return true;
}

// Per-player identity token (players.auth_token). Issued once by the hosted
// inventory service so a launcher can prove it is the same client that first
// claimed a Steam id. Empty string = no token issued yet.
bool InventoryRepository::get_player_auth_token(unsigned long long steamId64, std::string& tokenOut)
{
    tokenOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT auth_token FROM players WHERE steam_id = ?", {steamId64}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        tokenOut = rows.front().columns[0].value_or("");
    }
    return true;
}

bool InventoryRepository::set_player_auth_token(unsigned long long steamId64, const std::string& token)
{
    return database_.execute("UPDATE players SET auth_token = ? WHERE steam_id = ?", {token, steamId64});
}

// Counts items whose skin does not fit their kind, which should always be none.
bool InventoryRepository::drift_counts(DriftCounts& countsOut)
{
    countsOut = DriftCounts{};
    std::vector<DbRow> rows;
    if (!database_.query("SELECT COUNT(*) FROM item_instances ii LEFT JOIN inventories inv ON inv.item_id = ii.item_id"
                         " WHERE ii.deleted = 0 AND inv.item_id IS NULL",
                         {}, rows) ||
        rows.empty()) {
        return false;
    }
    countsOut.unlinkedRows = to_ll(rows.front().columns[0]);
    if (!database_.query("SELECT COUNT(DISTINCT d.definition_id) FROM item_definitions d"
                         " JOIN item_instances i ON i.definition_id = d.definition_id AND i.deleted = 0"
                         " WHERE d.def_index = 0 OR d.paint_kit = 0",
                         {}, rows) ||
        rows.empty()) {
        return false;
    }
    countsOut.zeroDefinitionsInUse = to_ll(rows.front().columns[0]);
    if (!database_.query("SELECT owner_steam_id, gc_item_id, COUNT(*) c FROM item_instances"
                         " WHERE deleted = 0 AND gc_item_id <> 0 GROUP BY owner_steam_id, gc_item_id HAVING c > 1"
                         " ORDER BY c DESC LIMIT 200",
                         {}, rows)) {
        return false;
    }
    countsOut.sharedKeys = static_cast<long long>(rows.size());
    for (std::size_t i = 0; i < rows.size() && i < 3; ++i) {
        countsOut.sharedKeyExamples += (i ? ", " : "") + rows[i].columns[0].value_or("?") + ":" +
                                       rows[i].columns[1].value_or("?") + " x" + rows[i].columns[2].value_or("?");
    }
    return true;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool InventoryRepository::has_open_integrity_event(const std::string& kind, const std::string& detail)
{
    std::vector<DbRow> rows;
    return database_.query("SELECT 1 FROM integrity_events WHERE kind = ? AND resolved_at = 0 AND detail = ? LIMIT 1",
                           {cut_utf8_bytes(kind, 32),
                            cut_utf8_bytes(detail, 4000)},
                           rows) &&
           !rows.empty();
}

// 5 Dec 2026: the same, for one player, written at or after `since` (unix
// seconds). Read along ix_integrity_events_player, so it only looks at that
// player's recent lines.
bool InventoryRepository::has_recent_open_integrity_event(unsigned long long steamId64, const std::string& kind,
                                                          const std::string& detail, long long since)
{
    std::vector<DbRow> rows;
    return database_.query("SELECT 1 FROM integrity_events WHERE steam_id = ? AND created_at >= ?"
                           " AND kind = ? AND resolved_at = 0 AND detail = ? LIMIT 1",
                           {steamId64,
                            since,
                            cut_utf8_bytes(kind, 32),
                            cut_utf8_bytes(detail, 4000)},
                           rows) &&
           !rows.empty();
}

bool InventoryRepository::bump_inventory_version(unsigned long long steamId64)
{
    return database_.execute("UPDATE players SET inventory_version = inventory_version + 1 WHERE steam_id = ?",
                             {steamId64});
}

// Adds one column if the database really does not have it.
void InventoryRepository::ensure_column(const char* table, const char* column,
                                       const char* definition)
{
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT COLUMN_NAME FROM information_schema.COLUMNS"
            " WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = ? AND COLUMN_NAME = ?",
            {std::string(table), std::string(column)}, rows)) {
        // A probe that could not run answers "leave it alone". Adding a column
        // that is already there is an error on both engines, and an error here
        // is noise in a repair path nobody is watching.
        return;
    }
    if (!rows.empty()) {
        return;
    }
    // Plain ADD COLUMN -- no IF NOT EXISTS. MySQL 8 has no such clause and
    // errors on the whole statement; the probe above is what makes the clause
    // unnecessary.
    static_cast<void>(database_.execute(std::string("ALTER TABLE ") + table + " ADD COLUMN " +
                                        column + " " + definition));
}

void InventoryRepository::ensure_migration_columns()
{
    // Every "ALTER TABLE <t> ADD COLUMN IF NOT EXISTS <c> <definition>" in the
    // migration list, re-run through ensure_column. The other statements in
    // that list (the knife renames) are not ALTERs and are skipped; a statement
    // that does not fit the shape exactly is skipped too, because guessing at
    // a table name is worse than leaving one column for the operator.
    static const std::string kPrefix = "ALTER TABLE ";
    static const std::string kClause = " ADD COLUMN IF NOT EXISTS ";
    for (const char* statement : kMigrationStatements) {
        const std::string sql(statement);
        if (sql.rfind(kPrefix, 0) != 0) {
            continue;
        }
        const std::size_t clauseAt = sql.find(kClause);
        if (clauseAt == std::string::npos) {
            continue;
        }
        const std::string table = sql.substr(kPrefix.size(), clauseAt - kPrefix.size());
        const std::size_t columnAt = clauseAt + kClause.size();
        const std::size_t columnEnd = sql.find(' ', columnAt);
        if (table.empty() || columnEnd == std::string::npos || columnEnd + 1 >= sql.size()) {
            continue;
        }
        const std::string column = sql.substr(columnAt, columnEnd - columnAt);
        const std::string definition = sql.substr(columnEnd + 1);
        ensure_column(table.c_str(), column.c_str(), definition.c_str());
    }
}

// Whether trade_history really has the money columns.
bool InventoryRepository::trade_cash_supported()
{
    if (tradeCashColumns_ >= 0) {
        return tradeCashColumns_ == 1;
    }
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT COLUMN_NAME FROM information_schema.COLUMNS"
            " WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'trade_history'"
            " AND COLUMN_NAME = 'player_a_cents'",
            {}, rows)) {
        // A probe that could not run answers "no". That is the safe direction:
        // items still trade, and the worst outcome is a host that quietly will
        // not carry money until its operator applies the ALTER by hand.
        tradeCashColumns_ = 0;
        return false;
    }
    tradeCashColumns_ = rows.empty() ? 0 : 1;
    return tradeCashColumns_ == 1;
}

}  // namespace cs
