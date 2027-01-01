-- ============================================================================
-- CS:GO Project — MariaDB schema
-- Target: MariaDB 10.5+ (InnoDB, utf8mb4)
--
-- This script is idempotent (CREATE ... IF NOT EXISTS) and matches the DDL the
-- launcher itself applies on startup (src/inventory_repository.cpp). Run it in
-- HeidiSQL to create the database by hand, or let the launcher bootstrap it.
--
-- Design rules:
--   * players own item INSTANCES, never item definitions
--   * every owned item has one permanent unique item_id (BIGINT AUTO_INCREMENT)
--   * static item data lives in item_definitions only
--   * inventory.txt is a GC-only cache generated from these tables
--   * timestamps are stored as UNIX epoch seconds (BIGINT) so they round-trip
--     losslessly with the launcher's std::time_t fields
-- ============================================================================

CREATE DATABASE IF NOT EXISTS `csgo_project`
    CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci;
USE `csgo_project`;

-- ----------------------------------------------------------------------------
-- 1. players — one row per Steam account
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS players (
    steam_id          BIGINT UNSIGNED NOT NULL COMMENT 'Steam64 ID',
    persona_name      VARCHAR(128)    NOT NULL DEFAULT '' COMMENT 'Current Steam persona name',
    created_at        BIGINT          NOT NULL DEFAULT 0  COMMENT 'Account creation (epoch seconds)',
    last_login_at     BIGINT          NOT NULL DEFAULT 0  COMMENT 'Last launcher login (epoch seconds)',
    last_seen_at      BIGINT          NOT NULL DEFAULT 0  COMMENT 'Presence heartbeat: touched by every service request/version poll',
    inventory_version INT             NOT NULL DEFAULT 0  COMMENT 'Incremented on every inventory change; launcher change detection',
    wallet_credits    INT             NOT NULL DEFAULT 2500 COMMENT 'DEAD. The pre-money wallet, kept as the record of what each account held before the conversion. Nothing reads or writes it.',
    wallet_balance_cents BIGINT       NOT NULL DEFAULT 2500 COMMENT 'The wallet, in US cents -- the same unit the price sheet quotes in. 2500 = $25.00 starting balance.',
    auth_token        VARCHAR(64)     NOT NULL DEFAULT '' COMMENT 'Per-player identity token issued by the inventory service on first login',
    bio               VARCHAR(240)    NOT NULL DEFAULT '' COMMENT 'Player-written profile text, shown to everyone who opens the profile. Empty = none written.',
    socials           VARCHAR(600)    NOT NULL DEFAULT '' COMMENT 'Social media account names from the launcher Socials page, site=name; pieces (19 Nov 2026)',
    offers_from       TINYINT         NOT NULL DEFAULT 0  COMMENT 'Who may send this player a trade offer: 0 anyone, 1 friends only, 2 nobody',
    wants_reverse_view TINYINT(1)     NOT NULL DEFAULT 0  COMMENT 'Opt-in: the Looking-for tab also shows who is looking for this player''s items',
    display_name      VARCHAR(48)     NOT NULL DEFAULT '' COMMENT 'The name the player chose. Empty = shown by their Steam persona name',
    display_name_changed_at BIGINT    NOT NULL DEFAULT 0  COMMENT 'When display_name last changed (epoch seconds)',
    steam_avatar_url  VARCHAR(190)    NOT NULL DEFAULT '' COMMENT 'Address of the Steam picture, asked from Steam by the host. Empty = none known',
    steam_avatar_checked_at BIGINT    NOT NULL DEFAULT 0  COMMENT 'When the host last asked Steam for it (epoch seconds)',
    country           CHAR(2)         NOT NULL DEFAULT '' COMMENT 'Two-letter country the player''s Windows is set to. Never an address.',
    PRIMARY KEY (steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- ----------------------------------------------------------------------------
-- 2. item_definitions — static data shared by every identical item.
--    Never stores ownership.
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS item_definitions (
    definition_id   BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    display_name    VARCHAR(190)    NOT NULL COMMENT 'Full display name, e.g. "AK-47 | Redline"',
    def_index       INT             NOT NULL DEFAULT 0 COMMENT 'CS:GO weapon def_index (0 = unresolved)',
    paint_kit       INT             NOT NULL DEFAULT 0 COMMENT 'Default paint kit id (0 = none)',
    rarity          TINYINT         NOT NULL DEFAULT 0 COMMENT 'RarityTier enum (0=Consumer .. 6=Extraordinary/gold, 7=Contraband)',
    item_type       TINYINT         NOT NULL DEFAULT 0 COMMENT 'InventoryItemType enum (0=Skin,1=Sticker,2=Agent,3=Graffiti,4=Case,5=Key,6=MusicKit)',
    collection_name VARCHAR(190)    NOT NULL DEFAULT '',
    model_path      VARCHAR(255)    NOT NULL DEFAULT '' COMMENT 'Reserved for future use',
    icon_path       VARCHAR(255)    NOT NULL DEFAULT '' COMMENT 'Reserved for future use',
    PRIMARY KEY (definition_id),
    UNIQUE KEY uq_item_definitions_name (display_name),
    KEY ix_item_definitions_def_paint (def_index, paint_kit)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- ----------------------------------------------------------------------------
-- 3. item_instances — every physical item in existence.
--    item_id is the permanent unique identifier and is never reused.
--    Instances are soft-deleted (deleted=1) so ids stay permanent.
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS item_instances (
    item_id             BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    definition_id       BIGINT UNSIGNED NOT NULL,
    owner_steam_id      BIGINT UNSIGNED NOT NULL,
    float_value         DOUBLE          NOT NULL DEFAULT 0,
    paint_seed          INT             NOT NULL DEFAULT 0,
    paint_kit_override  INT             NOT NULL DEFAULT 0 COMMENT 'Real paint kit when it differs from the definition (e.g. Doppler phases); 0 = use definition',
    stattrak_count      INT             NOT NULL DEFAULT -1 COMMENT '-1 = not StatTrak',
    nametag             VARCHAR(64)     DEFAULT NULL,
    souvenir            TINYINT(1)      NOT NULL DEFAULT 0,
    tournament_event_id INT             NOT NULL DEFAULT 0,
    created_at          BIGINT          NOT NULL DEFAULT 0 COMMENT 'Acquisition time (epoch seconds)',
    trade_lock_until    BIGINT          NOT NULL DEFAULT 0 COMMENT '0 = not trade locked (epoch seconds)',
    origin              VARCHAR(32)     NOT NULL DEFAULT 'unknown' COMMENT 'drop, case, admin, trade, market, migration, ...',
    client_uid          VARCHAR(32)     DEFAULT NULL COMMENT 'Launcher-issued idempotency key; the unique index below stops a retried save re-inserting the same item',
    deleted             TINYINT(1)      NOT NULL DEFAULT 0,
    locked              TINYINT(1)      NOT NULL DEFAULT 0 COMMENT 'The player''s padlock (Clear Inventory spares it). On the row since 2026-09-06 so a restore brings it back',
    gc_item_id          BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'The item''s key in the game''s inventory file (csgo_gc), kept so a database round trip does not give it a new one',
    PRIMARY KEY (item_id),
    UNIQUE KEY uq_item_instances_client_uid (client_uid),
    KEY ix_item_instances_owner (owner_steam_id, deleted),
    KEY ix_item_instances_definition (definition_id),
    CONSTRAINT fk_instances_definition FOREIGN KEY (definition_id) REFERENCES item_definitions (definition_id),
    CONSTRAINT fk_instances_owner FOREIGN KEY (owner_steam_id) REFERENCES players (steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- ----------------------------------------------------------------------------
-- 4. storage_units — player storage containers. They store items, never own them.
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS storage_units (
    storage_unit_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    owner_steam_id  BIGINT UNSIGNED NOT NULL,
    unit_name       VARCHAR(64)     NOT NULL DEFAULT 'Storage Unit',
    created_at      BIGINT          NOT NULL DEFAULT 0,
    casket_item_id  BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'item_instances.item_id of the in-game storage unit item',
    PRIMARY KEY (storage_unit_id),
    KEY ix_storage_units_owner (owner_steam_id),
    KEY ix_storage_units_casket (casket_item_id),
    CONSTRAINT fk_storage_units_owner FOREIGN KEY (owner_steam_id) REFERENCES players (steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- ----------------------------------------------------------------------------
-- 5. inventories — where an owned item currently lives.
--    storage_unit_id NULL = main inventory.
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS inventories (
    entry_id        BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    steam_id        BIGINT UNSIGNED NOT NULL,
    item_id         BIGINT UNSIGNED NOT NULL,
    position        INT             NOT NULL DEFAULT 0,
    storage_unit_id BIGINT UNSIGNED DEFAULT NULL,
    PRIMARY KEY (entry_id),
    UNIQUE KEY uq_inventories_item (item_id),
    KEY ix_inventories_owner (steam_id),
    KEY ix_inventories_storage (storage_unit_id),
    CONSTRAINT fk_inventories_owner FOREIGN KEY (steam_id) REFERENCES players (steam_id),
    CONSTRAINT fk_inventories_item FOREIGN KEY (item_id) REFERENCES item_instances (item_id) ON DELETE CASCADE,
    CONSTRAINT fk_inventories_storage FOREIGN KEY (storage_unit_id) REFERENCES storage_units (storage_unit_id) ON DELETE SET NULL
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- ----------------------------------------------------------------------------
-- 6. item_stickers — stickers applied to individual item instances.
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS item_stickers (
    item_id     BIGINT UNSIGNED NOT NULL,
    slot        TINYINT         NOT NULL COMMENT '0-based sticker slot (0-9: the schema''s six and csgo_gc''s four more)',
    sticker_def INT             NOT NULL COMMENT 'Sticker kit id',
    wear        FLOAT           NOT NULL DEFAULT 0,
    -- Free sticker placement (csgo_gc client_stickers, 20 Oct 2026): where the
    -- player put the sticker on the gun. offset_x = across, offset_y = up (game
    -- units from the slot's own spot), rotation in degrees, scale (1 = the
    -- game's size). A sticker left on its slot's own spot keeps scale 0.
    rotation    FLOAT           NOT NULL DEFAULT 0,
    offset_x    FLOAT           NOT NULL DEFAULT 0,
    offset_y    FLOAT           NOT NULL DEFAULT 0,
    scale       FLOAT           NOT NULL DEFAULT 0,
    PRIMARY KEY (item_id, slot),
    CONSTRAINT fk_item_stickers_item FOREIGN KEY (item_id) REFERENCES item_instances (item_id) ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- ----------------------------------------------------------------------------
-- 7. player_loadouts — which item instances are equipped.
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS player_loadouts (
    steam_id  BIGINT UNSIGNED NOT NULL,
    team      TINYINT         NOT NULL COMMENT '0=Both, 2=T, 3=CT (csgo_gc class ids)',
    slot_name VARCHAR(48)     NOT NULL COMMENT 'game loadout slot index',
    item_id   BIGINT UNSIGNED NOT NULL,
    PRIMARY KEY (steam_id, team, slot_name),
    KEY ix_player_loadouts_item (item_id),
    CONSTRAINT fk_loadouts_owner FOREIGN KEY (steam_id) REFERENCES players (steam_id),
    CONSTRAINT fk_loadouts_item FOREIGN KEY (item_id) REFERENCES item_instances (item_id) ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- ----------------------------------------------------------------------------
-- 7b. player_default_equips — csgo_gc default_equips: "equip the stock item of
--     definition X in slot Y" (e.g. M4A1-S over M4A4). No item instance.
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS player_default_equips (
    steam_id        BIGINT UNSIGNED NOT NULL,
    item_definition INT     NOT NULL,
    class_id        TINYINT NOT NULL,
    slot_id         INT     NOT NULL,
    PRIMARY KEY (steam_id, class_id, slot_id),
    CONSTRAINT fk_default_equips_owner FOREIGN KEY (steam_id) REFERENCES players (steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- ----------------------------------------------------------------------------
-- 7c. player_loadout_sets — three loadouts to switch between (30 Nov 2026).
--     The loadout that is on stays in player_loadouts / player_default_equips.
--     Each row here is one loadout a player has used, held as short text:
--     equips = "team:slot:item id" pieces, default_equips =
--     "definition:team:slot" pieces. About 1,000 characters for a full one.
--     pending_apply = 1: the host switched to it but the launcher has not yet
--     confirmed it put it on.
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS player_loadout_sets (
    steam_id       BIGINT UNSIGNED NOT NULL,
    set_no         TINYINT         NOT NULL COMMENT '1, 2 or 3',
    is_active      TINYINT         NOT NULL DEFAULT 0,
    pending_apply  TINYINT         NOT NULL DEFAULT 0,
    equips         VARCHAR(6000)   NOT NULL DEFAULT '',
    default_equips VARCHAR(1200)   NOT NULL DEFAULT '',
    updated_at     BIGINT          NOT NULL DEFAULT 0,
    used           TINYINT         NOT NULL DEFAULT 1 COMMENT '0 = only named so far, never switched to',
    name           VARCHAR(32)     NOT NULL DEFAULT '' COMMENT 'The player''s own name for it, up to 24 characters',
    PRIMARY KEY (steam_id, set_no)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- ============================================================================
-- Placeholder tables — schema reserved for future systems.
-- ============================================================================

-- 8. player_stats
CREATE TABLE IF NOT EXISTS player_stats (
    steam_id         BIGINT UNSIGNED NOT NULL,
    kills            INT NOT NULL DEFAULT 0,
    deaths           INT NOT NULL DEFAULT 0,
    mvps             INT NOT NULL DEFAULT 0,
    headshots        INT NOT NULL DEFAULT 0,
    wins             INT NOT NULL DEFAULT 0,
    losses           INT NOT NULL DEFAULT 0,
    competitive_rank INT NOT NULL DEFAULT 0,
    PRIMARY KEY (steam_id),
    CONSTRAINT fk_player_stats_owner FOREIGN KEY (steam_id) REFERENCES players (steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 9. friends — requests + accepted links.
--    Pending: one row (steam_id = sender, friend_steam_id = recipient, status 0).
--    Accepted: reciprocal rows for both players, status 1.
CREATE TABLE IF NOT EXISTS friends (
    steam_id        BIGINT UNSIGNED NOT NULL,
    friend_steam_id BIGINT UNSIGNED NOT NULL,
    status          TINYINT NOT NULL DEFAULT 0 COMMENT '0=pending, 1=accepted, 2=blocked',
    added_at        BIGINT  NOT NULL DEFAULT 0,
    PRIMARY KEY (steam_id, friend_steam_id),
    CONSTRAINT fk_friends_owner FOREIGN KEY (steam_id) REFERENCES players (steam_id),
    CONSTRAINT fk_friends_friend FOREIGN KEY (friend_steam_id) REFERENCES players (steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 10. trade_history — player_a created the offer, player_b accepts/declines.
--     Items in a status-0 trade are locked out of other pending trades.
-- ----------------------------------------------------------------------------
-- MONEY IN A TRADE (player_a_cents / player_b_cents).
--
--     Cash is a FIELD ON THE OFFER, not a row in trade_items, because it is
--     not an item: it has no instance, no owner history and no artwork, and
--     modelling it as one would put a fake item_id into a table whose whole
--     job is to name real ones.
--
--     NOTHING IS ESCROWED WHILE AN OFFER IS PENDING. The amounts here are a
--     promise; the wallets move inside the same transaction as the items when
--     the offer is accepted, and the balances are re-read FOR UPDATE at that
--     moment. An offer whose sender has since spent the money fails to accept
--     and says so -- which is the same guarantee items already had, and the
--     reason cancel/decline need no refund path at all.
--
--     Only the NET moves. Both sides may put money in; sender_cents 500 with
--     receiver_cents 200 debits the sender $3.00 and credits the receiver
--     $3.00, and two wallet_ledger rows record it under reason 'trade'.
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS trade_history (
    trade_id    BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    player_a    BIGINT UNSIGNED NOT NULL,
    player_b    BIGINT UNSIGNED NOT NULL,
    created_at  BIGINT  NOT NULL DEFAULT 0,
    resolved_at BIGINT  NOT NULL DEFAULT 0,
    status      TINYINT NOT NULL DEFAULT 0 COMMENT '0=pending, 1=completed, 2=cancelled by sender, 3=declined by receiver, 4=expired, 5=countered (answered with a counter offer)',
    player_a_cents BIGINT NOT NULL DEFAULT 0 COMMENT 'Money player_a puts in, in US cents. Never negative; a one-way payment is the other side at 0.',
    player_b_cents BIGINT NOT NULL DEFAULT 0 COMMENT 'Money player_b puts in, in US cents. Moves only on accept -- see the note above.',
    cancel_reason  VARCHAR(96) NOT NULL DEFAULT '' COMMENT 'Why a trade cancelled ITSELF (a storage unit''s contents changed). Empty when a person resolved it.',
    expires_at     BIGINT NOT NULL DEFAULT 0 COMMENT 'When a pending offer stops being one (status 4). 0 only on rows written before the column existed; the host backfills those once.',
    note           VARCHAR(200) NOT NULL DEFAULT '' COMMENT 'Up to 200 characters the sender attached to the offer',
    counter_of_trade_id BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'The offer this one answered (that row carries status 5), or 0',
    PRIMARY KEY (trade_id),
    KEY ix_trade_history_a (player_a),
    KEY ix_trade_history_b (player_b),
    KEY ix_trade_history_pending (status, expires_at),
    CONSTRAINT fk_trade_history_a FOREIGN KEY (player_a) REFERENCES players (steam_id),
    CONSTRAINT fk_trade_history_b FOREIGN KEY (player_b) REFERENCES players (steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 11. trade_items
CREATE TABLE IF NOT EXISTS trade_items (
    trade_id       BIGINT UNSIGNED NOT NULL,
    item_id        BIGINT UNSIGNED NOT NULL,
    original_owner BIGINT UNSIGNED NOT NULL,
    new_owner      BIGINT UNSIGNED NOT NULL,
    PRIMARY KEY (trade_id, item_id),
    KEY ix_trade_items_item (item_id),
    CONSTRAINT fk_trade_items_trade FOREIGN KEY (trade_id) REFERENCES trade_history (trade_id) ON DELETE CASCADE,
    CONSTRAINT fk_trade_items_item FOREIGN KEY (item_id) REFERENCES item_instances (item_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 11a. trade_unit_contents -- what a storage unit HELD when it was offered.
--
--     A unit in a trade travels with its contents (storage_units.owner_steam_id
--     and every inventories row pointing at it move with the unit's own row on
--     accept). The receiver accepts what they were SHOWN, so the offer snapshots
--     the contents here at creation, and accept_trade compares the live
--     contents against it. Any difference CANCELS the trade (status 2, with
--     trade_history.cancel_reason set) rather than refusing the accept -- the
--     owner's decision: a changed offer is gone, not stuck. sync_inventory
--     cancels proactively too, the moment a stored item's link changes.
--
--     unit_item_id is the unit's own item_id -- the same id its trade_items row
--     names. A row here is never a trade_items row: the contents are not
--     offered, they are carried.
CREATE TABLE IF NOT EXISTS trade_unit_contents (
    trade_id     BIGINT UNSIGNED NOT NULL,
    unit_item_id BIGINT UNSIGNED NOT NULL,
    item_id      BIGINT UNSIGNED NOT NULL,
    PRIMARY KEY (trade_id, item_id),
    KEY ix_trade_unit_contents_unit (unit_item_id),
    CONSTRAINT fk_trade_unit_contents_trade FOREIGN KEY (trade_id) REFERENCES trade_history (trade_id) ON DELETE CASCADE,
    CONSTRAINT fk_trade_unit_contents_unit FOREIGN KEY (unit_item_id) REFERENCES item_instances (item_id),
    CONSTRAINT fk_trade_unit_contents_item FOREIGN KEY (item_id) REFERENCES item_instances (item_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 11b. player_blocks -- one row per DIRECTION a block was created in
--      (trades overhaul, 2026-09-14). "Blocked either way" is an EXISTS on
--      either ordering: neither can send the other an offer or a friend
--      request, and neither appears in the other's Looking-for matches. Not
--      built on friends.status 2, which nothing ever used: a friends row is
--      one row per pair with request semantics, and a block has to outlive
--      an unfriend. Only the creating side is ever listed to anybody.
CREATE TABLE IF NOT EXISTS player_blocks (
    steam_id         BIGINT UNSIGNED NOT NULL COMMENT 'The player who blocked',
    blocked_steam_id BIGINT UNSIGNED NOT NULL COMMENT 'The player they blocked',
    created_at       BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (steam_id, blocked_steam_id),
    KEY ix_player_blocks_blocked (blocked_steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 11c. trade_wants -- the Looking-for board. A skin a player wants, as a
--      definition (display_name is UNIQUE on item_definitions, which is what
--      they search by) plus the float bounds of the wear buckets they ticked
--      (Factory New < 0.07, Minimal Wear < 0.15, Field-Tested < 0.38,
--      Well-Worn < 0.45, else Battle-Scarred -- inventory_pricing.cpp) and a
--      StatTrak choice. Capped at 10 per player by the host.
CREATE TABLE IF NOT EXISTS trade_wants (
    want_id       BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    steam_id      BIGINT UNSIGNED NOT NULL,
    definition_id BIGINT UNSIGNED NOT NULL,
    wear_min      DOUBLE          NOT NULL DEFAULT 0,
    wear_max      DOUBLE          NOT NULL DEFAULT 1,
    stattrak      TINYINT         NOT NULL DEFAULT -1 COMMENT '-1 any, 0 must not be StatTrak, 1 must be',
    created_at    BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (want_id),
    KEY ix_trade_wants_owner (steam_id),
    KEY ix_trade_wants_definition (definition_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 11d. trade_no_offers -- items a player wants no offers for. Keyed by
--      OWNER on purpose: every reader joins a row to the item's LIVE owner,
--      so when the item changes hands the row simply stops matching, and
--      accept_trade deletes the rows for the items it moved. The host
--      refuses an offer that asks for a listed item, and the Looking-for
--      matcher never shows one.
CREATE TABLE IF NOT EXISTS trade_no_offers (
    steam_id   BIGINT UNSIGNED NOT NULL,
    item_id    BIGINT UNSIGNED NOT NULL,
    created_at BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (steam_id, item_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 12. market_listings
CREATE TABLE IF NOT EXISTS market_listings (
    listing_id      BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    seller_steam_id BIGINT UNSIGNED NOT NULL,
    item_id         BIGINT UNSIGNED NOT NULL,
    price           INT     NOT NULL DEFAULT 0 COMMENT 'Wallet credits',
    listed_at       BIGINT  NOT NULL DEFAULT 0,
    expires_at      BIGINT  NOT NULL DEFAULT 0,
    status          TINYINT NOT NULL DEFAULT 0 COMMENT '0=active, 1=sold, 2=cancelled, 3=expired',
    PRIMARY KEY (listing_id),
    KEY ix_market_listings_seller (seller_steam_id),
    KEY ix_market_listings_item (item_id),
    KEY ix_market_listings_status (status),
    CONSTRAINT fk_market_listings_seller FOREIGN KEY (seller_steam_id) REFERENCES players (steam_id),
    CONSTRAINT fk_market_listings_item FOREIGN KEY (item_id) REFERENCES item_instances (item_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 13. market_sales
CREATE TABLE IF NOT EXISTS market_sales (
    sale_id         BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    listing_id      BIGINT UNSIGNED NOT NULL,
    buyer_steam_id  BIGINT UNSIGNED NOT NULL,
    seller_steam_id BIGINT UNSIGNED NOT NULL,
    price           INT    NOT NULL DEFAULT 0,
    sold_at         BIGINT NOT NULL DEFAULT 0,
    PRIMARY KEY (sale_id),
    KEY ix_market_sales_listing (listing_id),
    KEY ix_market_sales_buyer (buyer_steam_id),
    CONSTRAINT fk_market_sales_listing FOREIGN KEY (listing_id) REFERENCES market_listings (listing_id),
    CONSTRAINT fk_market_sales_buyer FOREIGN KEY (buyer_steam_id) REFERENCES players (steam_id),
    CONSTRAINT fk_market_sales_seller FOREIGN KEY (seller_steam_id) REFERENCES players (steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 14. ownership_history — permanent append-only ownership log
CREATE TABLE IF NOT EXISTS ownership_history (
    history_id     BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    item_id        BIGINT UNSIGNED NOT NULL,
    previous_owner BIGINT UNSIGNED DEFAULT NULL COMMENT 'NULL = item newly created',
    new_owner      BIGINT UNSIGNED NOT NULL,
    changed_at     BIGINT      NOT NULL DEFAULT 0,
    reason         VARCHAR(32) NOT NULL DEFAULT 'unknown' COMMENT 'trade, market_sale, admin_spawn, case_opening, trade_up, migration',
    PRIMARY KEY (history_id),
    KEY ix_ownership_history_item (item_id),
    KEY ix_ownership_history_owner (new_owner),
    KEY ix_ownership_history_changed (changed_at),
    CONSTRAINT fk_ownership_history_item FOREIGN KEY (item_id) REFERENCES item_instances (item_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 15. player_elo — competitive skill rating (EloService; src/elo_service.cpp).
--     One row per player, created at the starting rating (1000) the first
--     time a match report mentions them. Rank tiers are DISPLAY-ONLY and
--     derived from skill_rating on read (rank_tier_for_rating) — never stored.
--     Deliberately no FK to players: rows arrive from game-server match
--     reports, which must never fail on a Steam id the launcher has not
--     registered (yet).
CREATE TABLE IF NOT EXISTS player_elo (
    steam_id                 BIGINT UNSIGNED NOT NULL COMMENT 'Steam64 ID',
    skill_rating             INT    NOT NULL DEFAULT 1000 COMMENT 'Never below 0',
    placement_matches_played INT    NOT NULL DEFAULT 0 COMMENT 'Rating hidden from UIs until 10',
    last_updated             BIGINT NOT NULL DEFAULT 0 COMMENT 'Epoch seconds',
    PRIMARY KEY (steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 15a. player_elo_wingman — the Wingman skill rating (added 24 Sep 2026).
--      Exactly the same shape and rules as player_elo: starts at 1000, ten
--      placement matches before it is shown, the same calculation. Kept in its
--      own table so a Wingman map never moves the competitive rating. The
--      launcher's Rankings page has a Competitive / Wingman switch for the two
--      ladders.
CREATE TABLE IF NOT EXISTS player_elo_wingman (
    steam_id                 BIGINT UNSIGNED NOT NULL COMMENT 'Steam64 ID',
    skill_rating             INT    NOT NULL DEFAULT 1000 COMMENT 'Never below 0',
    placement_matches_played INT    NOT NULL DEFAULT 0 COMMENT 'Rating hidden from UIs until 10',
    last_updated             BIGINT NOT NULL DEFAULT 0 COMMENT 'Epoch seconds',
    PRIMARY KEY (steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 16. elo_history — APPEND-ONLY per-map Elo audit trail for debugging bad
--     calculations. Rows are only ever INSERTed, never mutated; the
--     (match_id, steam_id) primary key doubles as the idempotency guard
--     against duplicate match reports. match_id is "<matchid>#m<map_number>"
--     (one Elo update per map of a series).
CREATE TABLE IF NOT EXISTS elo_history (
    match_id            VARCHAR(190)    NOT NULL,
    steam_id            BIGINT UNSIGNED NOT NULL,
    elo_before          INT             NOT NULL,
    elo_after           INT             NOT NULL,
    elo_delta           INT             NOT NULL,
    kills               INT             NOT NULL DEFAULT 0,
    deaths              INT             NOT NULL DEFAULT 0,
    headshots           INT             NOT NULL DEFAULT 0 COMMENT 'Kills that were headshots. 0 on rows written before this column existed, and on reports from a plugin that does not send it -- see the note under the table.',
    damage              INT             NOT NULL DEFAULT 0,
    rounds_won          INT             NOT NULL DEFAULT 0 COMMENT 'Player''s team rounds',
    rounds_lost         INT             NOT NULL DEFAULT 0,
    disconnected        TINYINT(1)      NOT NULL DEFAULT 0,
    was_placement_match TINYINT(1)      NOT NULL DEFAULT 0,
    timestamp           BIGINT          NOT NULL DEFAULT 0 COMMENT 'Epoch seconds',
    map_name            VARCHAR(64)     NOT NULL DEFAULT '' COMMENT 'Raw map the plugin reported, e.g. de_mirage. '' on rows written before this column existed',
    mvps                INT             NOT NULL DEFAULT 0 COMMENT 'Round MVPs on this map (plugin 2.4 and later)',
    mode                VARCHAR(16)     NOT NULL DEFAULT 'competitive' COMMENT 'Which rating the map counted for: competitive or wingman (added 24 Sep 2026)',
    PRIMARY KEY (match_id, steam_id),
    KEY ix_elo_history_player (steam_id, timestamp),
    KEY ix_elo_history_time (timestamp, mode),
    KEY ix_elo_history_mode_time (mode, timestamp)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;


-- 16-leave. elo_leave_penalties — added 6 Dec 2026. One row each time a
--     player loses rating for breaking up a full lobby (ten players in
--     competitive, four in Wingman; a Wingman leave costs Wingman rating)
--     (leaving the map ban, leaving while the server changes map, or never
--     joining the game). penalty_key is "leave#<lobby id>#<steam id>", so the
--     same leave can never take rating twice. The host also makes this table
--     itself the first time it is needed (EloService::apply_leave_penalty).
CREATE TABLE IF NOT EXISTS elo_leave_penalties (
    penalty_key VARCHAR(190)    NOT NULL,
    steam_id    BIGINT UNSIGNED NOT NULL,
    mode        VARCHAR(16)     NOT NULL DEFAULT 'competitive' COMMENT 'Which rating: competitive or wingman',
    amount      INT             NOT NULL DEFAULT 0 COMMENT 'Rating actually taken (less near the minimum)',
    elo_before  INT             NOT NULL DEFAULT 0,
    elo_after   INT             NOT NULL DEFAULT 0,
    created_at  BIGINT          NOT NULL DEFAULT 0 COMMENT 'Epoch seconds',
    PRIMARY KEY (penalty_key),
    KEY ix_elo_leave_penalties_player (steam_id, created_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 16a. MIGRATION for existing databases: elo_history.headshots.
--
--      The profile page's Performance radar shows HS% -- headshots as a
--      percentage of kills. `headshots` existed only in player_stats (table 8,
--      which is a reserved placeholder nothing writes), so there was nowhere to
--      read a per-match or windowed figure from.
--
--      Safe to run on a live database: DEFAULT 0 means no existing row is
--      rewritten and no read breaks. Old rows will report 0 headshots, which
--      the launcher distinguishes from "0%" -- a player whose whole history
--      predates this column shows HS% as unavailable rather than as zero.
--
--      REQUIRES A PLUGIN CHANGE. The column is only ever filled from the
--      per-player entry in a match report (see EloService::apply_map_result),
--      so the game-server plugin must start sending "headshots" alongside
--      "kills" and "damage". Until it does, this column stays 0.
--
--      IF NOT EXISTS makes a second run (or a run on a new database, where the
--      CREATE above already has the column) a no-op on MariaDB. MySQL 8 has no
--      IF NOT EXISTS for ADD COLUMN and rejects the line, which is safe to
--      ignore there.
ALTER TABLE elo_history
    ADD COLUMN IF NOT EXISTS headshots INT NOT NULL DEFAULT 0
        COMMENT 'Kills that were headshots. 0 on rows written before this column existed.'
    AFTER deaths;

-- 16b. player_discord — the Steam <-> Discord link, as the host last heard it.
--
--      The community Discord bot keeps the link (discord bot\cogs\discord_link.py):
--      the player presses Connect Discord in the launcher and approves on
--      Discord. Since 11 Nov 2026 the HOST saves what the bot tells it here,
--      whenever a launcher asks about a link (through the host, never the bot
--      directly) and once a day for every proven link
--      (src/discord_link_host.cpp). The launcher never sees the Discord client
--      secret, an authorisation code or an access token.
--
--      WHY THE HOST KEEPS IT. So a ban can be matched to the right Discord
--      account even when the bot's own record is wrong or gone: GET /v1/bot/bans
--      sends discord_user_id as "discordId", and the bot uses it as a backup.
--      So a row is NEVER deleted: an unlink sets unlinked_at and keeps the id,
--      and discord_user_id is deliberately not UNIQUE (the old row of a Discord
--      account that moved to another Steam account is kept too). The host's
--      migrations drop the old uq_player_discord_user key on older databases.
--
--      `discord_user_id` is a snowflake — a 64-bit integer that must be stored
--      as one, or as a string. It is NOT safe as a JS number, which is why it
--      crosses the bridge as text.
--
--      `last_confirmed_at` is when the bot last said this link was there;
--      `unlinked_at` is when the host first heard it was gone (0 = linked).
--      `discord_global_name` and `guild_nickname_synced_at` are not written yet.
CREATE TABLE IF NOT EXISTS player_discord (
    steam_id                 BIGINT UNSIGNED NOT NULL COMMENT 'Steam64 ID',
    discord_user_id          BIGINT UNSIGNED NOT NULL COMMENT 'Discord snowflake',
    discord_username         VARCHAR(64)  NOT NULL DEFAULT '' COMMENT 'For display only; Discord usernames change',
    discord_global_name      VARCHAR(64)  NOT NULL DEFAULT '' COMMENT 'The display name, where one is set',
    linked_at                BIGINT       NOT NULL DEFAULT 0 COMMENT 'Epoch seconds',
    guild_nickname_synced_at BIGINT       NOT NULL DEFAULT 0 COMMENT 'Epoch seconds; 0 = never',
    last_confirmed_at        BIGINT       NOT NULL DEFAULT 0 COMMENT 'Epoch seconds the bot last confirmed the link',
    unlinked_at              BIGINT       NOT NULL DEFAULT 0 COMMENT 'Epoch seconds; 0 = still linked',
    PRIMARY KEY (steam_id),
    KEY ix_player_discord_user (discord_user_id),
    CONSTRAINT fk_player_discord_owner FOREIGN KEY (steam_id) REFERENCES players (steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 17. admin_whitelist — the ONLY source of admin authority. Every privileged
--     service request re-reads the sender's row (per-capability flags);
--     launcher builds, config tokens and client-reported roles are never
--     trusted. Manage rows with plain SQL (INSERT/UPDATE/DELETE).
CREATE TABLE IF NOT EXISTS admin_whitelist (
    steam_id             BIGINT UNSIGNED NOT NULL COMMENT 'Steam64 ID of the admin',
    can_spawn_items      TINYINT(1) NOT NULL DEFAULT 0 COMMENT 'Grant items into any inventory',
    can_ban_players      TINYINT(1) NOT NULL DEFAULT 0 COMMENT 'Ban / unban accounts',
    can_manage_invites   TINYINT(1) NOT NULL DEFAULT 0 COMMENT 'Generate / revoke invite codes',
    can_moderate_reports TINYINT(1) NOT NULL DEFAULT 0 COMMENT 'View / resolve player reports',
    can_credit_wallet    TINYINT(1) NOT NULL DEFAULT 0 COMMENT 'Credit money into any wallet; edit the season reward table (see 31a)',
    odds_boost           TINYINT(1) NOT NULL DEFAULT 1 COMMENT 'This admin''s own toggle for the boosted unbox profile; ANDed with host_settings.admin_odds_enabled',
    added_by             BIGINT UNSIGNED NOT NULL DEFAULT 0,
    added_at             BIGINT NOT NULL DEFAULT 0 COMMENT 'Epoch seconds',
    note                 VARCHAR(128) NOT NULL DEFAULT '',
    PRIMARY KEY (steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- The main owner: everybody else is put in by them, in the launcher. PUT YOUR
-- OWN SteamID64 HERE in place of 76561190000000001 (which is nobody). The host
-- does the same at start (admin_seed.hpp).
INSERT IGNORE INTO admin_whitelist
    (steam_id, can_spawn_items, can_ban_players, can_manage_invites, can_moderate_reports, added_by, added_at, note)
VALUES
    (76561190000000001, 1, 1, 1, 1, 0, UNIX_TIMESTAMP(), 'main owner');

-- 18. admin_audit_log — APPEND-ONLY audit trail for every privileged action
--     (who, what, target, when + detail). Rows are only ever INSERTed.
CREATE TABLE IF NOT EXISTS admin_audit_log (
    audit_id        BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    actor_steam_id  BIGINT UNSIGNED NOT NULL COMMENT 'Admin who performed the action',
    action          VARCHAR(32) NOT NULL COMMENT 'spawn_items, ban, unban, invite_create, invite_revoke, report_resolve, list_players, ...',
    target_steam_id BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT '0 = no player target',
    detail          VARCHAR(1024) NOT NULL DEFAULT '' COMMENT 'Items granted, ban reason, code, ...',
    created_at      BIGINT NOT NULL DEFAULT 0 COMMENT 'Epoch seconds',
    PRIMARY KEY (audit_id),
    KEY ix_admin_audit_actor (actor_steam_id, created_at),
    KEY ix_admin_audit_target (target_steam_id, created_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 19. player_bans — active = lifted_at 0 AND (expires_at 0 OR expires_at > now).
--     Enforced server-side at login (invsvc load) and on every service action;
--     rows are never deleted, unban sets lifted_at/lifted_by.
--     scope says WHERE the ban bites: 'all' (the account), 'launcher' (backend
--     and inventory only — the player can still be told why) or 'matchmaking'
--     (may use the launcher, may not search for a game). Separated so a
--     wrongly-applied search ban can be lifted without unbanning the account.
CREATE TABLE IF NOT EXISTS player_bans (
    ban_id     BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    steam_id   BIGINT UNSIGNED NOT NULL COMMENT 'Banned Steam64 ID',
    reason     VARCHAR(255) NOT NULL DEFAULT '',
    scope      VARCHAR(16) NOT NULL DEFAULT 'all' COMMENT 'all | launcher | matchmaking',
    banned_by  BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'Admin Steam64 ID',
    created_at BIGINT NOT NULL DEFAULT 0 COMMENT 'Epoch seconds',
    expires_at BIGINT NOT NULL DEFAULT 0 COMMENT '0 = permanent',
    lifted_at  BIGINT NOT NULL DEFAULT 0 COMMENT '0 = still active',
    lifted_by  BIGINT UNSIGNED NOT NULL DEFAULT 0,
    PRIMARY KEY (ban_id),
    KEY ix_player_bans_steam (steam_id, lifted_at),
    KEY ix_player_bans_open (lifted_at, expires_at) COMMENT 'The Discord bot ban list (10 Nov 2026)'
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 20. invite_codes — signup gate; single-use by default (max_uses set at
--     generation). Validated server-side on first login of a new Steam id.
CREATE TABLE IF NOT EXISTS invite_codes (
    code       VARCHAR(32) NOT NULL,
    created_by BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'Admin Steam64 ID',
    created_at BIGINT NOT NULL DEFAULT 0 COMMENT 'Epoch seconds',
    max_uses   INT NOT NULL DEFAULT 1,
    use_count  INT NOT NULL DEFAULT 0,
    revoked_at BIGINT NOT NULL DEFAULT 0 COMMENT '0 = live',
    expires_at BIGINT NOT NULL DEFAULT 0 COMMENT 'Idle deadline (epoch seconds). 0 = none',
    for_steam_id BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'Only this Steam64 ID may redeem it (Discord bot codes). 0 = anyone',
    PRIMARY KEY (code)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 21. invite_redemptions — who consumed which code, when. One redemption per
--     steam id. No FK to players: written BEFORE the player row exists.
CREATE TABLE IF NOT EXISTS invite_redemptions (
    redemption_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    code          VARCHAR(32) NOT NULL,
    steam_id      BIGINT UNSIGNED NOT NULL,
    redeemed_at   BIGINT NOT NULL DEFAULT 0 COMMENT 'Epoch seconds',
    PRIMARY KEY (redemption_id),
    UNIQUE KEY uq_invite_redemptions_steam (steam_id),
    KEY ix_invite_redemptions_code (code)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 22. player_reports — backend-backed player reports (replaces the old
--     local-only demo reports). Resolved by admins with can_moderate_reports.
CREATE TABLE IF NOT EXISTS player_reports (
    report_id         BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    reporter_steam_id BIGINT UNSIGNED NOT NULL,
    subject_steam_id  BIGINT UNSIGNED NOT NULL,
    reason            VARCHAR(512) NOT NULL DEFAULT '',
    created_at        BIGINT NOT NULL DEFAULT 0 COMMENT 'Epoch seconds',
    resolved_at       BIGINT NOT NULL DEFAULT 0 COMMENT '0 = open',
    resolved_by       BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'Admin Steam64 ID',
    match_id          VARCHAR(190) NOT NULL DEFAULT '' COMMENT 'elo_history.match_id when filed from a match scoreboard (added 22 Sep 2026)',
    PRIMARY KEY (report_id),
    KEY ix_player_reports_open (resolved_at, created_at),
    KEY ix_player_reports_subject (subject_steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 22b. chat_messages — what players typed (9 Dec 2026), kept 7 days for
--      abusive chat reports (include/csgo_project/report_chat.hpp).
--      source 'game' comes from the game server plugin (chatlog.sp), 'lobby'
--      from the launcher's veto team chat. Cleared by host_upkeep.cpp.
CREATE TABLE IF NOT EXISTS chat_messages (
    id        BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    at        BIGINT NOT NULL DEFAULT 0 COMMENT 'Epoch seconds',
    steam_id  BIGINT UNSIGNED NOT NULL,
    name      VARCHAR(64) NOT NULL DEFAULT '',
    source    VARCHAR(16) NOT NULL DEFAULT '',
    team_only TINYINT NOT NULL DEFAULT 0,
    match_id  VARCHAR(190) NOT NULL DEFAULT '',
    map       VARCHAR(64) NOT NULL DEFAULT '',
    server    VARCHAR(64) NOT NULL DEFAULT '',
    text      VARCHAR(400) NOT NULL DEFAULT '',
    PRIMARY KEY (id),
    KEY ix_chat_messages_player (steam_id, at),
    KEY ix_chat_messages_at (at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 22c. player_report_chat — the reported player's newest chat messages,
--      copied onto an abusive chat report when it is filed (9 Dec 2026), so
--      they stay with the report after chat_messages is cleared.
CREATE TABLE IF NOT EXISTS player_report_chat (
    id        BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    report_id BIGINT UNSIGNED NOT NULL,
    at        BIGINT NOT NULL DEFAULT 0 COMMENT 'Epoch seconds',
    name      VARCHAR(64) NOT NULL DEFAULT '',
    source    VARCHAR(16) NOT NULL DEFAULT '',
    team_only TINYINT NOT NULL DEFAULT 0,
    match_id  VARCHAR(190) NOT NULL DEFAULT '',
    map       VARCHAR(64) NOT NULL DEFAULT '',
    text      VARCHAR(400) NOT NULL DEFAULT '',
    PRIMARY KEY (id),
    KEY ix_player_report_chat_report (report_id, at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 23. shop_seasons — one row per season, written the first time a launcher
--     sees that season. The window is DERIVED from the calendar (first Friday
--     of a month to the first Friday of the next, 00:00 UTC — see
--     include/csgo_project/season.hpp), not decided here; the row exists so
--     season-scoped data has a key to hang off and so a finished season stays
--     answerable after the arithmetic that produced it has moved on.
--     THE WINDOW IS DERIVED UNTIL SOMEBODY DECIDES OTHERWISE. `overridden`
--     is the whole of that: 0 means this row is a RECORD of what the calendar
--     said and ensure_season keeps re-asserting it, 1 means an admin moved it
--     and the calendar must never write over it again. Everything that asks
--     "which season is it?" looks for a stored window containing the instant
--     first, and falls back to the arithmetic -- so a launcher that cannot
--     reach the backend still counts down to the right first Friday, which is
--     the honest degradation rather than a blank clock.
CREATE TABLE IF NOT EXISTS shop_seasons (
    season_number INT    NOT NULL COMMENT 'Season 1 begins on the first Friday of January 2026',
    starts_at     BIGINT NOT NULL DEFAULT 0 COMMENT 'Epoch seconds. 00:00 UTC on a Friday unless an admin moved it.',
    ends_at       BIGINT NOT NULL DEFAULT 0 COMMENT 'Epoch seconds; the next season starts here',
    created_at    BIGINT NOT NULL DEFAULT 0 COMMENT 'When this row was first written',
    overridden    TINYINT(1) NOT NULL DEFAULT 0 COMMENT '1 = an admin set this window; the calendar must not overwrite it',
    updated_by    BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'Admin Steam64 ID; 0 = derived',
    updated_at    BIGINT NOT NULL DEFAULT 0 COMMENT 'Epoch seconds; 0 = never edited',
    display_name  VARCHAR(64) NOT NULL DEFAULT '' COMMENT 'What players are shown. EMPTY = derive it from season_number, which is the normal case.',
    PRIMARY KEY (season_number)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 24. shop_rotation — what the shop stocks, per season, chosen by an admin.
--     No rows for a season means "not stocked yet" and the launcher falls back
--     to its built-in shelf (kShopCatalog in src/bridge_commands.cpp), which is
--     what every season before this table existed did. The shop draws at most
--     four rows of kind 'case' and four of kind 'capsule'.
--
--     THE PRICE IS NOT STORED HERE, THE OFFSET IS. What a container is worth
--     is a fact assets/price_sheet.tsv already knows, so the shelf price is
--     computed at read time from the sheet and price_offset_percent, and it
--     follows the sheet the moment the sheet is regenerated. `price` survives
--     only as the fallback for a container the sheet cannot value at all.
CREATE TABLE IF NOT EXISTS shop_rotation (
    season_number INT          NOT NULL,
    kind          VARCHAR(16)  NOT NULL COMMENT '''case'' or ''capsule'' — which section it is drawn in',
    slot          INT          NOT NULL DEFAULT 0 COMMENT 'Display order within the kind',
    item_name     VARCHAR(255) NOT NULL COMMENT 'Item catalog display name; resolved before it sells, and the key the price sheet is looked up by',
    price         INT          NOT NULL DEFAULT 0 COMMENT 'US cents, as computed when the row was saved. FALLBACK ONLY: read when the price sheet has no row for item_name.',
    price_offset_percent INT   NOT NULL DEFAULT 0 COMMENT 'The admin nudge off the sheet value, -10..+10. 0 = the sheet price exactly.',
    PRIMARY KEY (season_number, kind, slot)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 24a. MIGRATIONS for an existing database. InventoryRepository::ensure_schema
--      applies these automatically on host startup (see kMigrationStatements);
--      they are repeated here for an operator applying this file by hand, and
--      because CREATE TABLE IF NOT EXISTS above does nothing to a table that
--      already exists. Safe to re-run.
ALTER TABLE players       ADD COLUMN IF NOT EXISTS wallet_balance_cents BIGINT NOT NULL DEFAULT 2500;
-- 1a. players.bio — the profile blurb.
--
--     PUBLIC BY DEFINITION: anybody who can open a profile can read it, which
--     is the whole point of writing one and also the reason it is the first
--     field in this database a player can use to abuse another. It is capped
--     at 240 characters, trimmed of surrounding whitespace, and stripped of
--     control characters before storage; an admin with the ban capability can
--     clear one, and doing so is written to the audit log like every other
--     moderation action.
--
--     Empty is the normal state and is not a missing value: it means the
--     player has not written one, and the profile page simply omits the block.
ALTER TABLE players       ADD COLUMN IF NOT EXISTS bio VARCHAR(240) NOT NULL DEFAULT '';
-- 1b. players.socials (19 Nov 2026): the launcher's Socials page.
ALTER TABLE players       ADD COLUMN IF NOT EXISTS socials VARCHAR(600) NOT NULL DEFAULT '';
ALTER TABLE shop_rotation ADD COLUMN IF NOT EXISTS price_offset_percent INT    NOT NULL DEFAULT 0;
ALTER TABLE elo_history   ADD COLUMN IF NOT EXISTS headshots            INT    NOT NULL DEFAULT 0;
ALTER TABLE elo_history   ADD COLUMN IF NOT EXISTS mvps                 INT    NOT NULL DEFAULT 0;
ALTER TABLE elo_history   ADD COLUMN IF NOT EXISTS map_name             VARCHAR(64) NOT NULL DEFAULT '';
-- Which rating a map counted for (24 Sep 2026). Older rows are 'competitive',
-- which is right: before this change a Wingman map moved the competitive rating.
ALTER TABLE elo_history   ADD COLUMN IF NOT EXISTS mode                 VARCHAR(16) NOT NULL DEFAULT 'competitive';
-- The chosen name (27 Sep 2026), the country (added by StatsService, see
-- section 40), the game file key and the invite code deadline. All in the
-- CREATEs above as well.
ALTER TABLE players        ADD COLUMN IF NOT EXISTS display_name            VARCHAR(48) NOT NULL DEFAULT '';
ALTER TABLE players        ADD COLUMN IF NOT EXISTS display_name_changed_at BIGINT      NOT NULL DEFAULT 0;
ALTER TABLE players        ADD COLUMN IF NOT EXISTS steam_avatar_url        VARCHAR(190) NOT NULL DEFAULT '';
ALTER TABLE players        ADD COLUMN IF NOT EXISTS steam_avatar_checked_at BIGINT      NOT NULL DEFAULT 0;
ALTER TABLE players        ADD COLUMN IF NOT EXISTS country                 CHAR(2)     NOT NULL DEFAULT '';
ALTER TABLE item_instances ADD COLUMN IF NOT EXISTS gc_item_id              BIGINT UNSIGNED NOT NULL DEFAULT 0;
ALTER TABLE invite_codes   ADD COLUMN IF NOT EXISTS expires_at              BIGINT      NOT NULL DEFAULT 0;

-- 25a. shop_flash_rounds.price_offset_percent -- a flash round is priced off
--      the sheet now, like everything else in the shop.
--
--      It used to be an absolute figure an operator typed, which was the last
--      hand-typed price left in the shop and had the same problem every other
--      one had: it does not follow the sheet, so it silently rots. 0 on every
--      existing row means "the sheet price exactly", which is not what those
--      rounds were sold at -- so `price` is kept and is read as the FALLBACK
--      for a container the sheet cannot value, exactly as shop_rotation.price
--      already is. A round written before this column keeps quoting what it
--      was scheduled at until it ends.
--
--      IF EXISTS because on a new database the table does not exist yet here:
--      it is created just below, with the column.
ALTER TABLE IF EXISTS shop_flash_rounds ADD COLUMN IF NOT EXISTS price_offset_percent INT NOT NULL DEFAULT 0;

-- 23a. shop_seasons: an admin-settable window.
--
--      Every existing row was written from the calendar, so overridden = 0 is
--      the correct default for all of them and nothing changes until somebody
--      edits one.
ALTER TABLE shop_seasons ADD COLUMN IF NOT EXISTS overridden TINYINT(1)      NOT NULL DEFAULT 0;
ALTER TABLE shop_seasons ADD COLUMN IF NOT EXISTS updated_by BIGINT UNSIGNED NOT NULL DEFAULT 0;
ALTER TABLE shop_seasons ADD COLUMN IF NOT EXISTS updated_at BIGINT          NOT NULL DEFAULT 0;

-- 23b. shop_seasons: an admin-settable NAME.
--
--      Empty on every existing row, and empty is not a missing value -- it is
--      the instruction to derive the name from season_number the way the
--      launcher always has ("Season Beta", "Season 1", ...). So nothing is
--      renamed by this migration, and clearing a name later puts a season back
--      under the derived one rather than leaving it nameless.
--
--      A NAME IS NOT A WINDOW. It carries no `overridden` flag of its own and
--      is not frozen by a paid season: what a season is CALLED does not decide
--      which matches counted or which shelf was on sale, so an operator may
--      fix a typo in the name of a season whose rewards have already been paid.
ALTER TABLE shop_seasons ADD COLUMN IF NOT EXISTS display_name VARCHAR(64) NOT NULL DEFAULT '';

-- 25. shop_flash_rounds — limited-stock, time-boxed offers.
--     stock_sold is a count across EVERY player on this backend: the scarcity
--     is global, which is why it lives in one row and is claimed under a row
--     lock (InventoryRepository::claim_flash_stock) rather than counted
--     anywhere a client could reach.
CREATE TABLE IF NOT EXISTS shop_flash_rounds (
    flash_id      BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    season_number INT             NOT NULL DEFAULT 0,
    item_name     VARCHAR(255)    NOT NULL,
    price         INT             NOT NULL DEFAULT 0 COMMENT 'US cents, as computed when the row was saved. FALLBACK ONLY: read when the price sheet has no row for item_name.',
    price_offset_percent INT      NOT NULL DEFAULT 0 COMMENT 'The admin nudge off the sheet value, -35..+35. Wider than the shelf''s band because being well under the sheet is the point of a flash round.',
    stock_total   INT             NOT NULL DEFAULT 0 COMMENT 'Global cap across all players',
    stock_sold    INT             NOT NULL DEFAULT 0,
    starts_at     BIGINT          NOT NULL DEFAULT 0 COMMENT 'Epoch seconds',
    ends_at       BIGINT          NOT NULL DEFAULT 0 COMMENT 'Epoch seconds',
    created_by    BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'Admin Steam64 ID',
    created_at    BIGINT          NOT NULL DEFAULT 0,
    cancelled_at  BIGINT          NOT NULL DEFAULT 0 COMMENT '0 = live',
    PRIMARY KEY (flash_id),
    KEY ix_shop_flash_window (cancelled_at, starts_at, ends_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 26. shop_flash_purchases — who took which unit, and when. Not what enforces
--     the cap (stock_sold does, under the lock) but the record that says where
--     the cap went, which is the question asked the moment a round sells out in
--     nine seconds.
CREATE TABLE IF NOT EXISTS shop_flash_purchases (
    purchase_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    flash_id    BIGINT UNSIGNED NOT NULL,
    steam_id    BIGINT UNSIGNED NOT NULL,
    bought_at   BIGINT          NOT NULL DEFAULT 0 COMMENT 'Epoch seconds',
    PRIMARY KEY (purchase_id),
    KEY ix_shop_flash_purchases_round (flash_id, bought_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- ============================================================================
-- END-OF-SEASON RANK REWARDS (27-30) and the WALLET LEDGER (31).
--
-- A season ends and every player who played it is paid: a bundle of cases
-- drawn from price bands, plus money, decided by the rank tier they finished
-- at. Four tables, and each of them exists for one reason:
--
--   27 season_reward_tiers  — THE POLICY. What a tier is worth, right now.
--   28 season_reward_bands  — what "cheap", "medium" and "expensive" mean, in
--                             the price sheet's own unit.
--   29 season_reward_grants — THE LEDGER. What was actually paid, to whom,
--                             for which season. Its primary key IS the
--                             idempotency guarantee.
--   30 season_reward_runs   — one row per closed season, so a second launcher
--                             can tell a run is already in flight and an
--                             admin can see "412/412 granted".
--
-- WHY THE POLICY AND THE LEDGER ARE SEPARATE TABLES. An admin editing the
-- reward table must not retroactively change what a finished season paid, and
-- a season paid out under last month's numbers must stay answerable after the
-- numbers move. So 27/28 are global and mutable — "the current policy" — and
-- 29 records the tier, the rating, the money and the exact cases rolled, which
-- is what a dispute is settled against.
--
-- WHY THERE IS NO SCHEDULER. Season boundaries are OBSERVED, never scheduled
-- (see include/csgo_project/season.hpp): the shop learns a new season
-- started when a launcher asks for it. The rollover is therefore lazy and
-- idempotent — kicked by whichever launcher first notices, safe when ten
-- notice at once, and safe when nobody is online for a week afterwards. Every
-- guarantee that makes that work is one of the keys below.
-- ============================================================================

-- ----------------------------------------------------------------------------
-- 27. season_reward_tiers — what each rank tier is paid, in cases and money.
--
--     Keyed by the tier STRING, because tiers are display-only and derived on
--     read (cs::rank_tier_for_rating; see the note on table 15). There is no
--     tier id to key on and there must never be one — a stored tier is a
--     rating snapshot that stops agreeing with the rating.
--
--     MONEY IS IN US CENTS, the same unit players.wallet_balance_cents and
--     assets/price_sheet.tsv are in. The panel this was specified from is
--     written in pounds; the numbers below are those figures x100 in the
--     canonical unit. Nothing stores GBP and nothing converts at grant time —
--     conversion is a display concern and happens on the wire, in set_money.
--
--     Seeded with INSERT IGNORE so a fresh database pays correctly without an
--     admin ever opening the panel, and so re-applying this file never undoes
--     an edit they made.
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS season_reward_tiers (
    tier            VARCHAR(8)      NOT NULL COMMENT 'cs::rank_tier_for_rating output: Star, A1..A3, B1..B3, C1..C3, D1..D3, E1..E3',
    expensive_cases INT             NOT NULL DEFAULT 0 COMMENT 'How many cases from the expensive band',
    medium_cases    INT             NOT NULL DEFAULT 0,
    cheap_cases     INT             NOT NULL DEFAULT 0,
    money_cents     BIGINT          NOT NULL DEFAULT 0 COMMENT 'US cents, the wallet''s unit',
    updated_by      BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'Admin Steam64 ID; 0 = seeded',
    updated_at      BIGINT          NOT NULL DEFAULT 0 COMMENT 'Epoch seconds',
    PRIMARY KEY (tier)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

INSERT IGNORE INTO season_reward_tiers
    (tier, expensive_cases, medium_cases, cheap_cases, money_cents, updated_by, updated_at)
VALUES
    ('Star', 2, 5, 10, 5000, 0, 0),
    ('A1',   1, 5,  8, 3000, 0, 0),
    ('A2',   1, 5,  8, 2000, 0, 0),
    ('A3',   1, 5,  8, 1500, 0, 0),
    ('B1',   1, 4,  8, 1500, 0, 0),
    ('B2',   0, 5,  8, 1500, 0, 0),
    ('B3',   0, 5,  6, 1000, 0, 0),
    ('C1',   0, 5,  5,  500, 0, 0),
    ('C2',   0, 5,  4,  500, 0, 0),
    ('C3',   0, 4,  4,  500, 0, 0),
    ('D1',   0, 3,  4,    0, 0, 0),
    ('D2',   0, 2,  4,    0, 0, 0),
    ('D3',   0, 1,  4,    0, 0, 0),
    ('E1',   0, 0,  4,    0, 0, 0),
    ('E2',   0, 0,  3,    0, 0, 0),
    ('E3',   0, 0,  2,    0, 0, 0);

-- ----------------------------------------------------------------------------
-- 28. season_reward_bands — what a "cheap" case is, in cents.
--
--     Half-open [min_cents, max_cents): a case at exactly 500 is medium, not
--     cheap, and the boundary belongs to exactly one band on exactly one side.
--     A case priced at or above the top band's ceiling, or that the price
--     sheet cannot value at all, is in NO band and simply never rolls — the
--     alternative is a reward table that quietly hands out knives.
--
--     THE SHEET PRICE, NOT THE SHOP PRICE. Bands are read against
--     InventoryPricing::sheet_cents_for_key, deliberately without the shop's
--     +/-10% admin offset: what a case is worth is not what this month's
--     merchandising decided to charge for it.
--
--     sort_order exists so the three bands can be shown and validated in
--     price order without sorting on the name, which is a word.
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS season_reward_bands (
    band       VARCHAR(16)     NOT NULL COMMENT 'cheap | medium | expensive',
    sort_order INT             NOT NULL DEFAULT 0 COMMENT 'Cheapest first',
    min_cents  BIGINT          NOT NULL DEFAULT 0 COMMENT 'Inclusive lower bound, US cents',
    max_cents  BIGINT          NOT NULL DEFAULT 0 COMMENT 'EXCLUSIVE upper bound, US cents',
    updated_by BIGINT UNSIGNED NOT NULL DEFAULT 0,
    updated_at BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (band)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

INSERT IGNORE INTO season_reward_bands (band, sort_order, min_cents, max_cents, updated_by, updated_at)
VALUES
    ('cheap',     0,    0,  500, 0, 0),
    ('medium',    1,  500, 1000, 0, 0),
    ('expensive', 2, 1000, 2000, 0, 0);

-- ----------------------------------------------------------------------------
-- 29. season_reward_grants — THE LEDGER, and the whole of the once-only
--     guarantee.
--
--     PRIMARY KEY (season_number, steam_id) is not an index, it is the rule:
--     one payout per player per season, enforced by the database rather than
--     by anything a launcher believes. Ten launchers noticing the same season
--     boundary at the same instant produce one winning INSERT each and fifteen
--     duplicate-key refusals, and every refusal is correct behaviour.
--
--     cases_json IS THE ROLL, WRITTEN DOWN BEFORE IT IS PAID. A retry after a
--     crash re-grants the SAME cases rather than rolling again, because a
--     player whose grant failed halfway must not end up with a better or worse
--     bundle than the one already recorded against their name.
--
--     ITEMS AND MONEY COMPLETE SEPARATELY. The order is: write this row, grant
--     the cases, credit the wallet. A crash between the two leaves items_granted
--     set and money_credited clear, and the retry credits only what is still
--     owed. One flag each rather than one status, because "partly paid" is a
--     real state and a status enum that cannot express it is how a retry
--     double-credits.
--
--     status: 0 = claimed (row inserted, work unfinished)
--             1 = complete
--             2 = failed (see `error`; the run continues past it)
--             3 = skipped — banned, or still in placements, and `error` says
--                 which. Recorded rather than omitted so an admin can answer
--                 "why did I not get paid?" without reading the code.
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS season_reward_grants (
    season_number   INT             NOT NULL,
    steam_id        BIGINT UNSIGNED NOT NULL,
    tier            VARCHAR(8)      NOT NULL DEFAULT '' COMMENT 'The tier as it was at rollover; never recomputed afterwards',
    rating_at_close INT             NOT NULL DEFAULT 0 COMMENT 'skill_rating read at rollover — what the tier was derived from',
    money_cents     BIGINT          NOT NULL DEFAULT 0,
    cases_json      TEXT            COMMENT 'The exact catalog names rolled, as a JSON array. A retry re-grants THESE.',
    status          TINYINT         NOT NULL DEFAULT 0 COMMENT '0=claimed, 1=complete, 2=failed, 3=skipped',
    items_granted   TINYINT(1)      NOT NULL DEFAULT 0 COMMENT 'The cases are in their inventory',
    money_credited  TINYINT(1)      NOT NULL DEFAULT 0 COMMENT 'The money is in their wallet',
    error           VARCHAR(255)    NOT NULL DEFAULT '' COMMENT 'Why it failed, or why it was skipped',
    created_at      BIGINT          NOT NULL DEFAULT 0,
    completed_at    BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (season_number, steam_id),
    KEY ix_season_reward_grants_status (season_number, status)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- ----------------------------------------------------------------------------
-- 30. season_reward_runs — one row per closed season.
--
--     Two jobs. It is the LOCK: INSERT IGNORE here is how a launcher claims
--     the run, and losing that insert to another launcher is how it learns to
--     stay out of the way. And it is the RECEIPT the admin panel reads —
--     "Season 7 rewards: 412/412 granted, 0 failed".
--
--     A run whose started_at is old and whose finished_at is still 0 is a
--     CRASHED run, not a live one, and the next launcher to notice takes it
--     over by re-stamping started_at. That take-over is safe precisely because
--     table 29 makes repeating the work harmless.
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS season_reward_runs (
    season_number INT             NOT NULL,
    started_at    BIGINT          NOT NULL DEFAULT 0 COMMENT 'Epoch seconds; re-stamped when a crashed run is taken over',
    finished_at   BIGINT          NOT NULL DEFAULT 0 COMMENT '0 = still running (or crashed)',
    player_count  INT             NOT NULL DEFAULT 0 COMMENT 'Eligible players the run considered',
    granted_count INT             NOT NULL DEFAULT 0,
    failed_count  INT             NOT NULL DEFAULT 0,
    skipped_count INT             NOT NULL DEFAULT 0,
    run_by        BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'Steam64 ID of the launcher/admin that ran it; 0 = automatic',
    error         VARCHAR(255)    NOT NULL DEFAULT '' COMMENT 'Set when the run itself could not proceed (e.g. an empty band)',
    PRIMARY KEY (season_number)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- ----------------------------------------------------------------------------
-- 31. wallet_ledger — every movement of money, and the reason for it.
--
--     The wallet was a single mutable number (players.wallet_balance_cents)
--     with no history at all: a balance that changed and nothing that said
--     why. Two features here needed one. Season rewards must credit exactly
--     once across crashes and competing launchers, and an admin top-up must be
--     answerable to a player who asks where the money came from.
--
--     ref_key IS THE IDEMPOTENCY KEY, and the UNIQUE index on it is what makes
--     "credit this player once" true rather than intended. A season reward's
--     key is 'season:<n>:<steam id>', so a retried rollover collides with its
--     own earlier credit and the second attempt is refused by the database,
--     not by a flag somebody remembered to check. An admin top-up mints a
--     fresh random key, because two identical top-ups a minute apart are two
--     real top-ups.
--
--     balance_after is written inside the same transaction as the UPDATE, so
--     the ledger reconstructs the balance rather than merely commenting on it.
--
--     reason: season_reward, admin_credit, ... — deliberately NOT the
--     ownership_history vocabulary (line 261). Those name why an ITEM moved.
--     Nothing here reuses 'admin' or 'admin_spawn'.
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS wallet_ledger (
    entry_id       BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    steam_id       BIGINT UNSIGNED NOT NULL,
    delta_cents    BIGINT          NOT NULL COMMENT 'Signed. Positive is a credit.',
    balance_after  BIGINT          NOT NULL DEFAULT 0 COMMENT 'The balance this entry produced',
    reason         VARCHAR(32)     NOT NULL DEFAULT '' COMMENT 'season_reward, admin_credit, ...',
    ref_key        VARCHAR(64)     NOT NULL COMMENT 'Idempotency key. UNIQUE: the same credit can never be applied twice.',
    actor_steam_id BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'Admin who caused it; 0 = the system',
    note           VARCHAR(255)    NOT NULL DEFAULT '',
    created_at     BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (entry_id),
    UNIQUE KEY uq_wallet_ledger_ref (ref_key),
    KEY ix_wallet_ledger_player (steam_id, created_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- ----------------------------------------------------------------------------
-- 31a. admin_whitelist.can_credit_wallet — a FIFTH capability.
--
--      Crediting a wallet is not the same authority as granting an item, even
--      though both end up in a player's account. An item grant is visible in
--      an inventory and traceable to a catalog name; money is fungible and
--      buys anything the shop stocks, including whatever the person crediting
--      it just put on the shelf. It gets its own flag so it can be given and
--      taken separately.
--
--      Existing databases: the migration below adds the column and, ONCE (only
--      when the column did not already exist — see
--      InventoryRepository::ensure_schema), backfills it from can_spawn_items,
--      so the people who could already stock the shop are not locked out of a
--      panel that appears in the same build. A flag an operator later removes
--      by hand stays removed; the backfill never runs twice.
-- ----------------------------------------------------------------------------
ALTER TABLE admin_whitelist ADD COLUMN IF NOT EXISTS can_credit_wallet TINYINT(1) NOT NULL DEFAULT 0
    COMMENT 'Credit money into any wallet (admin/wallet-credit)';

-- Fresh installs: the founding admins get it with everything else. INSERT
-- IGNORE above has already created their rows on an existing database, so this
-- is the statement that gives THEM the new flag.
UPDATE admin_whitelist SET can_credit_wallet = 1 WHERE note IN ('seed', 'main owner') AND can_spawn_items = 1;

-- ----------------------------------------------------------------------------
-- 31a-bis. trade_history.player_a_cents / player_b_cents -- money in a trade.
--
--      DEFAULT 0 is exactly right for every existing row: a trade recorded
--      before this column existed carried no money, and 0 says so. That is
--      true of a PENDING one too, so no offer in flight changes meaning when
--      the column appears under it.
-- ----------------------------------------------------------------------------
ALTER TABLE trade_history ADD COLUMN IF NOT EXISTS player_a_cents BIGINT NOT NULL DEFAULT 0
    COMMENT 'Money player_a puts in, in US cents';
ALTER TABLE trade_history ADD COLUMN IF NOT EXISTS player_b_cents BIGINT NOT NULL DEFAULT 0
    COMMENT 'Money player_b puts in, in US cents';

-- 31a-ter. trade_history.cancel_reason -- why a trade cancelled ITSELF.
--
--      '' on every existing row, which is the truth: until storage units
--      could be traded with their contents, only a person could end a trade.
ALTER TABLE trade_history ADD COLUMN IF NOT EXISTS cancel_reason VARCHAR(96) NOT NULL DEFAULT ''
    COMMENT 'Set when a trade cancelled itself (a storage unit''s contents changed)';

-- 31a-quater. Trades overhaul (2026-09-14): expiry, notes, counter offers,
--      and who may send a player offers.
--
--      DEFAULT 0 / '' is right for every RESOLVED row. A PENDING row with
--      expires_at 0 would never expire, so the host backfills those once on
--      the first startup after this migration, to a full 7 days from that
--      startup -- nobody's live offer vanishes on upgrade. Applying this by
--      hand: run the same UPDATE afterwards.
--
--        UPDATE trade_history SET expires_at = UNIX_TIMESTAMP() + 7*86400
--         WHERE status = 0 AND expires_at = 0;
ALTER TABLE trade_history ADD COLUMN IF NOT EXISTS expires_at BIGINT NOT NULL DEFAULT 0
    COMMENT 'When a pending offer stops being one (status 4). 0 only on rows written before the column existed; the host backfills those once.';
ALTER TABLE trade_history ADD COLUMN IF NOT EXISTS note VARCHAR(200) NOT NULL DEFAULT ''
    COMMENT 'Up to 200 characters the sender attached to the offer';
ALTER TABLE trade_history ADD COLUMN IF NOT EXISTS counter_of_trade_id BIGINT UNSIGNED NOT NULL DEFAULT 0
    COMMENT 'The offer this one answered (that row carries status 5), or 0';
ALTER TABLE players ADD COLUMN IF NOT EXISTS offers_from TINYINT NOT NULL DEFAULT 0
    COMMENT 'Who may send this player a trade offer: 0 anyone, 1 friends only, 2 nobody';
ALTER TABLE players ADD COLUMN IF NOT EXISTS wants_reverse_view TINYINT(1) NOT NULL DEFAULT 0
    COMMENT 'Opt-in: the Looking-for tab also shows who is looking for this player''s items';

-- 31b. There are no migrations for tables 27-30.
--
--      They ship complete, in one release, with every column they have ever
--      had -- so there is no database that holds season_reward_grants without
--      money_credited, and an ALTER pretending otherwise would make a column
--      no table has ever lacked look like one a live host might be missing.
--
--      The ALTER above (31a) is the real one: admin_whitelist predates this
--      work by a long way, and CREATE TABLE IF NOT EXISTS does nothing to a
--      table that already exists.

-- ----------------------------------------------------------------------------
-- 32. mint_events — the ledger for item CREATION.
--
--     Same idea as wallet_ledger (table 31) and for the same reason: the thing
--     that matters is not only the balance but how it got there. One row per
--     mint request, written inside the same transaction that consumed the
--     inputs and inserted the results, so an item can never exist without its
--     row and a row can never exist without its item.
--
--     steam_id is the REQUESTER, which is not always the owner: a gift package
--     is opened by one player and its rolls land in other players' accounts.
--
--     odds_profile records which weighting the roll used — 'base' for
--     everybody, 'admin2x' when the host's admin_whitelist named the requester
--     and the x2 multiplier on gold/Covert/Classified applied. It is written
--     down rather than merely applied, so "why does that admin have four
--     knives" is a query.
--
--     top_rarity is the highest rarity produced. 99 is the rare-special
--     sentinel, NOT a rarity: a knife is stored clamped to 6 like a Covert, so
--     without the sentinel the streak detector could not tell them apart.
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS mint_events (
    mint_id        BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    steam_id       BIGINT UNSIGNED NOT NULL COMMENT 'The requester, not necessarily the owner (gifts)',
    kind           VARCHAR(24)     NOT NULL DEFAULT '' COMMENT 'unbox | tradeup | red_tradeup | purchase | gift',
    odds_profile   VARCHAR(16)     NOT NULL DEFAULT 'base' COMMENT 'base | admin2x',
    consumed_count INT             NOT NULL DEFAULT 0,
    produced_count INT             NOT NULL DEFAULT 0,
    top_rarity     TINYINT         NOT NULL DEFAULT 0 COMMENT 'Highest rarity produced; 99 = rare special',
    client_uid     VARCHAR(32)     NULL COMMENT 'The first result uid, for tracing a replay',
    price_cents    BIGINT          NOT NULL DEFAULT 0,
    detail         VARCHAR(255)    NOT NULL DEFAULT '',
    created_at     BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (mint_id),
    KEY ix_mint_events_player (steam_id, created_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- ----------------------------------------------------------------------------
-- 33. integrity_events — the alert table.
--
--     Every refusal on the save path (a client trying to create an item, to
--     rewrite a float or a StatTrak count, or to set its own wallet balance),
--     every implausible item found on a path that still accepts a description
--     from outside the roll, and every statistical oddity the streak detector
--     raises.
--
--     REFUSALS ARE RECORDED, NOT SILENT, on purpose. Silent
--     acceptance-with-correction lets a cheater probe the boundary for free
--     and tells nobody it is happening; the old `save` did exactly that for
--     every field it "fixed".
--
--     kind is one of:
--       refused_new_item     a client save tried to create an instance
--       refused_attr_change  a client save tried to move an immutable field
--       refused_balance      a client save carried balanceCents
--       mint_replay          a mint uid arrived twice (usually benign: a lost
--                            response — logged because a BURST is not)
--       implausible_item     a (definition, rarity, kit, float, StatTrak,
--                            souvenir) tuple no loot list can produce
--       rate_anomaly         a streak whose probability under the compiled
--                            table (or the player's own profile) is below the
--                            threshold. DETECTION ONLY — nothing is undone.
--
--     resolved_at = 0 means open. The launcher's host panel lists open events;
--     the Discord bot polls this table (see docs/MINT_INTEGRITY.md, which
--     documents the schema for that consumer — the bot lives in the
--     CsgoProjectRichPresence repository, not this one).
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS integrity_events (
    event_id    BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    steam_id    BIGINT UNSIGNED NOT NULL,
    kind        VARCHAR(32)     NOT NULL DEFAULT '',
    detail      TEXT            NULL,
    created_at  BIGINT          NOT NULL DEFAULT 0,
    resolved_by BIGINT UNSIGNED NOT NULL DEFAULT 0,
    resolved_at BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (event_id),
    KEY ix_integrity_events_player (steam_id, created_at),
    KEY ix_integrity_events_open (resolved_at, created_at),
    KEY ix_integrity_events_kind (resolved_at, kind) COMMENT 'The numbers dashboard counts open events by kind (10 Nov 2026); on an existing host the upkeep adds it after the drift canary clean-up'
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 33b. No migrations for tables 32-33: they ship complete, in one release,
--      with every column they have ever had.

-- ----------------------------------------------------------------------------
-- 34. economy_epoch — the community's start date, and the wipe that set it.
--
--     ONE ROW, EVER (epoch_id is always 1). Its presence is the marker that
--     the pre-mint cutover has already run, which is why there is no separate
--     "migrated" flag to keep in sync: if the row is here, the wipe happened.
--
--     WHY A WIPE HAPPENED AT ALL. Every item created before the host began
--     minting was created by a CLIENT — the launcher rolled it, or
--     inventory.txt was edited, or a `save` call simply described it. The
--     hardened save path refuses all three now, which fixes the future and
--     leaves the past sitting in item_instances. Those rows are not inert: a
--     pre-mint case is a case, and consuming one to mint a knife would launder
--     a forgery into a host-signed item. So the cutover is a date, and rows
--     that predate it are retired.
--
--     WHAT "RETIRED" MEANS. deleted = 1 and origin = 'pre_mint_retired' on
--     item_instances — a soft delete, never a DELETE (ownership_history
--     references item_instances with no cascade, so a hard delete of anything
--     ever spawned fails the FK and would abort schema setup). The rows stay
--     readable, so "what did this player lose" remains a query, and the wipe
--     is one statement away from being undone:
--
--         UPDATE item_instances SET deleted = 0 WHERE origin = 'pre_mint_retired';
--
--     (their inventories/player_loadouts rows are gone, so a restore also
--     needs the items re-added to inventories — which is why this is an
--     escape hatch and not a supported rollback.)
--
--     retired_items / retired_players are counted BEFORE the update, because
--     afterwards nothing matches deleted = 0 any more and the cost of the
--     cutover would be unrecoverable. See
--     InventoryRepository::establish_economy_epoch.
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS economy_epoch (
    epoch_id        TINYINT UNSIGNED NOT NULL DEFAULT 1,
    established_at  BIGINT NOT NULL DEFAULT 0,
    retired_items   BIGINT NOT NULL DEFAULT 0,
    retired_players BIGINT NOT NULL DEFAULT 0,
    note            VARCHAR(255) NOT NULL DEFAULT '',
    PRIMARY KEY (epoch_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- ----------------------------------------------------------------------------
-- 35. mission_rewards — what a mission pays when an admin has said so.
--
--     The mission board (include/csgo_project/missions.hpp) is a fixed
--     catalog of thirty missions -- fifteen for matches played, fifteen for
--     matches won -- each with a default reward in US cents. This table holds
--     the OVERRIDES: one row per mission an admin has re-priced, keyed by the
--     catalog id. An absent row means the default, so a fresh database pays
--     exactly what the board has always paid and nothing here is seeded.
--
--     THERE IS NO CLAIMS TABLE, deliberately. A claim is a wallet_ledger row
--     (table 31) with reason 'mission' and ref_key 'mission:<steam id>:<id>'.
--     That key is UNIQUE, so the database is what makes "pay this mission
--     once" true -- the same guarantee the season rollover leans on -- and
--     "which missions has this player claimed" is a read of the ledger that
--     paid them. Progress is not stored either: it is COUNTED from elo_history
--     (table 16) WHERE disconnected = 0, played = every such row and won =
--     rounds_won > rounds_lost, so the board can never disagree with the
--     profile page about how many matches somebody has played.
--
--     Mission ids are permanent: renumbering one would re-pay it to everybody
--     who already claimed it under the old number.
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS mission_rewards (
    mission_id   INT             NOT NULL COMMENT 'Catalog id from missions.hpp',
    reward_cents INT             NOT NULL DEFAULT 0 COMMENT 'US cents; 1..100000 (kMaxMissionRewardCents); 0 = the catalog''s (a Stars-only row)',
    reward_stars INT             NULL DEFAULT NULL COMMENT 'Season Pass Stars (6 Nov 2026); NULL = the catalog''s (MissionDef::rewardStars), 0..100 = an admin''s',
    updated_by   BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'Admin Steam64 ID',
    updated_at   BIGINT          NOT NULL DEFAULT 0 COMMENT 'Epoch seconds',
    PRIMARY KEY (mission_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
-- 6 Nov 2026: for a table made before the Season Pass (the host runs the
-- same ALTER itself, kMigrationStatements).
ALTER TABLE mission_rewards ADD COLUMN IF NOT EXISTS reward_stars INT NULL DEFAULT NULL;

-- ---------------------------------------------------------------------------
-- 36. definition_aliases — the name-heal table (M24, Phase 3.3).
--
--     old_name is a display name an older build stored (a renamed finish, a
--     prefix that is no longer part of the name); catalog_name is the name the
--     catalogs know it by. The host applies it when an inventory loads and when
--     the startup definition repair runs, so a row stored under the old name
--     resolves to the catalog's def_index / paint_kit without anyone editing
--     item_definitions by hand. Rows are the operator's: nothing in the
--     launcher writes this table.
--
--       INSERT INTO definition_aliases VALUES
--         ('AK-47 | Old Finish Name', 'AK-47 | New Finish Name', UNIX_TIMESTAMP());
-- ---------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS definition_aliases (
    old_name     VARCHAR(191) NOT NULL COMMENT 'The display name as an older build stored it',
    catalog_name VARCHAR(191) NOT NULL COMMENT 'The name the catalogs know the item by',
    created_at   BIGINT       NOT NULL DEFAULT 0 COMMENT 'Epoch seconds',
    PRIMARY KEY (old_name)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- ---------------------------------------------------------------------------
-- 37. profile_showcases — the items a player chose to show on their profile
--     (M39, 2026-09-11). Up to eight, in the order they picked. A row whose
--     item has since left the player (traded, deleted) is simply skipped when
--     the showcase is read -- the read joins inventories -- so nothing else
--     has to keep this table tidy.
-- ---------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS profile_showcases (
    steam_id   BIGINT UNSIGNED NOT NULL,
    position   TINYINT         NOT NULL COMMENT '0-7, the slot on the profile',
    item_id    BIGINT UNSIGNED NOT NULL,
    PRIMARY KEY (steam_id, position),
    KEY ix_profile_showcases_item (item_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- ---------------------------------------------------------------------------
-- 38. TEAM MODE (5v5 teams, team seasons, the Major). 2026-09-20.
--
--     Owned by src/team_repository.cpp (its own connection, its own
--     kSchemaStatements); this section is the mirror for a fresh install and
--     for reading. Every table here is emptied by the admin panel's "wipe
--     team mode data" action except team_config, which holds the RELEASE
--     GATE (team_mode_enabled / team_mode_admin_preview -- see
--     include/csgo_project/team_config.hpp for every key and default).
--
--     Ids reference the inventory's tables by value only (players.steam_id,
--     wallet_ledger, admin_whitelist, elo_history); no foreign keys, so a
--     match report naming a player the launcher has not registered cannot
--     fail. Tables for team matches and the Major arrive with steps 3-5 of
--     the work order, in this same section.
-- ---------------------------------------------------------------------------

-- 38a. team_config — key/value host config for the mode. An absent key reads
--      as the compiled default, so a fresh database behaves like an upgraded
--      one. Edited from the admin panel (Team Mode section), audited.
CREATE TABLE IF NOT EXISTS team_config (
    config_key   VARCHAR(64)  NOT NULL,
    config_value VARCHAR(255) NOT NULL DEFAULT '',
    updated_at   BIGINT       NOT NULL DEFAULT 0,
    updated_by   BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'Admin Steam64 ID',
    PRIMARY KEY (config_key)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 38b. teams — name_key / tag_key carry the case-insensitive uniqueness and
--      are set NULL when the team disbands, so the name is free again while
--      the row and its season record remain.
CREATE TABLE IF NOT EXISTS teams (
    team_id           BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    name              VARCHAR(24)     NOT NULL,
    name_key          VARCHAR(24)     NULL COMMENT 'lower(name); NULL once disbanded',
    tag               VARCHAR(5)      NOT NULL DEFAULT '',
    tag_key           VARCHAR(5)      NULL COMMENT 'upper(tag); NULL once disbanded',
    logo_path         VARCHAR(190)    NOT NULL DEFAULT '' COMMENT 'Under the host assets folder; served by the static route',
    logo_updated_at   BIGINT          NOT NULL DEFAULT 0,
    owner_steam_id    BIGINT UNSIGNED NOT NULL,
    created_at        BIGINT          NOT NULL DEFAULT 0,
    disbanded_at      BIGINT          NOT NULL DEFAULT 0 COMMENT '0 = active',
    created_season_id BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'team_seasons.season_id at creation',
    renamed_at        BIGINT          NOT NULL DEFAULT 0 COMMENT 'Last paid rename; the 7-day rule reads this',
    PRIMARY KEY (team_id),
    UNIQUE KEY uq_teams_name (name_key),
    UNIQUE KEY uq_teams_tag (tag_key),
    KEY ix_teams_owner (owner_steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 38c. team_members — ACTIVE memberships only. The UNIQUE on steam_id is the
--      "one team at a time" rule; history lives in team_membership_log.
CREATE TABLE IF NOT EXISTS team_members (
    team_id   BIGINT UNSIGNED NOT NULL,
    steam_id  BIGINT UNSIGNED NOT NULL,
    role      VARCHAR(8)      NOT NULL DEFAULT 'member' COMMENT 'owner | manager | member',
    joined_at BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (team_id, steam_id),
    UNIQUE KEY uq_team_members_player (steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 38d. team_membership_log — joined / left / why. Drives the leave-cooldown
--      ladder (leaves inside the rolling window) and the profile's history.
CREATE TABLE IF NOT EXISTS team_membership_log (
    log_id       BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    team_id      BIGINT UNSIGNED NOT NULL,
    steam_id     BIGINT UNSIGNED NOT NULL,
    joined_at    BIGINT          NOT NULL DEFAULT 0,
    left_at      BIGINT          NOT NULL DEFAULT 0 COMMENT '0 = still a member',
    leave_reason VARCHAR(12)     NOT NULL DEFAULT '' COMMENT 'left | kicked | disbanded | admin',
    PRIMARY KEY (log_id),
    KEY ix_team_membership_log_player (steam_id, left_at),
    KEY ix_team_membership_log_team (team_id, joined_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 38e. team_join_requests — a player asking a team.
CREATE TABLE IF NOT EXISTS team_join_requests (
    request_id  BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    team_id     BIGINT UNSIGNED NOT NULL,
    steam_id    BIGINT UNSIGNED NOT NULL,
    created_at  BIGINT          NOT NULL DEFAULT 0,
    status      VARCHAR(10)     NOT NULL DEFAULT 'pending' COMMENT 'pending | accepted | declined | cancelled',
    resolved_at BIGINT          NOT NULL DEFAULT 0,
    resolved_by BIGINT UNSIGNED NOT NULL DEFAULT 0,
    PRIMARY KEY (request_id),
    KEY ix_team_join_requests_team (team_id, status),
    KEY ix_team_join_requests_player (steam_id, status)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 38f. team_invites — a team asking a player. Expire after
--      team_invite_expiry_days (the tick flips them to 'expired').
CREATE TABLE IF NOT EXISTS team_invites (
    invite_id   BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    team_id     BIGINT UNSIGNED NOT NULL,
    steam_id    BIGINT UNSIGNED NOT NULL,
    invited_by  BIGINT UNSIGNED NOT NULL DEFAULT 0,
    created_at  BIGINT          NOT NULL DEFAULT 0,
    expires_at  BIGINT          NOT NULL DEFAULT 0,
    status      VARCHAR(10)     NOT NULL DEFAULT 'pending' COMMENT 'pending | accepted | declined | cancelled | expired',
    resolved_at BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (invite_id),
    KEY ix_team_invites_team (team_id, status),
    KEY ix_team_invites_player (steam_id, status)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 38g. team_cooldowns — written at leave time from the ladder; an admin
--      clearing one is a DELETE.
CREATE TABLE IF NOT EXISTS team_cooldowns (
    steam_id BIGINT UNSIGNED NOT NULL,
    until_at BIGINT          NOT NULL DEFAULT 0,
    rung     INT             NOT NULL DEFAULT 0 COMMENT 'Which ladder step produced it (1-based)',
    reason   VARCHAR(12)     NOT NULL DEFAULT '' COMMENT 'left | kicked | admin',
    set_at   BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 38h. player_lft — "Looking for a team". Switched off when the player joins
--      a team and after team_lft_expiry_days without a login.
CREATE TABLE IF NOT EXISTS player_lft (
    steam_id   BIGINT UNSIGNED NOT NULL,
    enabled    TINYINT(1)      NOT NULL DEFAULT 0,
    note       VARCHAR(120)    NOT NULL DEFAULT '' COMMENT 'e.g. "rifler, EU evenings"',
    updated_at BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 38i. team_seasons — the 5v5 ladder's own cycle, separate from shop_seasons.
--      One 'running' row at a time; the host's tick finishes one at ends_at
--      and starts the next (auto-creating "Season N+1" if an admin has not).
CREATE TABLE IF NOT EXISTS team_seasons (
    season_id  BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    name       VARCHAR(64)     NOT NULL DEFAULT '',
    starts_at  BIGINT          NOT NULL DEFAULT 0,
    ends_at    BIGINT          NOT NULL DEFAULT 0,
    status     VARCHAR(10)     NOT NULL DEFAULT 'upcoming' COMMENT 'upcoming | running | finished',
    major_id   BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'The Major this season qualified into (0 = none yet)',
    created_at BIGINT          NOT NULL DEFAULT 0,
    created_by BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT '0 = the rollover',
    updated_at BIGINT          NOT NULL DEFAULT 0,
    updated_by BIGINT UNSIGNED NOT NULL DEFAULT 0,
    PRIMARY KEY (season_id),
    KEY ix_team_seasons_window (starts_at, ends_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 38j. team_availability — weekly blocks the managers paint, in UTC.
CREATE TABLE IF NOT EXISTS team_availability (
    team_id      BIGINT UNSIGNED NOT NULL,
    day_of_week  TINYINT         NOT NULL COMMENT '0 = Sunday .. 6 = Saturday, UTC',
    start_minute SMALLINT        NOT NULL COMMENT 'Minutes from 00:00 UTC',
    end_minute   SMALLINT        NOT NULL COMMENT 'Exclusive',
    set_by       BIGINT UNSIGNED NOT NULL DEFAULT 0,
    updated_at   BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (team_id, day_of_week, start_minute)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 38k. team_notifications — persisted launcher notifications for the mode
--      (invite received, kicked, match scheduled, ...). Pruned after 30 days.
CREATE TABLE IF NOT EXISTS team_notifications (
    notification_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    steam_id        BIGINT UNSIGNED NOT NULL,
    kind            VARCHAR(32)     NOT NULL,
    title           VARCHAR(120)    NOT NULL DEFAULT '',
    detail          VARCHAR(240)    NOT NULL DEFAULT '',
    payload         VARCHAR(512)    NOT NULL DEFAULT '' COMMENT 'JSON, per kind',
    created_at      BIGINT          NOT NULL DEFAULT 0,
    seen_at         BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (notification_id),
    KEY ix_team_notifications_player (steam_id, created_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 38m. team_logos — the logo as base64 PNG TEXT (256 px for the team page,
--      64 px for rows). Text in the database rather than a file, because the
--      host has no static route and a logo URL that needed no identity would
--      be a hole in the release gate. teams.logo_path is 'db' while one exists.
CREATE TABLE IF NOT EXISTS team_logos (
    team_id    BIGINT UNSIGNED NOT NULL,
    png256     MEDIUMTEXT      NOT NULL,
    png64      TEXT            NOT NULL,
    updated_at BIGINT          NOT NULL DEFAULT 0,
    updated_by BIGINT UNSIGNED NOT NULL DEFAULT 0,
    PRIMARY KEY (team_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 38u. team_scheduled_challenges -- League matches two teams agreed
--      to play at a set date and time (25 Oct 2026). Pending until the other
--      team answers (awaiting_team_id), then accepted; closed rows are kept.
CREATE TABLE IF NOT EXISTS team_scheduled_challenges (
    challenge_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    from_team_id BIGINT UNSIGNED NOT NULL,
    to_team_id BIGINT UNSIGNED NOT NULL,
    created_by BIGINT UNSIGNED NOT NULL DEFAULT 0,
    scheduled_at BIGINT NOT NULL DEFAULT 0,
    awaiting_team_id BIGINT UNSIGNED NOT NULL DEFAULT 0,
    status VARCHAR(16) NOT NULL DEFAULT 'pending',
    note VARCHAR(140) NOT NULL DEFAULT '',
    created_at BIGINT NOT NULL DEFAULT 0,
    updated_at BIGINT NOT NULL DEFAULT 0,
    reminded INT NOT NULL DEFAULT 0,
    lobby_id VARCHAR(64) NOT NULL DEFAULT '',
    PRIMARY KEY (challenge_id),
    KEY ix_team_sched_from (from_team_id, status),
    KEY ix_team_sched_to (to_team_id, status),
    KEY ix_team_sched_open (status, scheduled_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 38n. team_lobbies — which two teams a matchmaking lobby was formed from
--      (step 3). Written when MatchmakingService forms a team lobby; the Elo
--      result for that lobby is scored as a team match through it. players_a
--      / players_b are the five steam ids each side queued with, comma-joined.
CREATE TABLE IF NOT EXISTS team_lobbies (
    lobby_id       VARCHAR(64)     NOT NULL,
    team_a_id      BIGINT UNSIGNED NOT NULL,
    team_b_id      BIGINT UNSIGNED NOT NULL,
    formed_at      BIGINT          NOT NULL DEFAULT 0,
    source         VARCHAR(10)     NOT NULL DEFAULT 'queue' COMMENT 'queue | challenge | major',
    major_match_id BIGINT UNSIGNED NOT NULL DEFAULT 0,
    players_a      VARCHAR(512)    NOT NULL DEFAULT '',
    players_b      VARCHAR(512)    NOT NULL DEFAULT '',
    PRIMARY KEY (lobby_id),
    KEY ix_team_lobbies_formed (formed_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 38o. team_matches — one scored team match per map result. server_match_id
--      is elo_history.match_id ("<lobby>#m<n>") and UNIQUE, which is what
--      makes a re-sent /v1/elo/event harmless. points_delta_a/b are what each
--      side earned (0 when farmed by the weekly cap); a voided match keeps its
--      row with voided_at set and is left out of every recount.
CREATE TABLE IF NOT EXISTS team_matches (
    match_id        BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    team_season_id  BIGINT UNSIGNED NOT NULL DEFAULT 0,
    team_a_id       BIGINT UNSIGNED NOT NULL,
    team_b_id       BIGINT UNSIGNED NOT NULL,
    map             VARCHAR(64)     NOT NULL DEFAULT '',
    rounds_a        INT             NOT NULL DEFAULT 0,
    rounds_b        INT             NOT NULL DEFAULT 0,
    winner_team_id  BIGINT UNSIGNED NOT NULL DEFAULT 0,
    points_delta_a  INT             NOT NULL DEFAULT 0,
    points_delta_b  INT             NOT NULL DEFAULT 0,
    played_at       BIGINT          NOT NULL DEFAULT 0,
    source          VARCHAR(10)     NOT NULL DEFAULT 'queue',
    server_match_id VARCHAR(190)    NOT NULL,
    lobby_id        VARCHAR(64)     NOT NULL DEFAULT '',
    farmed          TINYINT(1)      NOT NULL DEFAULT 0,
    voided_at       BIGINT          NOT NULL DEFAULT 0,
    voided_by       BIGINT UNSIGNED NOT NULL DEFAULT 0,
    void_reason     VARCHAR(255)    NOT NULL DEFAULT '',
    PRIMARY KEY (match_id),
    UNIQUE KEY uq_team_matches_server (server_match_id),
    KEY ix_team_matches_season (team_season_id, played_at),
    KEY ix_team_matches_a (team_a_id, played_at),
    KEY ix_team_matches_b (team_b_id, played_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 38p. team_match_players — per-player lines of a team match, from the same
--      plugin report that feeds elo_history. Feeds the stats tab's player
--      table (K/D, ADR, HS%).
CREATE TABLE IF NOT EXISTS team_match_players (
    match_id     BIGINT UNSIGNED NOT NULL,
    team_id      BIGINT UNSIGNED NOT NULL,
    steam_id     BIGINT UNSIGNED NOT NULL,
    kills        INT             NOT NULL DEFAULT 0,
    deaths       INT             NOT NULL DEFAULT 0,
    headshots    INT             NOT NULL DEFAULT 0,
    damage       INT             NOT NULL DEFAULT 0,
    rounds_won   INT             NOT NULL DEFAULT 0,
    rounds_lost  INT             NOT NULL DEFAULT 0,
    disconnected TINYINT(1)      NOT NULL DEFAULT 0,
    PRIMARY KEY (match_id, steam_id),
    KEY ix_team_match_players_team (team_id, steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 38q. team_season_points — the leaderboard row, RECOMPUTED from team_matches
--      + team_points_adjustments after every result, void and adjustment. It
--      is a cache of a sum, never the source of truth; dropping it and
--      replaying is safe.
CREATE TABLE IF NOT EXISTS team_season_points (
    team_id        BIGINT UNSIGNED NOT NULL,
    team_season_id BIGINT UNSIGNED NOT NULL,
    points         BIGINT          NOT NULL DEFAULT 0,
    wins           INT             NOT NULL DEFAULT 0,
    losses         INT             NOT NULL DEFAULT 0,
    round_diff     INT             NOT NULL DEFAULT 0,
    matches_played INT             NOT NULL DEFAULT 0,
    updated_at     BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (team_id, team_season_id),
    KEY ix_team_season_points_season (team_season_id, points)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 38r. team_points_adjustments — an admin's manual +/- with a reason, kept
--      forever and folded into the recount above. Audited in admin_audit_log
--      as well.
CREATE TABLE IF NOT EXISTS team_points_adjustments (
    adjustment_id  BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    team_id        BIGINT UNSIGNED NOT NULL,
    team_season_id BIGINT UNSIGNED NOT NULL,
    delta          INT             NOT NULL DEFAULT 0,
    reason         VARCHAR(255)    NOT NULL DEFAULT '',
    actor_steam_id BIGINT UNSIGNED NOT NULL DEFAULT 0,
    created_at     BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (adjustment_id),
    KEY ix_team_points_adjustments_team (team_id, team_season_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 38l. team_discord_outbox — the host writes, the Discord bot (when present)
--      reads and marks sent. Nothing in the mode waits on it.
CREATE TABLE IF NOT EXISTS team_discord_outbox (
    event_id   BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    kind       VARCHAR(32)     NOT NULL,
    payload    VARCHAR(2048)   NOT NULL DEFAULT '' COMMENT 'JSON',
    created_at BIGINT          NOT NULL DEFAULT 0,
    sent_at    BIGINT          NOT NULL DEFAULT 0 COMMENT '0 = not yet posted',
    PRIMARY KEY (event_id),
    KEY ix_team_discord_outbox_unsent (sent_at, event_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 38s. team_reward_tiers — the League's prize tables (8 Oct 2026):
--      what each placement pays, per table ('league' = the season leaderboard,
--      'major' = the bracket), per rostered member. cheap/medium/expensive are
--      cases rolled from the Solo league's price bands; items_json is a JSON
--      list of {name, quantity, statTrak} catalog items (Major only). Edited
--      from Admin -> Major. Survives the team-mode wipe, like team_config.
CREATE TABLE IF NOT EXISTS team_reward_tiers (
    kind        VARCHAR(8)      NOT NULL COMMENT 'league | major',
    placement   INT             NOT NULL COMMENT '1 = winner',
    cheap       INT             NOT NULL DEFAULT 0,
    medium      INT             NOT NULL DEFAULT 0,
    expensive   INT             NOT NULL DEFAULT 0,
    money_cents BIGINT          NOT NULL DEFAULT 0 COMMENT 'league only',
    pool_percent INT            NOT NULL DEFAULT 0 COMMENT 'major only: share of the prize pool',
    items_json  VARCHAR(2048)   NOT NULL DEFAULT '' COMMENT 'JSON',
    updated_at  BIGINT          NOT NULL DEFAULT 0,
    updated_by  BIGINT UNSIGNED NOT NULL DEFAULT 0,
    PRIMARY KEY (kind, placement)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 38t. team_reward_grants — the ledger: one row per member per placed team
--      per table per season, written BEFORE anything is granted (cases_json
--      is the roll) and flagged as each half lands, so a payout that dies
--      halfway is resumed on the next run rather than repeated.
CREATE TABLE IF NOT EXISTS team_reward_grants (
    team_season_id BIGINT UNSIGNED NOT NULL,
    kind           VARCHAR(8)      NOT NULL,
    steam_id       BIGINT UNSIGNED NOT NULL,
    team_id        BIGINT UNSIGNED NOT NULL,
    placement      INT             NOT NULL DEFAULT 0,
    money_cents    BIGINT          NOT NULL DEFAULT 0,
    cases_json     MEDIUMTEXT      NOT NULL COMMENT 'JSON, the roll (24 Nov 2026: was VARCHAR(2048))',
    items_json     VARCHAR(2048)   NOT NULL DEFAULT '' COMMENT 'JSON',
    items_granted  TINYINT         NOT NULL DEFAULT 0,
    money_credited TINYINT         NOT NULL DEFAULT 0,
    error          VARCHAR(255)    NOT NULL DEFAULT '',
    created_at     BIGINT          NOT NULL DEFAULT 0,
    completed_at   BIGINT          NOT NULL DEFAULT 0,
    items_tried_at BIGINT          NOT NULL DEFAULT 0 COMMENT '24 Dec 2026: saved before the items are given',
    needs_admin    TINYINT         NOT NULL DEFAULT 0 COMMENT '24 Dec 2026: on the admin list, error says why',
    PRIMARY KEY (team_season_id, kind, steam_id),
    KEY ix_team_reward_grants_team (team_id, team_season_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 38u. majors — the Major (10 Nov 2026): one row per season that had one,
--      keyed by the season, its whole state as JSON (the bracket, each
--      captain's ticked times, every match's time, veto and result).
CREATE TABLE IF NOT EXISTS majors (
    season_id   BIGINT UNSIGNED NOT NULL,
    status      VARCHAR(16)     NOT NULL DEFAULT 'times' COMMENT 'times | running | finished | cancelled',
    state_json  MEDIUMTEXT      NOT NULL COMMENT 'JSON',
    created_at  BIGINT          NOT NULL DEFAULT 0,
    updated_at  BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (season_id),
    KEY ix_majors_status (status)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- ----------------------------------------------------------------------------
-- 41. The auction house (10 Oct 2026) — src/auction_repository.cpp carries the
--     same statements; edit both. Money moves through wallet_ledger (reasons
--     auction_bid / auction_refund / auction_sale / auction_admin); the item
--     sits with the escrow account (players.steam_id = 1) while listed.
-- ----------------------------------------------------------------------------

-- 41a. auction_config — key/value, defaults in auction_config.hpp.
CREATE TABLE IF NOT EXISTS auction_config (
    config_key   VARCHAR(64)     NOT NULL,
    config_value VARCHAR(255)    NOT NULL DEFAULT '',
    updated_at   BIGINT          NOT NULL DEFAULT 0,
    updated_by   BIGINT UNSIGNED NOT NULL DEFAULT 0,
    PRIMARY KEY (config_key)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 41b. auctions — one listing; item_line is the host's own encoding of the
--      item at listing time (what the launcher draws).
CREATE TABLE IF NOT EXISTS auctions (
    auction_id           BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    seller_steam_id      BIGINT UNSIGNED NOT NULL,
    item_id              BIGINT UNSIGNED NOT NULL,
    item_line            TEXT            NOT NULL,
    item_name            VARCHAR(160)    NOT NULL DEFAULT '',
    rarity               INT             NOT NULL DEFAULT 0,
    item_type            INT             NOT NULL DEFAULT 0,
    stattrak             TINYINT(1)      NOT NULL DEFAULT 0,
    start_cents          BIGINT          NOT NULL DEFAULT 0,
    current_cents        BIGINT          NOT NULL DEFAULT 0 COMMENT '0 = no bid yet',
    high_bidder_steam_id BIGINT UNSIGNED NOT NULL DEFAULT 0,
    bid_count            INT             NOT NULL DEFAULT 0,
    created_at           BIGINT          NOT NULL DEFAULT 0,
    ends_at              BIGINT          NOT NULL DEFAULT 0 COMMENT 'extends on a late bid',
    original_ends_at     BIGINT          NOT NULL DEFAULT 0,
    extensions           INT             NOT NULL DEFAULT 0,
    status               VARCHAR(10)     NOT NULL DEFAULT 'open' COMMENT 'open | settling | settled | returned | cancelled | failed',
    settled_at           BIGINT          NOT NULL DEFAULT 0,
    sale_cents           BIGINT          NOT NULL DEFAULT 0,
    tax_cents            BIGINT          NOT NULL DEFAULT 0,
    pool_cents           BIGINT          NOT NULL DEFAULT 0,
    admin_cents          BIGINT          NOT NULL DEFAULT 0,
    seller_net_cents     BIGINT          NOT NULL DEFAULT 0,
    cancel_reason        VARCHAR(255)    NOT NULL DEFAULT '',
    error                VARCHAR(255)    NOT NULL DEFAULT '',
    settle_attempts      INT             NOT NULL DEFAULT 0,
    buy_now_cents        BIGINT          NOT NULL DEFAULT 0 COMMENT 'Buy Now price (4 Nov 2026); 0 = none',
    PRIMARY KEY (auction_id),
    KEY ix_auctions_status_end (status, ends_at),
    KEY ix_auctions_seller (seller_steam_id, status),
    KEY ix_auctions_bidder (high_bidder_steam_id, status),
    KEY ix_auctions_item (item_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 41c. auction_bids — every bid; the money is in wallet_ledger under
--      auction:<id>:bid:<bid> and auction:<id>:refund:<bid>.
CREATE TABLE IF NOT EXISTS auction_bids (
    bid_id          BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    auction_id      BIGINT UNSIGNED NOT NULL,
    bidder_steam_id BIGINT UNSIGNED NOT NULL,
    amount_cents    BIGINT          NOT NULL DEFAULT 0,
    placed_at       BIGINT          NOT NULL DEFAULT 0,
    status          VARCHAR(10)     NOT NULL DEFAULT 'high' COMMENT 'high | outbid | raised | won | refunded',
    PRIMARY KEY (bid_id),
    KEY ix_auction_bids_auction (auction_id, amount_cents),
    KEY ix_auction_bids_bidder (bidder_steam_id, status)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 41d. prize_pool_ledger — the Major prize pool; SUM(delta_cents) is the
--      balance. One row per ref_key, so nothing counts twice.
CREATE TABLE IF NOT EXISTS prize_pool_ledger (
    entry_id       BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    delta_cents    BIGINT          NOT NULL DEFAULT 0,
    source         VARCHAR(16)     NOT NULL DEFAULT '' COMMENT 'auction | quicksell | admin | payout',
    ref_key        VARCHAR(64)     NOT NULL,
    actor_steam_id BIGINT UNSIGNED NOT NULL DEFAULT 0,
    note           VARCHAR(255)    NOT NULL DEFAULT '',
    created_at     BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (entry_id),
    UNIQUE KEY uq_prize_pool_ref (ref_key),
    KEY ix_prize_pool_created (created_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 41e. quick_sales — quick sell (10 Oct 2026): one row per skin sold straight
--      back for wallet money. Rows inside the recovery time wear the
--      player's rate down (quick_sell.hpp). The money is in wallet_ledger
--      (reason quick_sell) and the pool's share in prize_pool_ledger
--      (source quicksell), both under batch_ref.
CREATE TABLE IF NOT EXISTS quick_sales (
    sale_id      BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    steam_id     BIGINT UNSIGNED NOT NULL,
    item_id      BIGINT UNSIGNED NOT NULL,
    item_name    VARCHAR(160)    NOT NULL DEFAULT '',
    value_cents  BIGINT          NOT NULL DEFAULT 0 COMMENT 'price sheet value when sold',
    rate_bp      INT             NOT NULL DEFAULT 0 COMMENT 'paid share of the value, basis points',
    paid_cents   BIGINT          NOT NULL DEFAULT 0,
    weight_milli INT             NOT NULL DEFAULT 0 COMMENT 'thousandths of a whole sale',
    batch_ref    VARCHAR(64)     NOT NULL DEFAULT '',
    sold_at      BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (sale_id),
    UNIQUE KEY uq_quick_sales_item (item_id),
    KEY ix_quick_sales_player (steam_id, sold_at),
    KEY ix_quick_sales_time (sold_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- ----------------------------------------------------------------------------
-- 39. player_commends — one click after a match, one per teammate per match.
--     Created by kSchemaStatements in inventory_repository.cpp (22 Sep 2026).
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS player_commends (
    match_id      VARCHAR(190)    NOT NULL COMMENT 'elo_history.match_id of the match played together',
    from_steam_id BIGINT UNSIGNED NOT NULL,
    to_steam_id   BIGINT UNSIGNED NOT NULL,
    created_at    BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (match_id, from_steam_id, to_steam_id),
    KEY ix_player_commends_to (to_steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;


-- ----------------------------------------------------------------------------
-- 41. referral_codes and referrals — every player's friend code, and who
--     brought whom in. Both players are paid once (wallet_ledger reason
--     'referral', ref_key referral:<new player>:joined / :invited) when the
--     new player has finished five matches. Created by kSchemaStatements in
--     inventory_repository.cpp (22 Sep 2026).
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS referral_codes (
    steam_id   BIGINT UNSIGNED NOT NULL,
    code       VARCHAR(16)     NOT NULL COMMENT 'Seven characters, no look-alike letters',
    created_at BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (steam_id),
    UNIQUE KEY uq_referral_codes_code (code)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS referrals (
    new_steam_id      BIGINT UNSIGNED NOT NULL COMMENT 'The player who typed the code',
    referrer_steam_id BIGINT UNSIGNED NOT NULL COMMENT 'The owner of the code',
    created_at        BIGINT          NOT NULL DEFAULT 0,
    rewarded_at       BIGINT          NOT NULL DEFAULT 0 COMMENT '0 = not both paid yet',
    via_code          VARCHAR(16)     NOT NULL DEFAULT '' COMMENT 'The creator code used; empty for a friend code',
    joined_case       VARCHAR(190)    NOT NULL DEFAULT '' COMMENT 'Case given to the new player; empty = not yet',
    invited_case      VARCHAR(190)    NOT NULL DEFAULT '' COMMENT 'Case given to the code owner; empty = not yet',
    PRIMARY KEY (new_steam_id),
    KEY ix_referrals_referrer (referrer_steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- ----------------------------------------------------------------------------
-- 42. match_demos — match recordings the game servers finished (plugin event
--     demo_finished). The upload script on the game server box copies each
--     file to Cloudflare R2 as <filename>.gz; demo_base_url in
--     csgo_project_matchmaking.cfg says where. match_key is the same key
--     as elo_history.match_id. Created by kSchemaStatements in
--     inventory_repository.cpp (22 Sep 2026).
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS match_demos (
    filename       VARCHAR(190)  NOT NULL,
    match_key      VARCHAR(190)  NOT NULL DEFAULT '',
    server_address VARCHAR(64)   NOT NULL DEFAULT '' COMMENT 'The game server that reported it',
    created_at     BIGINT        NOT NULL DEFAULT 0,
    PRIMARY KEY (filename),
    KEY ix_match_demos_match (match_key)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- ----------------------------------------------------------------------------
-- 43. creator_codes — custom friend codes for video makers (for example CREATOR),
--     made by staff in the admin launcher. A new player types one exactly
--     like a friend code; referrals.via_code records it so each code can be
--     counted. Created by kSchemaStatements in inventory_repository.cpp
--     (22 Sep 2026).
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS creator_codes (
    code       VARCHAR(16)     NOT NULL,
    steam_id   BIGINT UNSIGNED NOT NULL COMMENT 'The creator the code belongs to',
    label      VARCHAR(64)     NOT NULL DEFAULT '' COMMENT 'Staff note, e.g. their channel',
    created_at BIGINT          NOT NULL DEFAULT 0,
    created_by BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'Admin who made it',
    PRIMARY KEY (code),
    KEY ix_creator_codes_owner (steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;




-- ----------------------------------------------------------------------------
-- 47. host_settings — host-wide switches. One row, settings_id 1, like
--     economy_epoch. admin_odds_enabled is the master switch for the admin
--     unbox profile (it can only narrow it). voucher_secret is the key the
--     host signs every player's inventory with; the operator copies it into
--     each game server's csgo_gc/config.txt. name_change_price_cents is what a
--     paid name change costs (1250 = 10 pounds at the launcher's rate; admins
--     change it in Items & Shop). Created by kSchemaStatements in
--     inventory_repository.cpp, the last two columns by ALTER.
--     season_pass_everyone (6 Nov 2026): the Season Pass is live for
--     every player (1) or for admins only (0, the default) -- the admin switch
--     on Items & Shop, host action `passall`.
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS host_settings (
    settings_id             TINYINT UNSIGNED NOT NULL DEFAULT 1,
    admin_odds_enabled      TINYINT(1)       NOT NULL DEFAULT 0,
    season_pass_everyone TINYINT(1)       NOT NULL DEFAULT 0 COMMENT 'Season Pass live for everyone (1) or admins only (0)',
    updated_at              BIGINT           NOT NULL DEFAULT 0,
    updated_by              BIGINT UNSIGNED  NOT NULL DEFAULT 0,
    voucher_secret          VARCHAR(64)      NOT NULL DEFAULT '',
    name_change_price_cents BIGINT           NOT NULL DEFAULT 1250,
    member_perks            VARCHAR(512)     NOT NULL DEFAULT '' COMMENT 'What the memberships give, as name=value; pieces (member_perks.hpp). Empty = the defaults',
    PRIMARY KEY (settings_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
ALTER TABLE host_settings ADD COLUMN IF NOT EXISTS voucher_secret          VARCHAR(64) NOT NULL DEFAULT '';
ALTER TABLE host_settings ADD COLUMN IF NOT EXISTS name_change_price_cents BIGINT      NOT NULL DEFAULT 1250;
ALTER TABLE host_settings ADD COLUMN IF NOT EXISTS member_perks            VARCHAR(512) NOT NULL DEFAULT '';
ALTER TABLE host_settings ADD COLUMN IF NOT EXISTS season_pass_everyone TINYINT(1) NOT NULL DEFAULT 0;

ALTER TABLE trade_history ADD INDEX IF NOT EXISTS ix_trade_history_pending (status, expires_at);
ALTER TABLE elo_history   ADD INDEX IF NOT EXISTS ix_elo_history_mode_time (mode, timestamp);









-- ----------------------------------------------------------------------------
-- 55-58. XP, prestige and Case Watch (2 Nov 2026). Made by the host
--     itself (src/inventory_progression.cpp, kProgressionSchema) the first
--     time a player's XP is asked for; nothing to run by hand. The rules are
--     in include/csgo_project/progression.hpp and case_watch.hpp.
--   player_progress  one row per player: level, XP, prestige, the week's XP.
--   xp_grants        every XP grant, once per (player, source, ref).
--   watch_cases      one per (reported player, match with a recording).
--   watch_verdicts   one per (case, reviewer).
--   progression_meta notes for the one-time XP catch-up (where it got to, when it finished).
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS player_progress (
    steam_id         BIGINT UNSIGNED NOT NULL,
    prestige         INT    NOT NULL DEFAULT 0,
    level            INT    NOT NULL DEFAULT 1,
    level_xp         INT    NOT NULL DEFAULT 0,
    week_key         BIGINT NOT NULL DEFAULT 0 COMMENT 'UK day number of the Monday the week counters belong to',
    week_xp          BIGINT NOT NULL DEFAULT 0 COMMENT 'XP from matches this week, earned + bonus (the XP Overload count)',
    week_bonus_used  BIGINT NOT NULL DEFAULT 0,
    overload_streak  INT    NOT NULL DEFAULT 0,
    last_capped_week BIGINT NOT NULL DEFAULT 0,
    total_xp         BIGINT NOT NULL DEFAULT 0,
    updated_at       BIGINT NOT NULL DEFAULT 0,
    PRIMARY KEY (steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS xp_grants (
    grant_id        BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    steam_id        BIGINT UNSIGNED NOT NULL,
    source          VARCHAR(16)  NOT NULL COMMENT 'match | watch',
    ref             VARCHAR(190) NOT NULL COMMENT 'elo_history.match_id, or the watch case id',
    xp              INT          NOT NULL DEFAULT 0,
    detail          VARCHAR(255) NOT NULL DEFAULT '' COMMENT 'category:xp,category:xp (the end of match XP lines)',
    level_before    INT          NOT NULL DEFAULT 1,
    level_xp_before INT          NOT NULL DEFAULT 0,
    prestige_before INT          NOT NULL DEFAULT 0,
    medal_def       INT          NOT NULL DEFAULT 0 COMMENT 'Prestige medal given by this grant, 0 for none',
    created_at      BIGINT       NOT NULL DEFAULT 0,
    PRIMARY KEY (grant_id),
    UNIQUE KEY ux_xp_grants_ref (steam_id, source, ref),
    KEY ix_xp_grants_player (steam_id, grant_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS watch_cases (
    case_id          BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    subject_steam_id BIGINT UNSIGNED NOT NULL,
    match_key        VARCHAR(190) NOT NULL,
    demo_file        VARCHAR(190) NOT NULL,
    map_name         VARCHAR(64)  NOT NULL DEFAULT '',
    rounds           INT          NOT NULL DEFAULT 0,
    report_count     INT          NOT NULL DEFAULT 1,
    status           VARCHAR(12)  NOT NULL DEFAULT 'open' COMMENT 'open | cheating | griefing | clear | split | expired',
    created_at       BIGINT       NOT NULL DEFAULT 0,
    decided_at       BIGINT       NOT NULL DEFAULT 0,
    PRIMARY KEY (case_id),
    UNIQUE KEY ux_watch_cases_match (subject_steam_id, match_key),
    KEY ix_watch_cases_status (status, created_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS watch_verdicts (
    case_id           BIGINT UNSIGNED NOT NULL,
    reviewer_steam_id BIGINT UNSIGNED NOT NULL,
    assigned_at       BIGINT     NOT NULL DEFAULT 0,
    answered_at       BIGINT     NOT NULL DEFAULT 0 COMMENT '0 = given out, not answered yet; -1 = handed back',
    aimbot            TINYINT(1) NOT NULL DEFAULT 0,
    wallhack          TINYINT(1) NOT NULL DEFAULT 0,
    other_help        TINYINT(1) NOT NULL DEFAULT 0,
    griefing          TINYINT(1) NOT NULL DEFAULT 0,
    agreed            TINYINT    NOT NULL DEFAULT -1 COMMENT '-1 not decided or split, 0 wrong, 1 right',
    reward            VARCHAR(190) NOT NULL DEFAULT '' COMMENT 'The case given with the XP, if any',
    rewarded_at       BIGINT     NOT NULL DEFAULT 0,
    PRIMARY KEY (case_id, reviewer_steam_id),
    KEY ix_watch_verdicts_reviewer (reviewer_steam_id, assigned_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 7 Dec 2026: players a moderator gave Case Watch to by hand (admin
-- launcher, Players, Case Watch). Staff never need a row.
CREATE TABLE IF NOT EXISTS watch_access (
    steam_id   BIGINT UNSIGNED NOT NULL,
    granted_by BIGINT UNSIGNED NOT NULL DEFAULT 0,
    granted_at BIGINT          NOT NULL DEFAULT 0,
    reason     VARCHAR(200)    NOT NULL DEFAULT '',
    PRIMARY KEY (steam_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- 8 Dec 2026: cases whose anonymous copy the game server box may hold, and
-- when the host asked the box to delete it (once the case is done).
CREATE TABLE IF NOT EXISTS watch_case_copies (
    case_id    BIGINT UNSIGNED NOT NULL,
    linked_at  BIGINT          NOT NULL DEFAULT 0,
    deleted_at BIGINT          NOT NULL DEFAULT 0 COMMENT '0 = still on the box',
    PRIMARY KEY (case_id),
    KEY ix_watch_case_copies_deleted (deleted_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS progression_meta (
    k VARCHAR(64)  NOT NULL COMMENT 'xp_catch_up_cursor | xp_catch_up_done',
    v VARCHAR(255) NOT NULL DEFAULT '',
    PRIMARY KEY (k)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- ----------------------------------------------------------------------------
-- 55. The Season Pass (6 Nov 2026, PASS_LINK_SPEC.md). The host is the one
--     source of truth for the pass: the launcher's pass page and the game's
--     pass page and Armory show what it says, and every grant and spend is
--     one transaction (src/inventory_pass.cpp, inventory_repository.cpp).
--
--     STARS. earned = 2 (season_pass::kStarsPerMatch) x the player's
--     elo_history rows in the season with disconnected = 0 -- COUNTED, never
--     written, so a re-sent result cannot pay twice -- plus SUM(earned_delta).
--     balance = earned + SUM(balance_delta). The season is the launcher's
--     (the season missions' window); the in-game operation slot stays season
--     10, which is a different number.
--
--     star_ledger: every Star that is not a match. ref_key UNIQUE, the
--       idempotency key of every row:
--         star:<the mission claim's wallet ref_key>  a mission's Stars (earned)
--         pass:<steam>:<season>:<lap>:<tier>       a +5 Stars tier (balance)
--         armory:<item uid>                        an Armory spend (balance, negative)
--         admin:<random or the sender's ref>       an admin's grant (either)
--     pass_laps: the six cases of a lap, catalog names tab-separated in slot
--       order, rolled once when the lap is first needed and kept, so a
--       price-sheet change never changes a lap already shown.
--     pass_claims: one row per tier given. The PRIMARY KEY is "a drop is given
--       once", for the launcher page and the game alike. auto = 1 for a tier
--       given because its lap ended unclaimed. Items given with a claim are
--       ordinary item_instances rows with derived client_uids, and a
--       mint_events row of kind 'pass' (an Armory purchase: kind 'armory').
-- ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS star_ledger (
    id             BIGINT          NOT NULL AUTO_INCREMENT,
    steam_id       BIGINT UNSIGNED NOT NULL,
    season         INT             NOT NULL DEFAULT 0 COMMENT 'The launcher season (mission_season_window)',
    earned_delta   INT             NOT NULL DEFAULT 0 COMMENT 'Adds to earned AND the balance',
    balance_delta  INT             NOT NULL DEFAULT 0 COMMENT 'Adds to the balance only',
    reason         VARCHAR(32)     NOT NULL DEFAULT '' COMMENT 'mission | pass_bonus | armory | admin',
    ref_key        VARCHAR(190)    NOT NULL COMMENT 'Idempotency key, see above',
    actor_steam_id BIGINT UNSIGNED NOT NULL DEFAULT 0,
    note           VARCHAR(255)    NOT NULL DEFAULT '',
    created_at     BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (id),
    UNIQUE KEY ux_star_ledger_ref (ref_key),
    KEY ix_star_ledger_player (steam_id, season)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS pass_laps (
    steam_id   BIGINT UNSIGNED NOT NULL,
    season     INT             NOT NULL,
    lap        INT             NOT NULL COMMENT '0-based',
    cases      VARCHAR(1024)   NOT NULL DEFAULT '' COMMENT 'Six catalog names, tab-separated, slot order',
    created_at BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (steam_id, season, lap)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- Highlight clips made by players without a membership, one row per player
-- per UK day (19 Nov 2026, free and paid limits).
CREATE TABLE IF NOT EXISTS clip_uses (
    steam_id   BIGINT UNSIGNED NOT NULL,
    day_start  BIGINT          NOT NULL COMMENT 'UK midnight the day began at (epoch seconds)',
    uses       INT             NOT NULL DEFAULT 0,
    PRIMARY KEY (steam_id, day_start)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS pass_claims (
    steam_id   BIGINT UNSIGNED NOT NULL,
    season     INT             NOT NULL,
    lap        INT             NOT NULL COMMENT '0-based',
    tier       INT             NOT NULL COMMENT '1..20',
    kind       VARCHAR(16)     NOT NULL DEFAULT '' COMMENT 'cases | stars | collection | classified | covert',
    auto       TINYINT         NOT NULL DEFAULT 0 COMMENT '1 = given because the lap ended',
    created_at BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (steam_id, season, lap, tier)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- Rating given back by a moderator (6 Dec 2026), one row per map per player.
-- For a player who lost rating through no fault of their own, such as a game
-- crash in the final round. The amount is always exactly what that map took
-- (minus elo_history.elo_delta) and the primary key makes it once only. Only
-- maps from the current season and the last 14 days, never League
-- or cup maps, never the moderator's own account. Made by kSchemaStatements in
-- inventory_repository.cpp; every give-back is also in admin_audit_log as
-- action 'elo_refund'.
CREATE TABLE IF NOT EXISTS elo_refunds (
    match_id      VARCHAR(190)    NOT NULL COMMENT 'elo_history.match_id',
    steam_id      BIGINT UNSIGNED NOT NULL,
    amount        INT             NOT NULL DEFAULT 0 COMMENT 'Rating points given back',
    mode          VARCHAR(16)     NOT NULL DEFAULT 'competitive' COMMENT 'competitive or wingman: which rating it went to',
    given_by      BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'The moderator',
    reason        VARCHAR(255)    NOT NULL DEFAULT '',
    rating_before INT             NOT NULL DEFAULT 0,
    rating_after  INT             NOT NULL DEFAULT 0,
    created_at    BIGINT          NOT NULL DEFAULT 0 COMMENT 'Epoch seconds',
    PRIMARY KEY (match_id, steam_id),
    KEY ix_elo_refunds_player (steam_id, created_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- cheat_refund_runs, cheat_refund_lines, match_parties — added 6 Dec 2026.
--     Rating given back when a cheater is banned (src/cheat_refunds.cpp; the
--     host makes these tables itself the first time). One run row per ban
--     looked at (done | reversed | not_cheating), one line per player per map
--     changed (kind given or taken; amount is what was added to the rating),
--     and who queued together in each lobby (match_id is the lobby id, the
--     part of elo_history.match_id before "#m").
CREATE TABLE IF NOT EXISTS cheat_refund_runs (
    ban_id      BIGINT UNSIGNED NOT NULL,
    cheater_id  BIGINT UNSIGNED NOT NULL DEFAULT 0,
    status      VARCHAR(16)     NOT NULL DEFAULT 'done',
    players     INT             NOT NULL DEFAULT 0,
    done_at     BIGINT          NOT NULL DEFAULT 0,
    reversed_at BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (ban_id),
    KEY ix_cheat_refund_runs_status (status)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS cheat_refund_lines (
    ban_id      BIGINT UNSIGNED NOT NULL,
    match_id    VARCHAR(190)    NOT NULL,
    steam_id    BIGINT UNSIGNED NOT NULL,
    cheater_id  BIGINT UNSIGNED NOT NULL DEFAULT 0,
    amount      INT             NOT NULL DEFAULT 0,
    mode        VARCHAR(16)     NOT NULL DEFAULT 'competitive',
    kind        VARCHAR(8)      NOT NULL DEFAULT 'given',
    map_name    VARCHAR(64)     NOT NULL DEFAULT '',
    played_at   BIGINT          NOT NULL DEFAULT 0,
    created_at  BIGINT          NOT NULL DEFAULT 0,
    reversed_at BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (ban_id, match_id, steam_id),
    KEY ix_cheat_refund_lines_player (steam_id, created_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS match_parties (
    match_id   VARCHAR(190)    NOT NULL,
    steam_id   BIGINT UNSIGNED NOT NULL,
    party_key  VARCHAR(64)     NOT NULL DEFAULT '',
    created_at BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (match_id, steam_id),
    KEY ix_match_parties_time (created_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;


-- The new League (20 and 24 Dec 2026). The host makes these by
-- itself (league_record.cpp kTables); they are here so a fresh database and
-- the tests have them too.
-- league_lobby_sides - two rows per normal 5v5 lobby, as it was when it formed.
CREATE TABLE IF NOT EXISTS league_lobby_sides (
    lobby_id     VARCHAR(64)     NOT NULL,
    map_number   INT             NOT NULL DEFAULT 0,
    side         TINYINT         NOT NULL,
    formed_at    BIGINT          NOT NULL DEFAULT 0,
    one_party    TINYINT(1)      NOT NULL DEFAULT 0,
    team_id      BIGINT UNSIGNED NOT NULL DEFAULT 0,
    team_members INT             NOT NULL DEFAULT 0,
    stand_in_id  BIGINT UNSIGNED NOT NULL DEFAULT 0,
    same_team    TINYINT(1)      NOT NULL DEFAULT 0,
    players      VARCHAR(512)    NOT NULL DEFAULT '',
    saved_at     BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (lobby_id, map_number, side),
    KEY ix_league_lobby_sides_team (team_id, formed_at),
    KEY ix_league_lobby_sides_formed (formed_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- league_results - one row per finished map of such a lobby.
CREATE TABLE IF NOT EXISTS league_results (
    lobby_id     VARCHAR(64)     NOT NULL,
    map_number   INT             NOT NULL DEFAULT 0,
    map          VARCHAR(64)     NOT NULL DEFAULT '',
    rounds_a     INT             NOT NULL DEFAULT 0,
    rounds_b     INT             NOT NULL DEFAULT 0,
    winner_side  TINYINT         NOT NULL DEFAULT -1,
    forfeit      TINYINT(1)      NOT NULL DEFAULT 0,
    left_players VARCHAR(255)    NOT NULL DEFAULT '',
    played_at    BIGINT          NOT NULL DEFAULT 0,
    saved_at     BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (lobby_id, map_number),
    KEY ix_league_results_played (played_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- league_scores - the league points: one row per map and team, written once.
CREATE TABLE IF NOT EXISTS league_scores (
    lobby_id         VARCHAR(64)     NOT NULL,
    map_number       INT             NOT NULL DEFAULT 0,
    team_id          BIGINT UNSIGNED NOT NULL,
    team_season_id   BIGINT UNSIGNED NOT NULL DEFAULT 0,
    side             TINYINT         NOT NULL DEFAULT 0,
    formed_at        BIGINT          NOT NULL DEFAULT 0,
    played_at        BIGINT          NOT NULL DEFAULT 0,
    map              VARCHAR(64)     NOT NULL DEFAULT '',
    opponent_team_id BIGINT UNSIGNED NOT NULL DEFAULT 0,
    opponent_five    TINYINT(1)      NOT NULL DEFAULT 0,
    opponent_players VARCHAR(255)    NOT NULL DEFAULT '',
    result           VARCHAR(16)     NOT NULL DEFAULT '',
    points           INT             NOT NULL DEFAULT 0,
    rounds_for       INT             NOT NULL DEFAULT 0,
    rounds_against   INT             NOT NULL DEFAULT 0,
    round_diff       INT             NOT NULL DEFAULT 0,
    scored           TINYINT(1)      NOT NULL DEFAULT 0,
    reason           VARCHAR(32)     NOT NULL DEFAULT '',
    scored_at        BIGINT          NOT NULL DEFAULT 0,
    removed_by       BIGINT UNSIGNED NOT NULL DEFAULT 0,
    removed_reason   VARCHAR(255)    NOT NULL DEFAULT '',
    removed_at       BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (lobby_id, map_number, team_id),
    KEY ix_league_scores_season (team_season_id, team_id, formed_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- league_lobby_ends - lobbies that ended without being played (24 Dec 2026),
-- so the league points do not wait for their result. The first note stays.
CREATE TABLE IF NOT EXISTS league_lobby_ends (
    lobby_id   VARCHAR(64) NOT NULL,
    outcome    VARCHAR(16) NOT NULL DEFAULT '',
    ended_at   BIGINT      NOT NULL DEFAULT 0,
    PRIMARY KEY (lobby_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- watch_staff_list - players Case Watch or staff put forward, for staff to
-- decide on. Nothing here bans anybody by itself.
CREATE TABLE IF NOT EXISTS watch_staff_list (
    entry_id   BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    steam_id   BIGINT UNSIGNED NOT NULL DEFAULT 0,
    username   VARCHAR(64)     NOT NULL DEFAULT '' COMMENT 'The launcher name at the time',
    status     VARCHAR(20)     NOT NULL DEFAULT '' COMMENT 'open | banned | dismissed',
    rule       VARCHAR(32)     NOT NULL DEFAULT '' COMMENT 'cheating | griefing',
    proof_key  VARCHAR(190)    NOT NULL DEFAULT '',
    reason     VARCHAR(255)    NOT NULL DEFAULT '',
    ban_id     BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'The player_bans row it led to, 0 for none',
    proof      MEDIUMTEXT      NULL,
    created_at BIGINT          NOT NULL DEFAULT 0,
    PRIMARY KEY (entry_id),
    UNIQUE KEY ux_watch_staff_list_proof (steam_id, proof_key),
    KEY ix_watch_staff_list_status (status, entry_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
