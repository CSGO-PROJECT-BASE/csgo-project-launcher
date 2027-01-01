// The launcher's and the host's item work: connecting, asking the host, who is
// who, bans. Features are in src/inventory_manager. What other files may use
// from here is listed in inventory_manager.hpp.

#include "inventory_manager/inventory_manager_internal.hpp"

#include "csgo_project/client_state.hpp"
#include "csgo_project/host_market_prices.hpp"
#include "csgo_project/host_shop_prices.hpp"
#include "csgo_project/host_upkeep.hpp"
#include "csgo_project/season_rewards.hpp"

namespace cs {

InventoryManager::InventoryManager() = default;

InventoryManager::~InventoryManager()
{
    // The XP catch-up (2 Nov 2026) stops between two of its small pieces;
    // the ledger means it carries on from there at the next start.
    catchUpStop_.store(true);
    if (catchUpThread_.joinable()) {
        catchUpThread_.join();
    }

    // The rollover worker outlives the request that started it by design --
    // that is the whole point of it being a worker -- so shutdown has to wait
    // for it rather than pull the repository out from under it. A payout
    // interrupted here is safe (the ledger says what landed and what did not),
    // but a payout running against a destroyed DatabaseManager is not.
    std::thread worker;
    {
        std::lock_guard<std::mutex> lock(rolloverMutex_);
        worker = std::move(rolloverThread_);
    }
    if (worker.joinable()) {
        worker.join();
    }

    // The admin fill-in boxes' list read (20 Dec 2026): one read at most,
    // with its own connection, so this waits a few seconds at worst.
    std::thread lookup;
    {
        std::lock_guard<std::mutex> lock(playerLookupMutex_);
        lookup = std::move(playerLookupThread_);
    }
    if (lookup.joinable()) {
        lookup.join();
    }
}

void InventoryManager::initialize(const std::filesystem::path& configDirectory)
{
    initialize_local(configDirectory);
    connect_backend();
}

void InventoryManager::initialize_local(const std::filesystem::path& configDirectory)
{
    // 7 Oct 2026: a season payout that is still running finishes first. Its
    // worker holds a plain pointer to the repository this function is about
    // to destroy (run_season_rewards_for), and took backendMutex_ only one
    // step at a time -- so re-initialising in the middle of a payout left it
    // working on freed memory. Waited for BEFORE the lock is taken, because
    // the worker needs that lock to finish. The same wait the destructor
    // does; there is no worker at start-up, so this costs nothing then.
    {
        std::thread worker;
        {
            std::lock_guard<std::mutex> rollover(rolloverMutex_);
            worker = std::move(rolloverThread_);
        }
        if (worker.joinable()) {
            worker.join();
        }
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    // The lock-free reads stop using the old connection the moment it goes.
    struct RefreshRemoteSnapshot {
        InventoryManager& self;
        ~RefreshRemoteSnapshot() { self.publish_remote_snapshot_locked(); }
    } refreshRemoteSnapshot{*this};

    dropsFolder_ = (configDirectory / "match_drops").u8string();
    status_ = Status{};
    lastSyncFingerprint_.clear();
    loadout_.clear();
    storageUnits_.clear();
    repository_.reset();
    serviceClient_.reset();
    database_.disconnect();
    {
        std::lock_guard<std::mutex> listing(listingReadMutex_);
        listingReadEnabled_ = false;
        listingReadRepository_.reset();
        listingReadDatabase_.disconnect();
    }

    // 1. Steam identity (independent of the backend).
    //
    // 8 Nov 2026: NOT on the community host (the host window or --headless).
    // The host serves everybody else and has no player of its own, so it no
    // longer looks at whoever happens to be signed in to Steam on the VPS: it
    // always runs as a plain server ("host mode, serving remote players"),
    // with or without Steam installed, running or signed in.
    const bool communityHost = host_ui_mode() || headless_mode();
    if (communityHost) {
        log_info("host", "Community host: Steam is not used; this process only serves other players.");
    } else if (const auto identity = detect_steam_identity()) {
        status_.steamDetected = true;
        status_.steamRunning = identity->steamRunning;
        status_.steamId64 = identity->steamId64;
        status_.personaName = identity->personaName;
        status_.steamPersonaName = identity->personaName;
    }
    publish_identity();

    // 2. Config files. Templates are written on first run so users know where
    //    the settings belong.
    const std::filesystem::path dbSettingsPath = configDirectory / "csgo_project_db.cfg";
    const std::filesystem::path serviceSettingsPath = configDirectory / "csgo_project_service.cfg";
#if HAVE_MARIADB
    // Only builds that can actually host the database get the credentials
    // template; the player build neither reads nor writes it.
    write_database_settings_template_if_missing(dbSettingsPath);
#endif
    write_service_settings_template_if_missing(serviceSettingsPath);
    settings_ = load_database_settings(dbSettingsPath);
    {
        ServiceSettings loaded = load_service_settings(serviceSettingsPath);
        std::lock_guard<std::mutex> lock(serviceUrlMutex_);
        serviceSettings_ = std::move(loaded);
    }

    // Identity tokens live in the per-user roaming profile so they survive
    // launcher redownloads (a fresh launcher folder used to lose the token,
    // forcing an admin auth_token reset for every update). The old
    // next-to-the-exe file is still read once and migrated up.
    legacyIdentityStorePath_ = configDirectory / "csgo_project_identity.cfg";
    identityStorePath_ = legacyIdentityStorePath_;  // fallback when APPDATA is unset
    if (const char* appData = std::getenv("APPDATA"); appData != nullptr && *appData != '\0') {
        std::error_code ec;
        const std::filesystem::path storeDirectory = std::filesystem::path(appData) / "CsgoProject";
        std::filesystem::create_directories(storeDirectory, ec);
        if (!ec) {
            identityStorePath_ = storeDirectory / "csgo_project_identity.cfg";
        }
    }
    load_identity_tokens();

    status_.message = "Connecting to the community backend...";
}

void InventoryManager::connect_backend()
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    // However this ends -- connected, refused, host mode -- the lock-free
    // reads (remote_read) see the result.
    struct RefreshRemoteSnapshot {
        InventoryManager& self;
        ~RefreshRemoteSnapshot() { self.publish_remote_snapshot_locked(); }
    } refreshRemoteSnapshot{*this};

    // 3a. Host mode: direct database connection. Deliberately NOT gated on
    //     Steam detection — a VPS without a Steam client must still be able to
    //     host the inventory service for remote players.
    if (settings_.enabled && (host_ui_mode() || headless_mode()) && !host_has_port()) {
        // 20 Dec 2026: no port, no database work. See host_has_port.
        status_.message = "Not hosting: the host's port is in use by another program on this PC, so the database was "
                          "left alone. Close the other host or launcher; this one keeps trying.";
        return;
    }
    if (settings_.enabled) {
        // 8 Nov 2026: the table setup and start-up tidy-up run with a long
        // wait. They touch whole tables, and on a busy database one of them
        // took over 4 seconds, timed out, and the host did not host at all.
        // The players' requests then get the usual short wait: the connection
        // is opened again with the normal settings once the setup is done.
        DatabaseSettings setupSettings = settings_;
        setupSettings.readTimeoutSeconds = 300;
        if (!database_.connect(setupSettings)) {
            status_.message = "Database unreachable (" + database_.last_error() + "); using local inventory.";
            return;
        }

        repository_ = std::make_unique<InventoryRepository>(database_);
        if (!repository_->ensure_schema()) {
            status_.message = "Database schema setup failed (" + database_.last_error() + "); using local inventory.";
            repository_.reset();
            database_.disconnect();
            return;
        }
        database_.disconnect();
        if (!database_.connect(settings_)) {
            status_.message = "Database unreachable (" + database_.last_error() + "); using local inventory.";
            repository_.reset();
            return;
        }

        status_.backendMode = BackendMode::HostDatabase;
        {
            // The auction house's own connection for its item checks
            // (22 Oct 2026, evening): connects on first use.
            std::lock_guard<std::mutex> listing(listingReadMutex_);
            listingReadRepository_.reset();
            listingReadDatabase_.disconnect();
            listingReadSettings_ = settings_;
            listingReadEnabled_ = true;
        }
        {
            // The website's item reads connect again with these settings.
            std::lock_guard<std::mutex> web(webReadMutex_);
            webReadRepository_.reset();
            webReadDatabase_.disconnect();
            webReadRetryAt_ = {};
        }
        // 20 Dec 2026: the host's one price list, CSFloat first (only the
        // host holds the key, from this same file). Without a key it stays
        // off and the sheet answers, as before. Once per process.
        if (!settings_.csfloatApiKey.empty()) {
            std::filesystem::path assetDir = module_directory() / "assets";
            if (!std::filesystem::exists(assetDir / "price_sheet.tsv")) {
                assetDir = module_directory() / ".." / "assets";
            }
            MonthPriceSwitch::use_file(module_directory() / "csgo_project_month_prices.cfg");
            HostMarketPrices::instance().configure(assetDir, module_directory() / "host_month_prices.tsv",
                                                   settings_.csfloatApiKey, settings_.csfloatThinMarketRule);
            // 20 Dec 2026 (the owner: "only update prices say once per week when
            // the host is quiet"): the shop's weekly prices, from that list,
            // taken in the clear-outs' quiet hours. Every case, capsule and
            // souvenir package the launcher's shop lists (shop_commands).
            std::vector<std::string> shopNames;
            std::unordered_set<std::string> seenShop;
            for (const ItemCatalogEntry& entry : all_catalog_entries()) {
                if (entry.collection != std::string_view("Cases")) {
                    continue;
                }
                if (!is_weapon_case_name(entry.name) && !is_sticker_container_name(entry.name) &&
                    entry.name.find("Souvenir Package") == std::string_view::npos) {
                    continue;
                }
                if (seenShop.insert(std::string(entry.name)).second) {
                    shopNames.emplace_back(entry.name);
                }
            }
            const std::filesystem::path upkeepFile = module_directory() / "csgo_project_upkeep.cfg";
            HostShopPrices::instance().configure(
                module_directory() / "host_shop_prices.tsv", std::move(shopNames),
                [](const std::string& name, bool& pending) {
                    return HostMarketPrices::instance().name_value_cents(name, pending);
                },
                [](const std::string& name) { return HostMarketPrices::instance().sheet_cents(name); },
                [upkeepFile](long long now) -> int {
                    // The same quiet hours as the clear-outs, read fresh so a
                    // change to the file counts without a restart.
                    std::ifstream in(upkeepFile);
                    std::stringstream text;
                    text << in.rdbuf();
                    const HostUpkeep::Settings upkeep = HostUpkeep::parse_settings(text.str());
                    if (!HostUpkeep::in_busy_hours(now, upkeep.quietFromHour, upkeep.quietToHour)) {
                        return 0;
                    }
                    return HostUpkeep::in_busy_hours(now + 3600, upkeep.quietFromHour, upkeep.quietToHour) ? 1 : 2;
                });
        }
        status_.databaseConnected = true;
        status_.schemaReady = true;

        // Say the cutover out loud, ONCE, on the startup that performs it.
        //
        // A wipe that nobody is told about is indistinguishable from a bug: the
        // operator's own inventory empties, every player reports the same, and
        // the only evidence is a table nobody knows to look at. So the counts
        // go in the log at the moment they are produced, and the epoch's date
        // is repeated on every later startup so a host brought up months from
        // now still states which economy it is serving.
        {
            InventoryRepository::EconomyEpoch epoch;
            if (repository_->economy_epoch(epoch) && epoch.establishedAt != 0) {
                char stamp[32] = {0};
                const std::tm* when = std::localtime(&epoch.establishedAt);
                if (when) {
                    std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M", when);
                }
                if (epoch.retiredItems > 0) {
                    log_info("host", "Economy epoch " + std::string(stamp) + ": retired " +
                        std::to_string(epoch.retiredItems) + " pre-mint item(s) across " +
                        std::to_string(epoch.retiredPlayers) +
                        " player(s). They were created before the host began minting and are "
                        "recoverable with: UPDATE item_instances SET deleted = 0 WHERE origin = "
                        "'pre_mint_retired';");
                } else {
                    log_info("host", "Economy epoch " + std::string(stamp) +
                        ": every item on this host was minted by it.");
                }
            }
        }

        // Duplication canary: non-zero means the launcher<->GC identity loop is
        // minting copies somewhere in the fleet — the before/after metric for
        // the Stage B identity work.
        long long duplicateRows = 0;
        if (repository_->count_duplicate_rows(duplicateRows) && duplicateRows > 0) {
            status_.message = "[canary: " + std::to_string(duplicateRows) +
                " duplicate item rows] " + status_.message;
        }

        const std::string servingSuffix = settings_.apiToken.empty()
            ? std::string(")")
            : std::string(", serving remote players)");

        if (!status_.steamDetected) {
            // Pure server box: host the service, no local player sync. Since
            // 8 Nov 2026 the community host is always this, Steam or not.
            status_.message = "Connected to MariaDB (host mode" + servingSuffix +
                ". This machine only serves other players; Steam is not used.";
            return;
        }

        if (!repository_->upsert_player(status_.steamId64, status_.steamPersonaName, status_.inventoryVersion)) {
            status_.message = "Database player setup failed (" + database_.last_error() + "); using local inventory.";
            status_.backendMode = BackendMode::Disabled;
            {
                std::lock_guard<std::mutex> listing(listingReadMutex_);
                listingReadEnabled_ = false;
                listingReadRepository_.reset();
                listingReadDatabase_.disconnect();
            }
            status_.databaseConnected = false;
            status_.schemaReady = false;
            repository_.reset();
            database_.disconnect();
            return;
        }

        // Loadout + storage units (loaded for future features; not fatal).
        repository_->load_loadout(status_.steamId64, loadout_);
        repository_->load_storage_units(status_.steamId64, storageUnits_);
        refresh_own_admin_flags_locked();
        // The chosen name, if this player picked one, over the Steam persona.
        {
            std::string chosen;
            if (repository_->get_player_display_name(status_.steamId64, chosen) && !chosen.empty()) {
                status_.personaName = chosen;
                status_.displayNameChosen = true;
                publish_identity();
            }
        }

        status_.message = "Connected to MariaDB as " +
            (status_.personaName.empty() ? std::to_string(status_.steamId64) : status_.personaName) +
            " (inventory v" + std::to_string(status_.inventoryVersion) + ", host mode" + servingSuffix;
        return;
    }

    if (!status_.steamDetected) {
        status_.message = "Steam user not detected; using local accounts.";
        return;
    }

    // 3b. Remote mode: talk to the hosting machine's inventory service.
    if (!serviceSettings_.serviceUrl.empty()) {
        CoordinatorSettings clientSettings;
        clientSettings.coordinatorUrl = serviceSettings_.serviceUrl;
        serviceClient_ = std::make_unique<CoordinatorApiClient>(clientSettings);

        std::vector<std::string> lines;
        std::string error;
        const bool pinged = remote_call("ping", "token=" + serviceSettings_.token + "\n", lines, error);
        if (!pinged) {
            // `error` comes from the HTTP client and can carry the host it
            // failed to reach, so it is kept OFF status_.message -- which
            // Diagnostics displays -- and parked in lastLoadError_, which is
            // where the raw text of a failed backend call already lives and
            // which nothing shows to a player.
            lastLoadError_ = error;
            status_.message = "Inventory service unreachable; using local inventory.";
            serviceClient_.reset();
            return;
        }

        status_.backendMode = BackendMode::RemoteService;
        status_.databaseConnected = true;
        status_.schemaReady = true;
        // STATE ONLY -- no address.
        //
        // This used to name serviceSettings_.serviceUrl, which put the
        // community host's address into Diagnostics, into every screenshot of
        // Diagnostics, and into every log file a player pastes into a support
        // thread. The URL is not a diagnostic: a player cannot act on it, and
        // the two states that matter -- connected, or not -- are carried by
        // this sentence and by backendMode without it.
        //
        // configured_service_url() still returns it for the code that needs to
        // dial it, which is the only thing that ever needed it.
        status_.message = "Connected to the inventory service as " +
            (status_.personaName.empty() ? std::to_string(status_.steamId64) : status_.personaName) + ".";
        return;
    }

    status_.message = "Steam user detected. No database or inventory service configured; using local inventory.";
}

// H4: re-checks that the hosted database is actually there, and tells the truth
// about it.
bool InventoryManager::refresh_database_health()
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase) {
        return status_.databaseConnected;
    }

    std::vector<DbRow> rows;
    const bool alive = database_.query("SELECT 1", {}, rows);
    const bool wasConnected = status_.databaseConnected;

    if (!alive) {
        if (wasConnected) {
            status_.databaseConnected = false;
            status_.schemaReady = false;
            status_.message = "Database unreachable (" + database_.last_error() + ").";
            log_error("host", "Database went down: " + database_.last_error());
        }
        return false;
    }

    if (!wasConnected) {
        status_.databaseConnected = true;
        // A database that just came back is not assumed to be the same one.
        status_.schemaReady = repository_ && repository_->ensure_schema();
        if (!status_.schemaReady) {
            status_.databaseConnected = false;
            log_error("host", "Database is back but the schema check failed: " + database_.last_error());
            return false;
        }
        status_.message = "Connected to MariaDB (host mode).";
        log_info("host", "Database is back up; hosted services are serving again.");
    }
    return true;
}

bool InventoryManager::remote_call(const std::string& action, const std::string& requestBody,
                                   std::vector<std::string>& responseLines, std::string& errorOut)
{
    // Every locked call may change something (reads go through remote_read
    // now), so it retires the short-lived friends answer (22 Oct 2026).
    remoteWriteSerial_.fetch_add(1);
    if (!serviceClient_) {
        errorOut = "Service client not initialised.";
        return false;
    }
    // A delete is the one action whose cost scales with the request: a Clear
    // Inventory names every unlocked item. Batched host-side since M22, but a
    // thousand rows on a busy host is still not an 8-second job, and a call
    // that gives up while the host commits is how a clear got reported as
    // failed and its second press as "already gone" (2026-09-06).
    // A batched mint (18 Oct 2026) opens up to 100 containers in one host
    // transaction; it is quick, but it is not an 8-second-or-nothing job on a
    // busy host either, and an answer lost to a timeout costs a replay.
    // 8 Nov 2026: 12 seconds, up from 8. Since the economy opened, a busy
    // host took longer than 8 seconds on some presses and the button showed
    // WinHTTP error 12002 even though the host went on to finish the job.
    // Kept under the screen's own 15 second limit per call (bridge.ts), so
    // the launcher's answer always reaches the page before it gives up.
    const int timeoutMs = (action == "delete" || action == "mint_unbox_batch" ||
                           action == "mint_tradeup_batch") ? 30000 : 12000;
    const CoordinatorApiResult<std::string> result =
        serviceClient_->post("/v1/invsvc/" + action, requestBody, timeoutMs);
    // Every locked call refreshes what the lock-free reads send (remote_read):
    // the connection and the identity are only ever changed under this lock.
    publish_remote_snapshot_locked();
    if (!result.ok) {
        errorOut = result.errorMessage.empty() ? "transport error" : result.errorMessage;
        return false;
    }
    return check_service_reply(result.data, responseLines, errorOut);
}

// The ok/error check every service answer gets.
bool InventoryManager::check_service_reply(const std::string& body, std::vector<std::string>& responseLines,
                                           std::string& errorOut)
{
    responseLines = split_lines(body);
    if (line_value(responseLines, "ok") != "1") {
        const std::string serviceError = decode_field(line_value(responseLines, "error"));
        errorOut = serviceError.empty() ? "service rejected the request" : serviceError;
        // Every request of a banned account is answered with this, whatever
        // it asked for. Remembered so the launcher can act on it without
        // waiting for a sign-in (take_ban_refusal).
        // 22 Dec 2026: the same when the host no longer knows this launcher's
        // sign-in. The launcher then asks for its inventory again, and goes to
        // the lock screen if that is refused too.
        if (errorOut.rfind("You are banned", 0) == 0 || errorOut.rfind("Identity token mismatch", 0) == 0) {
            banRefusalSeen_.store(true);
        }
        return false;
    }
    return true;
}

InventoryManager::RemoteSnapshot InventoryManager::remote_snapshot() const
{
    std::lock_guard<std::mutex> lock(remoteSnapshotMutex_);
    return remoteSnapshot_;
}

// Caller holds backendMutex_.
void InventoryManager::publish_remote_snapshot_locked()
{
    RemoteSnapshot next;
    next.steamId64 = status_.steamId64;
    if (status_.backendMode == BackendMode::RemoteService && serviceClient_ && ready() && status_.steamId64 != 0) {
        next.usable = true;
        next.client = serviceClient_;
        next.header = own_request_header();
        next.serviceUrl = serviceSettings_.serviceUrl;
        next.serviceToken = serviceSettings_.token;
        next.identityToken = identity_token_for(status_.steamId64);
    }
    std::lock_guard<std::mutex> lock(remoteSnapshotMutex_);
    remoteSnapshot_ = std::move(next);
}

// READS WITHOUT THE BACKEND LOCK (22 Oct 2026). backendMutex_ is held for the
// whole of every remote call, so one slow write -- a Clear inventory (9 s in the
// 21 Oct log), a save push, a batch of mints -- held every read in the launcher
// behind it: the friends list, the missions board, the team page and the auction
// house all came back together the moment the delete did, 9-12 s late.
int InventoryManager::remote_read(const std::string& action, const std::string& extraBody,
                                  std::vector<std::string>& lines, std::string& errorOut)
{
    const RemoteSnapshot snapshot = remote_snapshot();
    if (!snapshot.usable || !snapshot.client) {
        return -1;
    }
    const CoordinatorApiResult<std::string> result =
        snapshot.client->post("/v1/invsvc/" + action, snapshot.header + extraBody, 12000);  // see remote_call
    if (!result.ok) {
        errorOut = result.errorMessage.empty() ? "transport error" : result.errorMessage;
        return 0;
    }
    return check_service_reply(result.data, lines, errorOut) ? 1 : 0;
}

InventoryManager::ServiceIdentity InventoryManager::service_identity()
{
    // A remote launcher's answer comes from the snapshot: the team page and
    // the auction house ask for this on every call, and waiting here for a
    // save push or a delete to finish is what held them for seconds.
    {
        const RemoteSnapshot snapshot = remote_snapshot();
        if (snapshot.usable) {
            ServiceIdentity identity;
            identity.steamId64 = snapshot.steamId64;
            identity.identityToken = snapshot.identityToken;
            identity.serviceUrl = snapshot.serviceUrl;
            identity.serviceToken = snapshot.serviceToken;
            identity.ready = true;
            return identity;
        }
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    ServiceIdentity identity;
    identity.steamId64 = status_.steamId64;
    identity.identityToken = identity_token_for(status_.steamId64);
    if (status_.backendMode == BackendMode::HostDatabase) {
        identity.hostsLocally = true;
        identity.serviceToken = settings_.apiToken;
        identity.ready = repository_ != nullptr && status_.steamId64 != 0;
    } else if (status_.backendMode == BackendMode::RemoteService) {
        identity.serviceUrl = serviceSettings_.serviceUrl;
        identity.serviceToken = serviceSettings_.token;
        identity.ready = serviceClient_ != nullptr && status_.steamId64 != 0;
    }
    return identity;
}

std::string InventoryManager::own_request_header() const
{
    std::ostringstream request;
    request << "token=" << serviceSettings_.token << '\n'
            << "steam=" << status_.steamId64 << '\n'
            // The Steam persona, not the shown name: the host keeps
            // persona_name following Steam and lays the chosen name over it.
            << "persona=" << encode_field(status_.steamPersonaName) << '\n'
            << "ptoken=" << identity_token_for(status_.steamId64) << '\n'
            // 22 Dec 2026: this launcher can sign in through Steam when the
            // host asks for it (account_claim_rules.hpp).
            << "claim=1\n";
    return request.str();
}

bool InventoryManager::parse_service_item_line(const std::string& line, InventoryItem& itemOut)
{
    return parse_item_line(line, itemOut);
}

std::string InventoryManager::service_item_line(const InventoryItem& item)
{
    // The writer the service's own answers use, for the actions that live in
    // other files (the Season Pass, src/inventory_pass.cpp).
    std::ostringstream out;
    append_item_line(out, item);
    return out.str();
}

// Parses ITEM lines from a service response into items (remote mode).
void InventoryManager::parse_response_items(const std::vector<std::string>& lines,
                                            std::vector<InventoryItem>& itemsOut)
{
    itemsOut.clear();
    for (const auto& line : lines) {
        InventoryItem item;
        if (line.rfind("ITEM\t", 0) == 0 && parse_item_line(line, item)) {
            // C1: local ids are assigned by the adopt path from the launcher's
            // reserved band — NEVER from dbItemId. Sharing the community-wide
            // AUTO_INCREMENT space made adopts renumber kept-local items on id
            // collisions, which re-keyed GC-unbound items in inventory.txt and
            // fuelled the duplication loop. Authoritative identity stays
            // dbItemId + clientUid.
            item.itemId = 0;
            itemsOut.push_back(std::move(item));
        }
    }
}

void InventoryManager::parse_response_default_equips(const std::vector<std::string>& lines,
                                                     std::vector<DefaultEquip>& defaultEquipsOut)
{
    defaultEquipsOut.clear();
    for (const auto& line : lines) {
        if (line.rfind("DEFEQ\t", 0) != 0) {
            continue;
        }
        const std::vector<std::string> parts = split_tabs(line);
        if (parts.size() < 4) {
            continue;
        }
        DefaultEquip defaultEquip;
        defaultEquip.itemDefinition = std::atoi(parts[1].c_str());
        defaultEquip.classId = std::atoi(parts[2].c_str());
        defaultEquip.slotId = std::atoi(parts[3].c_str());
        defaultEquipsOut.push_back(defaultEquip);
    }
}

// True when this launcher may administrate other players' inventories. UI gating
// only: the launcher is an admin build AND the backend granted this Steam id the
// spawn capability.
bool InventoryManager::can_admin_spawn() const
{
#ifndef CS_ADMIN_BUILD
    return false;  // player builds carry no admin surface at all
#else
    // UI gating only — the hosted service re-checks the admin_whitelist
    // table on every privileged request regardless of what this returns.
    if (!status_.isAdmin || !status_.adminPerms.spawnItems) {
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        return status_.databaseConnected && status_.schemaReady;
    }
    return status_.backendMode == BackendMode::RemoteService && status_.databaseConnected;
#endif
}

// Re-reads this player's admin_whitelist row (host mode only; remote launchers
// receive their flags with the load response). Requires backendMutex_.
void InventoryManager::refresh_own_admin_flags_locked()
{
    status_.isAdmin = false;
    status_.adminPerms = AdminPermissions{};
    if (status_.backendMode != BackendMode::HostDatabase || !repository_ || status_.steamId64 == 0) {
        return;
    }
    AdminPermissions perms;
    bool isAdmin = false;
    if (repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin)) {
        status_.isAdmin = isAdmin;
        status_.adminPerms = perms;
    }
}

// mint.event and integrity.event, at most one every two seconds each (22 Oct
// 2026).
void InventoryManager::broadcast_coalesced(const std::string& eventName, const std::string& payloadJson)
{
    if (!eventBroadcaster_) {
        return;
    }
    constexpr auto kWindow = std::chrono::seconds(2);
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(coalescedMutex_);
    CoalescedBroadcast& slot = coalesced_[eventName];
    if (now - slot.lastSent >= kWindow) {
        slot.lastSent = now;
        eventBroadcaster_(eventName, payloadJson);
        return;
    }
    {
        std::lock_guard<std::mutex> owedLock(slot.owed->mutex);
        slot.owed->payload = payloadJson;
        if (slot.owed->pending) {
            return;  // a send is already waiting for the window to close
        }
        slot.owed->pending = true;
    }
    // One short-lived thread per window at most. It owns copies of what it
    // needs and never touches `this`, so a manager torn down meanwhile is
    // left alone.
    const auto delay = std::chrono::duration_cast<std::chrono::milliseconds>(kWindow - (now - slot.lastSent));
    slot.lastSent += kWindow;
    std::thread([broadcaster = eventBroadcaster_, eventName, owed = slot.owed, delay]() {
        std::this_thread::sleep_for(delay);
        std::string text;
        {
            std::lock_guard<std::mutex> owedLock(owed->mutex);
            text = owed->payload;
            owed->pending = false;
        }
        broadcaster(eventName, text);
    }).detach();
}

void InventoryManager::set_event_broadcaster(EventBroadcaster broadcaster)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    eventBroadcaster_ = std::move(broadcaster);
}

void InventoryManager::set_ban_enforcer(BanEnforcer enforcer)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    banEnforcer_ = std::move(enforcer);
}


void InventoryManager::set_name_changed_handler(NameChangedHandler handler)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    nameChangedHandler_ = std::move(handler);
}

// One scope of a ban was lifted. The game servers are only told to let the
// player back in when no ban of ANY scope is left standing: lifting the
// matchmaking half of somebody who is also banned from everything must not
// open the door.
void InventoryManager::notify_ban_lifted_locked(unsigned long long steamId64)
{
    if (!banEnforcer_ || !repository_) {
        return;
    }
    bool stillBanned = false;
    BanRow remaining;
    if (!repository_->get_active_ban(steamId64, stillBanned, remaining) || stillBanned) {
        return;
    }
    banEnforcer_(steamId64, false, std::string());
}

bool InventoryManager::is_player_banned(unsigned long long steamId64, std::string& reasonOut, BanScope at)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    reasonOut.clear();
    if (status_.backendMode != BackendMode::HostDatabase || !repository_ || steamId64 == 0) {
        return false;
    }
    bool banned = false;
    BanRow ban;
    if (!repository_->get_active_ban(steamId64, banned, ban, at) || !banned) {
        return false;
    }
    reasonOut = format_ban_message(ban);
    return true;
}

bool InventoryManager::is_ban_admin(unsigned long long steamId64)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_ || steamId64 == 0) {
        return false;
    }
    AdminPermissions perms;
    bool isAdmin = false;
    return repository_->get_admin_permissions(steamId64, perms, isAdmin) && isAdmin && perms.banPlayers;
}

bool InventoryManager::is_staff(unsigned long long steamId64)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_ || steamId64 == 0) {
        return false;
    }
    AdminPermissions perms;
    bool isAdmin = false;
    return repository_->get_admin_permissions(steamId64, perms, isAdmin) && isAdmin;
}

MemberPerks InventoryManager::host_member_perks()
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    MemberPerks perks;
    if (status_.backendMode == BackendMode::HostDatabase && repository_) {
        repository_->member_perks(perks);
    }
    return perks;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool InventoryManager::list_community_players(std::vector<std::pair<unsigned long long, std::string>>& playersOut,
                                              std::string& errorOut)
{
#ifndef CS_ADMIN_BUILD
    playersOut.clear();
    errorOut = "This launcher build has no admin capabilities.";
    return false;
#else
    std::lock_guard<std::mutex> lock(backendMutex_);
    playersOut.clear();

    if (!can_admin_spawn()) {
        errorOut = "Admin access is not configured for this account.";
        return false;
    }

    if (status_.backendMode == BackendMode::HostDatabase) {
        // Host mode still re-checks the whitelist per call — the cached UI
        // flag could be stale after a SQL-side permission change.
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) ||
            !isAdmin || !perms.spawnItems) {
            errorOut = "Admin access denied.";
            return false;
        }
        if (!repository_->list_players(playersOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        return true;
    }

    std::vector<std::string> lines;
    if (!remote_call("players", own_request_header(), lines, errorOut)) {
        return false;
    }
    for (const auto& line : lines) {
        if (line.rfind("PLAYER\t", 0) != 0) {
            continue;
        }
        const std::vector<std::string> parts = split_tabs(line);
        if (parts.size() < 3) {
            continue;
        }
        playersOut.emplace_back(std::strtoull(parts[1].c_str(), nullptr, 10), decode_field(parts[2]));
    }
    return true;
#endif
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool InventoryManager::spawn_items_for(unsigned long long targetSteamId64,
                                       std::vector<InventoryItem> items,
                                       std::string& errorOut)
{
#ifndef CS_ADMIN_BUILD
    (void)targetSteamId64;
    (void)items;
    errorOut = "This launcher build has no admin capabilities.";
    return false;
#else
    std::lock_guard<std::mutex> lock(backendMutex_);

    if (!can_admin_spawn()) {
        errorOut = "Admin access is not configured for this account.";
        return false;
    }
    if (targetSteamId64 == 0 || items.empty()) {
        errorOut = "Nothing to spawn.";
        return false;
    }

    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) ||
            !isAdmin || !perms.spawnItems) {
            errorOut = "Admin access denied.";
            return false;
        }
        int version = 0;
        std::ostringstream detail;
        detail << items.size() << " item(s):";
        for (const auto& item : items) {
            detail << ' ' << item.itemName << ';';
        }
        if (!repository_->upsert_player(targetSteamId64, std::string(), version)) {
            errorOut = repository_->last_error();
            return false;
        }
        if (!spawn_or_pay_locked(targetSteamId64, items, version)) {
            errorOut = repository_->last_error();
            return false;
        }
        repository_->audit_admin_action(status_.steamId64, "spawn_items", targetSteamId64, detail.str());
        if (eventBroadcaster_) {
            eventBroadcaster_("inv.update", "{\"steamId\":\"" + std::to_string(targetSteamId64) + "\"}");
        }
        return true;
    }

    std::ostringstream request;
    request << own_request_header()
            << "target=" << targetSteamId64 << '\n';
    for (const auto& item : items) {
        append_item_line(request, item);
    }
    std::vector<std::string> lines;
    return remote_call("spawn", request.str(), lines, errorOut);
#endif
}

}  // namespace cs
