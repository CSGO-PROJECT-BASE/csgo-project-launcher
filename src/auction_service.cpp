// The auction house on the host: listing, bidding, ending, paying out, and the
// prize pool's cut. What other files may use from here is listed in
// auction_service.hpp.

#include "auction_service/auction_service_internal.hpp"

namespace cs {

namespace {

constexpr int kTickSeconds = 1;
constexpr int kSettleBatch = 20;
constexpr int kMaxSettleAttempts = 5;
constexpr long long kOutcomeWindowSeconds = 7 * 86400;
constexpr long long kMaxBuyNowCents = 1000000000;  // Buy Now ceiling, US cents (4 Nov 2026)

std::string trimmed(const std::string& text)
{
    std::size_t start = 0;
    while (start < text.size() && (text[start] == ' ' || text[start] == '\t')) ++start;
    std::size_t stop = text.size();
    while (stop > start && (text[stop - 1] == ' ' || text[stop - 1] == '\t' || text[stop - 1] == '\n' ||
                            text[stop - 1] == '\r')) {
        --stop;
    }
    return text.substr(start, stop - start);
}

// The read lane serving this thread's current request (22 Oct 2026, evening),
// or null: see AuctionService::repo().
thread_local AuctionRepository* tlsReadRepository = nullptr;
}  // namespace

AuctionRepository& AuctionService::repo()
{
    return tlsReadRepository != nullptr ? *tlsReadRepository : repository_;
}

// Requests that change nothing in the database. Each one is served on a read
// lane, without mutex_ (see ReadLane in the header). quicksell_quote is here:
// it prices a selection and sells nothing; quicksell_sell prices it again
// under the lock before it sells.
bool AuctionService::is_read_action(const std::string& action)
{
    return action == "features" || action == "list" || action == "get" || action == "mine" ||
           action == "outbid" || action == "quicksell_quote" || action == "admin_config" ||
           action == "admin_list" || action == "admin_quicksell_list";
}

// ---------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------

bool AuctionService::Config::b(const std::string& key) const
{
    return i(key) != 0;
}

long long AuctionService::Config::i(const std::string& key) const
{
    const auto it = values.find(key);
    if (it != values.end() && !it->second.empty()) {
        return std::strtoll(it->second.c_str(), nullptr, 10);
    }
    if (const auction_config::KeyDef* def = auction_config::find(key)) {
        return std::strtoll(def->defaultValue, nullptr, 10);
    }
    return 0;
}

std::string AuctionService::Config::s(const std::string& key) const
{
    const auto it = values.find(key);
    if (it != values.end()) {
        return it->second;
    }
    if (const auction_config::KeyDef* def = auction_config::find(key)) {
        return def->defaultValue;
    }
    return std::string();
}

std::vector<long long> AuctionService::Config::durations() const
{
    std::vector<long long> minutes = team_config::parse_int_list(s("auction_durations_minutes"));
    std::vector<long long> out;
    for (long long m : minutes) {
        if (m >= 1 && m <= 60 * 24 * 31) {
            out.push_back(m);
        }
    }
    if (out.empty()) {
        out = {5, 10, 30, 60, 180, 480, 1440, 10080};
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

AuctionService::~AuctionService()
{
    stop();
}

void AuctionService::configure(const std::filesystem::path& configDirectory)
{
    std::lock_guard<std::mutex> lock(mutex_);
    DatabaseSettings settings = load_database_settings(configDirectory / "csgo_project_db.cfg");
    apiToken_ = settings.apiToken;
    for (ReadLane& lane : readLanes_) {
        std::lock_guard<std::mutex> laneLock(lane.mutex);
        lane.repository.configure(settings);
    }
    repository_.configure(std::move(settings));
}

void AuctionService::set_logger(Logger logger)
{
    std::lock_guard<std::mutex> lock(mutex_);
    logger_ = std::move(logger);
}

void AuctionService::set_broadcaster(Broadcaster broadcaster)
{
    std::lock_guard<std::mutex> lock(mutex_);
    broadcaster_ = std::move(broadcaster);
}

void AuctionService::set_inventory(std::shared_ptr<AuctionInventory> inventory)
{
    std::lock_guard<std::mutex> lock(providerMutex_);
    inventory_ = std::move(inventory);
}

void AuctionService::set_member_sale_terms(MemberSaleTermsLookup lookup)
{
    std::lock_guard<std::mutex> lock(providerMutex_);
    memberTerms_ = std::move(lookup);
}

AuctionService::MemberSaleTerms AuctionService::member_terms(unsigned long long steamId, int houseTaxPercent) const
{
    MemberSaleTermsLookup lookup;
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        lookup = memberTerms_;
    }
    MemberSaleTerms terms;
    if (lookup && steamId != 0) {
        terms = lookup(steamId, houseTaxPercent);
    }
    if (terms.auctionTaxPercent < 0 || terms.auctionTaxPercent > houseTaxPercent) {
        terms.auctionTaxPercent = houseTaxPercent;
    }
    terms.quickSellBonusPercent = std::max(0, std::min(50, terms.quickSellBonusPercent));
    return terms;
}

void AuctionService::log(const std::string& line) const
{
    if (logger_) {
        logger_("[auction] " + line);
    } else {
        log_info("auction", line);
    }
}

void AuctionService::start()
{
    if (running_.exchange(true)) {
        return;
    }
    tickThread_ = std::thread([this] { tick_loop(); });
}

void AuctionService::stop()
{
    if (!running_.exchange(false)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
    }
    tickWake_.notify_all();
    if (tickThread_.joinable()) {
        tickThread_.join();
    }
}

// Holds mutex_; on the way out lets it go and sends what was noted:
// broadcasts to every launcher, and "inv.update" pokes to the players whose
// inventory or wallet changed (through the inventory side, which takes its
// own lock -- never under ours).
AuctionService::Flush::Flush(AuctionService& service) : owner(service)
{
    owner.mutex_.lock();
}

// Sends what has to be told to players, after the lock is let go.
AuctionService::Flush::~Flush()
{
    std::vector<std::pair<std::string, std::string>> due;
    due.swap(owner.pendingBroadcasts_);
    std::vector<unsigned long long> pokes;
    pokes.swap(owner.pendingInventoryPokes_);
    const Broadcaster broadcaster = owner.broadcaster_;
    owner.mutex_.unlock();
    std::shared_ptr<AuctionInventory> inventory;
    {
        std::lock_guard<std::mutex> lock(owner.providerMutex_);
        inventory = owner.inventory_;
    }
    try {
        if (broadcaster) {
            for (const auto& message : due) {
                broadcaster(message.first, message.second);
            }
        }
        if (inventory) {
            std::sort(pokes.begin(), pokes.end());
            pokes.erase(std::unique(pokes.begin(), pokes.end()), pokes.end());
            for (unsigned long long steamId : pokes) {
                if (steamId != 0 && steamId != kAuctionEscrowSteamId) {
                    inventory->inventory_changed(steamId);
                }
            }
        }
    } catch (...) {
    }
}

// The auction house's own thread: ends auctions whose time is up.
void AuctionService::tick_loop()
{
    std::unique_lock<std::mutex> lock(mutex_);
    while (running_.load()) {
        const long long now = static_cast<long long>(std::time(nullptr));
        try {
            std::string error;
            if (repo().ensure_connected(error) && repo().ensure_auction_schema(error)) {
                settle_due_locked(now);
            }
            if (poolBroadcastOwed_ && now - lastPoolBroadcastAt_ >= kPoolBroadcastSeconds) {
                json::Value payload = json::Value::object();
                payload.set("scope", "pool");
                broadcast_locked("auction.update", payload);
            }
            if (!pendingBroadcasts_.empty() || !pendingInventoryPokes_.empty()) {
                // The same send-after-unlock the request path does (Flush),
                // spelled out because this thread already holds the lock.
                std::vector<std::pair<std::string, std::string>> due;
                due.swap(pendingBroadcasts_);
                std::vector<unsigned long long> pokes;
                pokes.swap(pendingInventoryPokes_);
                const Broadcaster broadcaster = broadcaster_;
                std::shared_ptr<AuctionInventory> inventory;
                {
                    std::lock_guard<std::mutex> providers(providerMutex_);
                    inventory = inventory_;
                }
                lock.unlock();
                try {
                    if (broadcaster) {
                        for (const auto& message : due) {
                            broadcaster(message.first, message.second);
                        }
                    }
                    if (inventory) {
                        std::sort(pokes.begin(), pokes.end());
                        pokes.erase(std::unique(pokes.begin(), pokes.end()), pokes.end());
                        for (unsigned long long steamId : pokes) {
                            if (steamId != 0 && steamId != kAuctionEscrowSteamId) {
                                inventory->inventory_changed(steamId);
                            }
                        }
                    }
                } catch (...) {
                }
                lock.lock();
            }
        } catch (const std::exception& exception) {
            log(std::string("auction tick failed: ") + exception.what());
        } catch (...) {
            log("auction tick failed.");
        }
        tickWake_.wait_for(lock, std::chrono::seconds(kTickSeconds), [this] { return !running_.load(); });
    }
}

// ---------------------------------------------------------------------------
// The prize pool, for the team service
// ---------------------------------------------------------------------------

bool AuctionService::pool_balance(long long& centsOut, std::string& errorOut)
{
    centsOut = 0;
    errorOut.clear();
    std::lock_guard<std::mutex> lock(mutex_);
    if (!repo().ensure_connected(errorOut) || !repo().ensure_auction_schema(errorOut)) {
        return false;
    }
    if (!repo().prize_pool_balance(centsOut)) {
        errorOut = repo().last_error();
        return false;
    }
    return true;
}

bool AuctionService::pool_add(long long deltaCents, const std::string& source, const std::string& ref,
                              unsigned long long actor, const std::string& note, bool& alreadyOut,
                              std::string& errorOut)
{
    alreadyOut = false;
    errorOut.clear();
    std::lock_guard<std::mutex> lock(mutex_);
    if (!repo().ensure_connected(errorOut) || !repo().ensure_auction_schema(errorOut)) {
        return false;
    }
    if (!repo().prize_pool_add(deltaCents, source, ref, actor, note, static_cast<long long>(std::time(nullptr)),
                                    alreadyOut)) {
        errorOut = repo().last_error();
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Replies and helpers
// ---------------------------------------------------------------------------

TeamHttpReply AuctionService::ok(json::Value result) const
{
    result.set("ok", true);
    TeamHttpReply reply;
    reply.status = 200;
    reply.body = result.serialize();
    return reply;
}

TeamHttpReply AuctionService::fail(int status, const std::string& message) const
{
    json::Value result = json::Value::object();
    result.set("ok", false);
    result.set("error", message);
    TeamHttpReply reply;
    reply.status = status;
    reply.body = result.serialize();
    return reply;
}

void AuctionService::broadcast_locked(const std::string& event, const json::Value& payload)
{
    if (event == "auction.update" && payload.is_object() && payload["scope"].as_string() == "pool") {
        const long long now = static_cast<long long>(std::time(nullptr));
        if (now - lastPoolBroadcastAt_ < kPoolBroadcastSeconds) {
            poolBroadcastOwed_ = true;  // the tick sends it when the window is up
            return;
        }
        lastPoolBroadcastAt_ = now;
        poolBroadcastOwed_ = false;
    }
    pendingBroadcasts_.emplace_back(event, payload.is_object() ? payload.serialize() : std::string("{}"));
}

void AuctionService::notify_locked(unsigned long long steamId, const std::string& kind, const std::string& title,
                                   const std::string& detail, unsigned long long auctionId, long long now)
{
    if (steamId == 0 || steamId == kAuctionEscrowSteamId) {
        return;
    }
    repo().add_notification(steamId, kind, title, detail, "{\"auctionId\":\"" + id_text(auctionId) + "\"}", now);
}

// Reads the settings, kept for a short time.
bool AuctionService::load_config_locked(Config& configOut)
{
    const long long now = static_cast<long long>(std::time(nullptr));
    long long generation = 0;
    {
        std::lock_guard<std::mutex> cache(cacheMutex_);
        if (cachedConfigAt_ != 0 && now - cachedConfigAt_ < kConfigTtlSeconds) {
            configOut = cachedConfig_;
            return true;
        }
        generation = configGeneration_;
    }
    if (!repo().load_auction_config(configOut.values)) {
        return false;
    }
    std::lock_guard<std::mutex> cache(cacheMutex_);
    if (generation == configGeneration_) {
        cachedConfig_ = configOut;
        cachedConfigAt_ = now;
    }
    return true;
}

long long AuctionService::min_next_bid(const Config& config, const AuctionRow& row) const
{
    if (row.currentCents <= 0) {
        return row.startCents;
    }
    const long long percent = config.i("auction_min_increment_percent");
    const long long byPercent = (row.currentCents * percent + 99) / 100;  // ceil
    const long long floor = config.i("auction_min_increment_cents");
    return row.currentCents + std::max(byPercent, std::max(floor, 1LL));
}

// One auction as the page gets it.
json::Value AuctionService::auction_json(const AuctionRow& row, const Config& config, unsigned long long viewer) const
{
    json::Value entry = json::Value::object();
    entry.set("auctionId", id_text(row.auctionId));
    entry.set("sellerSteamId", id_text(row.sellerSteamId));
    entry.set("sellerName", row.sellerName);
    entry.set("itemLine", row.itemLine);  // the bridge turns this into a TradeItem
    entry.set("itemName", row.itemName);
    entry.set("startCents", row.startCents);
    entry.set("currentCents", row.currentCents);
    entry.set("minNextBidCents", min_next_bid(config, row));
    // Buy Now (4 Nov 2026). buyNowOpen: still pressable -- the auction is
    // open and the bidding has not reached the price.
    entry.set("buyNowCents", row.buyNowCents);
    entry.set("buyNowOpen", row.buyNowCents > 0 && row.status == "open" && row.currentCents < row.buyNowCents);
    entry.set("highBidderSteamId", row.highBidderSteamId == 0 ? std::string() : id_text(row.highBidderSteamId));
    entry.set("highBidderName", row.highBidderName);
    entry.set("bidCount", row.bidCount);
    entry.set("createdAt", row.createdAt);
    entry.set("endsAt", row.endsAt);
    entry.set("originalEndsAt", row.originalEndsAt);
    entry.set("extensions", row.extensions);
    entry.set("status", row.status);
    entry.set("settledAt", row.settledAt);
    entry.set("saleCents", row.saleCents);
    entry.set("sellerNetCents", row.sellerNetCents);
    entry.set("taxCents", row.taxCents);
    entry.set("poolCents", row.poolCents);
    entry.set("cancelReason", row.cancelReason);
    entry.set("isSeller", viewer != 0 && viewer == row.sellerSteamId);
    entry.set("isHighBidder", viewer != 0 && viewer == row.highBidderSteamId);
    // Float rank (12 Oct 2026): No.1 is the lowest float of this exact skin
    // on the host. Only there when prime_float_ranks_locked looked it up.
    AuctionFloatRank rank;
    {
        std::lock_guard<std::mutex> cache(cacheMutex_);
        const auto kept = floatRanks_.find(row.itemId);
        if (kept != floatRanks_.end()) {
            rank = kept->second.rank;
        }
    }
    if (rank.rank >= 1) {
        entry.set("floatRank", static_cast<long long>(rank.rank));
        entry.set("floatRankOf", static_cast<long long>(rank.total));
    }
    return entry;
}

// Float ranks (12 Oct 2026): looks up, for every skin in `rows` that has no
// fresh answer yet, where its float stands among every copy of that skin on the
// host, and keeps the answers for kFloatRankTtlSeconds. auction_json then adds
// floatRank / floatRankOf from what is kept.
void AuctionService::prime_float_ranks_locked(const std::vector<AuctionRow>& rows, long long now)
{
    std::vector<unsigned long long> wanted;
    {
        std::lock_guard<std::mutex> cache(cacheMutex_);
        if (floatRanks_.size() > 5000) {
            floatRanks_.clear();
        }
        for (const AuctionRow& row : rows) {
            if (row.itemId == 0) continue;
            const auto kept = floatRanks_.find(row.itemId);
            if (kept != floatRanks_.end() && now - kept->second.at < kFloatRankTtlSeconds) continue;
            if (std::find(wanted.begin(), wanted.end(), row.itemId) == wanted.end()) {
                wanted.push_back(row.itemId);
            }
        }
    }
    if (wanted.empty()) {
        return;
    }
    // The lookup itself runs with no lock but the caller's connection.
    std::map<unsigned long long, AuctionFloatRank> found;
    if (!repo().float_ranks_for_items(wanted, found)) {
        // Decoration only: the listings still go out, just without medals.
        log("[auction] float rank lookup failed: " + repo().last_error());
        // 8 Nov 2026: remembered as "no medal" for the usual time, so a busy
        // database is not asked the same slow question on every page view.
        std::lock_guard<std::mutex> cache(cacheMutex_);
        for (unsigned long long id : wanted) {
            FloatRankKept entry;
            entry.at = now;
            floatRanks_[id] = entry;
        }
        return;
    }
    std::lock_guard<std::mutex> cache(cacheMutex_);
    for (unsigned long long id : wanted) {
        FloatRankKept entry;
        const auto hit = found.find(id);
        if (hit != found.end()) entry.rank = hit->second;
        entry.at = now;
        floatRanks_[id] = entry;
    }
}

json::Value AuctionService::bid_json(const AuctionBidRow& bid) const
{
    json::Value entry = json::Value::object();
    entry.set("bidId", id_text(bid.bidId));
    entry.set("bidderSteamId", id_text(bid.bidderSteamId));
    entry.set("bidderName", bid.bidderName);
    entry.set("amountCents", bid.amountCents);
    entry.set("placedAt", bid.placedAt);
    entry.set("status", bid.status);
    return entry;
}

json::Value AuctionService::pool_json_locked()
{
    // 19 Dec 2026: not the full sum (prize_pool_balance). That was a quarter
    // of a second for every launcher, each time the pool moved.
    struct Ledger {
        AuctionRepository& repository;
        bool settled_entry(long long createdUpTo, unsigned long long& entryOut)
        {
            return repository.prize_pool_settled_entry(createdUpTo, entryOut);
        }
        bool sum_up_to(unsigned long long entry, long long& centsOut)
        {
            return repository.prize_pool_sum_up_to(entry, centsOut);
        }
        bool sum_after(unsigned long long entry, long long& centsOut)
        {
            return repository.prize_pool_sum_after(entry, centsOut);
        }
    };
    long long cents = 0;
    const bool ok = poolDisplay_.read(Ledger{repo()}, static_cast<long long>(std::time(nullptr)), cents);
    return ok ? json::Value(cents) : json::Value(-1LL);
}

// ---------------------------------------------------------------------------
// Identity
// ---------------------------------------------------------------------------

// Checks who is asking and what they may do.
bool AuctionService::authorise(const json::Value& root, bool needAdmin, Caller& callerOut, TeamHttpReply& replyOut)
{
    callerOut = Caller{};
    callerOut.now = static_cast<long long>(std::time(nullptr));
    if (apiToken_.empty()) {
        replyOut = fail(503, "Auction service disabled (no api_token configured on the host).");
        return false;
    }
    if (!secret_matches(root["token"].as_string(), apiToken_)) {
        replyOut = fail(401, "Invalid access token.");
        return false;
    }
    std::string connectError;
    if (!repo().ensure_connected(connectError) || !repo().ensure_auction_schema(connectError)) {
        replyOut = fail(503, connectError);
        return false;
    }
    callerOut.steamId = id_of(root["steam"]);
    if (callerOut.steamId == 0 || callerOut.steamId == kAuctionEscrowSteamId) {
        replyOut = fail(401, "No player identity on the request.");
        return false;
    }
    // 22 Oct 2026: the identity token, admin flags and ban state are kept
    // for kCallerTtlSeconds. A token that does not match what is kept is
    // read again before it is refused, so a launcher that just registered a
    // new one is never turned away by the cache.
    const std::string presented = root["ptoken"].as_string();
    // A copy, not a reference into the map (22 Oct 2026, evening): the read
    // lanes use this cache too, so it is only touched under cacheMutex_.
    CallerKept kept;
    {
        std::lock_guard<std::mutex> cache(cacheMutex_);
        if (callerCache_.size() > 2000) {
            callerCache_.clear();
        }
        const auto found = callerCache_.find(callerOut.steamId);
        if (found != callerCache_.end()) {
            kept = found->second;
        }
    }
    const bool fresh = kept.at != 0 && callerOut.now - kept.at < kCallerTtlSeconds;
    if (!fresh || presented.empty() || presented != kept.authToken) {
        CallerKept read;
        if (!repo().get_player_auth_token(callerOut.steamId, read.authToken)) {
            replyOut = fail(503, "Identity lookup failed: " + repo().last_error());
            return false;
        }
        if (!repo().get_admin_flags(callerOut.steamId, read.admin)) {
            replyOut = fail(503, "Admin lookup failed: " + repo().last_error());
            return false;
        }
        if (!repo().is_player_banned(callerOut.steamId, callerOut.now, read.banned)) {
            replyOut = fail(503, "Ban lookup failed: " + repo().last_error());
            return false;
        }
        read.at = callerOut.now;
        kept = read;
        std::lock_guard<std::mutex> cache(cacheMutex_);
        callerCache_[callerOut.steamId] = read;
    }
    if (kept.authToken.empty() || presented.empty() || presented != kept.authToken) {
        replyOut = fail(401, "Identity token mismatch - load the inventory first to register this launcher.");
        return false;
    }
    callerOut.admin = kept.admin;
    callerOut.banned = kept.banned;
    if (!load_config_locked(callerOut.config)) {
        replyOut = fail(503, "Config read failed: " + repo().last_error());
        return false;
    }
    callerOut.params = root["p"].is_object() ? root["p"] : json::Value::object();
    if (needAdmin && (!callerOut.admin.isAdmin || !callerOut.admin.spawnItems)) {
        replyOut = fail(403, "Admin access denied.");
        return false;
    }
    if (callerOut.banned && !needAdmin) {
        replyOut = fail(403, "This account is banned.");
        return false;
    }
    return true;
}

// Every auction request comes in here and goes to the right function below.
TeamHttpReply AuctionService::handle(const std::string& action, const std::string& body)
{
    std::string parseError;
    const json::Value root = json::parse(body, parseError);
    if (!parseError.empty() || !root.is_object()) {
        return fail(400, "Malformed request body.");
    }
    // 22 Oct 2026: a request that took long says so in the host log, with
    // how much of it was waiting for the service lock -- the auction house
    // answered in 7-11 s for a while and nothing said where the time went.
    struct SlowRequestLog {
        const AuctionService& service;
        const std::string& action;
        std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
        std::chrono::steady_clock::time_point locked = started;
        ~SlowRequestLog()
        {
            const auto now = std::chrono::steady_clock::now();
            const long long total =
                std::chrono::duration_cast<std::chrono::milliseconds>(now - started).count();
            if (total >= 500) {
                const long long waited =
                    std::chrono::duration_cast<std::chrono::milliseconds>(locked - started).count();
                service.log("slow request: " + action + " took " + std::to_string(total) + " ms (" +
                            std::to_string(waited) + " ms waiting for " +
                            (readLane ? "a read lane)" : "the service lock)"));
            }
        }
        bool readLane = false;
    } slowLog{*this, action};

    // Reads (22 Oct 2026, evening): served on a lane of their own, never
    // behind mutex_, and never settling (the tick settles every second).
    if (is_read_action(action)) {
        slowLog.readLane = true;
        const unsigned start = nextReadLane_.fetch_add(1);
        ReadLane* lane = nullptr;
        std::unique_lock<std::mutex> laneLock;
        for (int step = 0; step < kReadLanes && lane == nullptr; ++step) {
            ReadLane& candidate = readLanes_[(start + static_cast<unsigned>(step)) % kReadLanes];
            std::unique_lock<std::mutex> attempt(candidate.mutex, std::try_to_lock);
            if (attempt.owns_lock()) {
                lane = &candidate;
                laneLock = std::move(attempt);
            }
        }
        if (lane == nullptr) {
            lane = &readLanes_[start % kReadLanes];
            laneLock = std::unique_lock<std::mutex>(lane->mutex);
        }
        slowLog.locked = std::chrono::steady_clock::now();
        struct UseLane {
            explicit UseLane(AuctionRepository& repository) { tlsReadRepository = &repository; }
            ~UseLane() { tlsReadRepository = nullptr; }
            UseLane(const UseLane&) = delete;
            UseLane& operator=(const UseLane&) = delete;
        } useLane{lane->repository};
        Caller caller;
        TeamHttpReply refusal;
        if (!authorise(root, action.rfind("admin_", 0) == 0, caller, refusal)) {
            return refusal;
        }
        if (action == "features") return act_features(caller);
        if (action == "list") return act_list(caller);
        if (action == "get") return act_get(caller);
        if (action == "mine") return act_mine(caller);
        if (action == "outbid") return act_outbid(caller);
        if (action == "quicksell_quote") return act_quicksell_quote(caller);
        if (action == "admin_config") return act_admin_config(caller);
        if (action == "admin_list") return act_admin_list(caller);
        if (action == "admin_quicksell_list") return act_admin_quicksell_list(caller);
        return fail(404, "Unknown auction action.");
    }

    Flush lock(*this);
    slowLog.locked = std::chrono::steady_clock::now();
    const bool admin = action.rfind("admin_", 0) == 0;
    Caller caller;
    TeamHttpReply refusal;
    if (!authorise(root, admin, caller, refusal)) {
        return refusal;
    }
    // Lazy settlement, like the season rollover: an auction past its end is
    // settled by the next request if the tick has not got to it. Not for the
    // two reads every launcher makes on its own clock (22 Oct 2026): the rules
    // and the outbid badge do not show anything a settlement changes that the
    // tick will not have settled a second later, and settling from inside
    // them put a settlement pass in front of most requests the host served.
    if (action != "features" && action != "outbid" && caller.now - lastSettleAt_ >= 1) {
        settle_due_locked(caller.now);
    }

    if (action == "features") return act_features(caller);
    if (action == "list") return act_list(caller);
    if (action == "get") return act_get(caller);
    if (action == "create") return act_create(caller);
    if (action == "bid") return act_bid(caller);
    if (action == "buynow") return act_buy_now(caller);
    if (action == "cancel") return act_cancel(caller);
    if (action == "mine") return act_mine(caller);
    if (action == "outbid") return act_outbid(caller);
    if (action == "admin_config") return act_admin_config(caller);
    if (action == "admin_config_set") return act_admin_config_set(caller);
    if (action == "admin_list") return act_admin_list(caller);
    if (action == "admin_cancel") return act_admin_cancel(caller);
    if (action == "admin_pool_adjust") return act_admin_pool_adjust(caller);
    if (action == "quicksell_quote") return act_quicksell_quote(caller);
    if (action == "quicksell_sell") return act_quicksell_sell(caller);
    if (action == "quicksell_limit_quote") return act_quicksell_limit_quote(caller);
    if (action == "quicksell_limit_sell") return act_quicksell_limit_sell(caller);
    if (action == "admin_quicksell_list") return act_admin_quicksell_list(caller);
    return fail(404, "Unknown auction action.");
}

// ---------------------------------------------------------------------------
// features / list / get
// ---------------------------------------------------------------------------

TeamHttpReply AuctionService::act_features(const Caller& caller)
{
    json::Value result = json::Value::object();
    result.set("enabled", caller.config.b("auction_enabled"));
    // 25 Oct 2026: the tax THIS player pays, so the listing box and the
    // Auctions page show a member their own lower rate. houseTaxPercent is
    // what everybody else pays.
    const int houseTax = static_cast<int>(std::max(0LL, std::min(100LL, caller.config.i("auction_tax_percent"))));
    const MemberSaleTerms terms = member_terms(caller.steamId, houseTax);
    result.set("taxPercent", static_cast<long long>(terms.auctionTaxPercent));
    result.set("houseTaxPercent", static_cast<long long>(houseTax));
    result.set("memberTier", static_cast<long long>(terms.tier));
    result.set("quickSellBonusPercent", static_cast<long long>(terms.quickSellBonusPercent));
    // The pool's share of THIS player's sale, as a percentage of the price:
    // the house figure scaled down with the tax, one decimal place, the same
    // share the settlement takes.
    {
        const long long housePool = std::max(0LL, std::min<long long>(houseTax, caller.config.i("auction_pool_percent")));
        const double pool = houseTax > 0 ? static_cast<double>(housePool) * terms.auctionTaxPercent / houseTax : 0.0;
        result.set("poolPercent", std::round(pool * 10.0) / 10.0);
    }
    json::Value durations = json::Value::array();
    for (long long m : caller.config.durations()) {
        durations.push_back(m);
    }
    result.set("durationsMinutes", std::move(durations));
    result.set("minStartCents", caller.config.i("auction_min_start_cents"));
    result.set("maxStartCents", caller.config.i("auction_max_start_cents"));
    // 4 Nov 2026: this host takes a Buy Now price on a listing.
    result.set("buyNow", true);
    result.set("maxBuyNowCents", kMaxBuyNowCents);
    result.set("maxOpen", caller.config.i("auction_max_open_per_player"));
    result.set("snipeWindowSeconds", caller.config.i("auction_snipe_window_s"));
    result.set("snipeExtendSeconds", caller.config.i("auction_snipe_extend_s"));
    result.set("wonTradeLockDays", caller.config.i("auction_won_trade_lock_days"));
    result.set("quickSellEnabled", caller.config.b("quicksell_enabled"));
    result.set("quickSellPoolPercent", caller.config.i("quicksell_pool_percent"));
    result.set("isAdmin", caller.admin.isAdmin && caller.admin.spawnItems);
    long long wallet = 0;
    repo().get_wallet_balance(caller.steamId, wallet);
    result.set("walletCents", wallet);
    int open = 0;
    repo().count_open_for_seller(caller.steamId, open);
    result.set("openCount", open);
    result.set("poolCents", pool_json_locked());
    result.set("now", caller.now);
    return ok(std::move(result));
}

// Request: the list of auctions.
TeamHttpReply AuctionService::act_list(const Caller& caller)
{
    AuctionListFilter filter;
    filter.status = caller.params["status"].as_string();
    if (filter.status != "open" && filter.status != "closed") {
        filter.status = "open";
    }
    filter.query = trimmed(caller.params["q"].as_string());
    filter.sort = caller.params["sort"].as_string();
    filter.page = static_cast<int>(caller.params["page"].as_integer(0));
    filter.pageSize = static_cast<int>(caller.params["pageSize"].as_integer(24));
    if (caller.params.has("rarity")) filter.rarity = static_cast<int>(caller.params["rarity"].as_integer(-1));
    if (caller.params.has("itemType")) filter.itemType = static_cast<int>(caller.params["itemType"].as_integer(-1));
    if (filter.status == "closed" && filter.sort.empty()) {
        filter.sort = "recent";
    }
    std::vector<AuctionRow> rows;
    int total = 0;
    if (!repo().list_auctions(filter, rows, total)) {
        return fail(503, "Auction read failed: " + repo().last_error());
    }
    prime_float_ranks_locked(rows, caller.now);
    json::Value list = json::Value::array();
    for (const AuctionRow& row : rows) {
        list.push_back(auction_json(row, caller.config, caller.steamId));
    }
    json::Value result = json::Value::object();
    result.set("auctions", std::move(list));
    result.set("total", total);
    result.set("page", filter.page);
    result.set("pageSize", filter.pageSize);
    result.set("now", caller.now);
    return ok(std::move(result));
}

// Request: one auction.
TeamHttpReply AuctionService::act_get(const Caller& caller)
{
    const unsigned long long auctionId = id_of(caller.params["auctionId"]);
    AuctionRow row;
    bool found = false;
    if (auctionId == 0 || !repo().get_auction(auctionId, row, found) || !found) {
        return fail(404, "That auction does not exist.");
    }
    std::vector<AuctionBidRow> bids;
    repo().list_bids(auctionId, bids);
    json::Value bidList = json::Value::array();
    bool hasBid = false;
    for (const AuctionBidRow& bid : bids) {
        if (bid.bidderSteamId == caller.steamId) hasBid = true;
        bidList.push_back(bid_json(bid));
    }
    json::Value result = json::Value::object();
    prime_float_ranks_locked({row}, caller.now);
    json::Value auction = auction_json(row, caller.config, caller.steamId);
    auction.set("hasBid", hasBid);
    result.set("auction", std::move(auction));
    result.set("bids", std::move(bidList));
    long long wallet = 0;
    repo().get_wallet_balance(caller.steamId, wallet);
    result.set("walletCents", wallet);
    result.set("now", caller.now);
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// create: {dbItemId, startCents, durationMinutes}
// ---------------------------------------------------------------------------

// Request: put an item up.
TeamHttpReply AuctionService::act_create(const Caller& caller)
{
    if (!caller.config.b("auction_enabled")) {
        return fail(403, "The auction house is closed right now.");
    }
    const long long dbItemId = caller.params["dbItemId"].as_integer(0);
    const long long startCents = caller.params["startCents"].as_integer(0);
    const long long minutes = caller.params["durationMinutes"].as_integer(0);
    // Buy Now (4 Nov 2026): optional, 0 = none. Must be above the start, or
    // it would be a fixed-price sale pretending to be an auction.
    const long long buyNowCents = caller.params["buyNowCents"].as_integer(0);
    if (dbItemId <= 0) {
        return fail(400, "That item could not be identified.");
    }
    if (startCents < caller.config.i("auction_min_start_cents") || startCents > caller.config.i("auction_max_start_cents")) {
        return fail(400, "The starting price is out of range.");
    }
    if (buyNowCents < 0 || buyNowCents > kMaxBuyNowCents) {
        return fail(400, "The Buy Now price is out of range.");
    }
    if (buyNowCents > 0 && buyNowCents <= startCents) {
        return fail(400, "The Buy Now price has to be higher than the starting price.");
    }
    const std::vector<long long> durations = caller.config.durations();
    if (std::find(durations.begin(), durations.end(), minutes) == durations.end()) {
        return fail(400, "That auction length is not offered.");
    }
    int open = 0;
    if (!repo().count_open_for_seller(caller.steamId, open)) {
        return fail(503, "Auction read failed: " + repo().last_error());
    }
    if (open >= caller.config.i("auction_max_open_per_player")) {
        return fail(409, "You already have " + std::to_string(open) + " open listings, the most allowed.");
    }
    std::shared_ptr<AuctionInventory> inventory;
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        inventory = inventory_;
    }
    if (!inventory) {
        return fail(503, "This host has no inventory to list from.");
    }
    InventoryItem item;
    std::string itemError;
    if (!inventory->check_listable(caller.steamId, dbItemId, item, itemError)) {
        return fail(409, itemError.empty() ? "That item cannot be listed." : itemError);
    }

    AuctionRow row;
    row.sellerSteamId = caller.steamId;
    row.itemId = static_cast<unsigned long long>(dbItemId);
    row.itemLine = inventory->encode_item(item);
    row.itemName = item.itemName;
    row.rarity = static_cast<int>(item.rarity);
    row.itemType = static_cast<int>(item.itemType);
    row.statTrak = item.statTrakCount >= 0;
    row.startCents = startCents;
    row.buyNowCents = buyNowCents;
    row.createdAt = caller.now;
    row.endsAt = caller.now + minutes * 60;

    DatabaseManager& db = repo().database();
    if (!db.begin_transaction()) {
        return fail(503, "Listing failed: " + db.last_error());
    }
    if (!repo().ensure_escrow_player(caller.now) || !repo().insert_auction(row) ||
        !repo().move_item(row.itemId, caller.steamId, kAuctionEscrowSteamId, "auction_escrow", 0, caller.now)) {
        const std::string error = db.last_error();
        db.rollback();
        return fail(503, "Listing failed: " + (error.empty() ? std::string("the item could not be moved") : error));
    }
    if (!db.commit()) {
        return fail(503, "Listing failed: " + db.last_error());
    }
    log("auction " + id_text(row.auctionId) + " listed by " + id_text(caller.steamId) + ": " + row.itemName + " from " +
        std::to_string(startCents) + "c for " + std::to_string(minutes) + " min" +
        (buyNowCents > 0 ? ", Buy Now " + std::to_string(buyNowCents) + "c" : std::string()));
    json::Value payload = json::Value::object();
    payload.set("auctionId", id_text(row.auctionId));
    payload.set("scope", "listed");
    broadcast_locked("auction.update", payload);
    pendingInventoryPokes_.push_back(caller.steamId);

    json::Value result = json::Value::object();
    result.set("auction", auction_json(row, caller.config, caller.steamId));
    result.set("dbItemId", dbItemId);
    result.set("message", row.itemName + " is up for auction.");
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// bid: {auctionId, amountCents}
// ---------------------------------------------------------------------------

// Request: bid.
TeamHttpReply AuctionService::act_bid(const Caller& caller)
{
    if (!caller.config.b("auction_enabled")) {
        return fail(403, "The auction house is closed right now.");
    }
    const unsigned long long auctionId = id_of(caller.params["auctionId"]);
    const long long amount = caller.params["amountCents"].as_integer(0);
    if (auctionId == 0 || amount <= 0) {
        return fail(400, "A bid needs an auction and an amount.");
    }
    // The inventory limit (6 Dec 2026): no bidding on an item that has
    // nowhere to go.
    {
        const std::string full = full_inventory_refusal(caller.steamId);
        if (!full.empty()) {
            return fail(409, full);
        }
    }
    DatabaseManager& db = repo().database();
    if (!db.begin_transaction()) {
        return fail(503, "Bid failed: " + db.last_error());
    }
    const auto abort = [&](int status, const std::string& message) {
        db.rollback();
        return fail(status, message);
    };
    AuctionRow row;
    bool found = false;
    if (!repo().get_auction(auctionId, row, found, true) || !found) {
        return abort(404, "That auction does not exist.");
    }
    if (row.status != "open" || row.endsAt <= caller.now) {
        return abort(409, "That auction has ended.");
    }
    if (row.sellerSteamId == caller.steamId) {
        return abort(403, "You cannot bid on your own listing.");
    }
    // Buy Now (4 Nov 2026): a bid that reaches the Buy Now price would be
    // paying the Buy Now price and still waiting for the clock, so it is
    // pointed at the button instead. Checked before the minimum, so a
    // listing whose next minimum is already past Buy Now says the same.
    if (row.buyNowCents > 0 && row.currentCents < row.buyNowCents && amount >= row.buyNowCents) {
        return abort(409, "That is the Buy Now price or more. Press Buy Now to get it straight away.");
    }
    const long long minNext = min_next_bid(caller.config, row);
    if (amount < minNext) {
        return abort(409, "The bid must be at least " + std::to_string(minNext) + " cents.");
    }
    AuctionBidRow previous;
    bool hadPrevious = false;
    if (!repo().high_bid(auctionId, previous, hadPrevious)) {
        return abort(503, "Bid failed: " + repo().last_error());
    }
    const bool raisingOwn = hadPrevious && previous.bidderSteamId == caller.steamId;
    const long long refunded = row.currentCents;  // what the outbid bidder had held
    // Only the difference leaves the wallet when a high bidder raises their
    // own bid: the earlier amount is already held.
    const long long toDebit = raisingOwn ? amount - row.currentCents : amount;

    AuctionBidRow bid;
    bid.auctionId = auctionId;
    bid.bidderSteamId = caller.steamId;
    bid.amountCents = amount;
    bid.placedAt = caller.now;
    bid.status = "high";
    if (!repo().insert_bid(bid)) {
        return abort(503, "Bid failed: " + repo().last_error());
    }
    long long balanceAfter = 0;
    std::string walletError;
    if (!repo().wallet_debit(caller.steamId, toDebit, "auction_bid", "auction:" + id_text(auctionId) + ":bid:" +
                                      id_text(bid.bidId),
                                  caller.steamId, "Bid on " + row.itemName, caller.now, balanceAfter, walletError)) {
        return abort(409, walletError.empty() ? "The bid could not be charged." : walletError);
    }
    if (hadPrevious) {
        previous.status = raisingOwn ? "raised" : "outbid";
        if (!repo().update_bid(previous)) {
            return abort(503, "Bid failed: " + repo().last_error());
        }
        if (!raisingOwn) {
            bool already = false;
            std::string refundError;
            if (!repo().wallet_credit(previous.bidderSteamId, row.currentCents, "auction_refund",
                                           "auction:" + id_text(auctionId) + ":refund:" + id_text(previous.bidId), 0,
                                           "Outbid on " + row.itemName, caller.now, already, refundError)) {
                return abort(503, "Bid failed: " + refundError);
            }
        }
    }
    row.currentCents = amount;
    row.highBidderSteamId = caller.steamId;
    row.bidCount += 1;
    // Anti-snipe: a bid inside the last window extends the auction.
    const long long window = caller.config.i("auction_snipe_window_s");
    const long long extend = caller.config.i("auction_snipe_extend_s");
    const long long maxExtensions = caller.config.i("auction_snipe_max_extensions");
    bool extended = false;
    if (window > 0 && row.endsAt - caller.now <= window && (maxExtensions <= 0 || row.extensions < maxExtensions)) {
        row.endsAt = caller.now + extend;
        row.extensions += 1;
        extended = true;
    }
    if (!repo().update_auction_bidding(row)) {
        return abort(503, "Bid failed: " + repo().last_error());
    }
    if (!db.commit()) {
        return fail(503, "Bid failed: " + db.last_error());
    }
    if (hadPrevious && !raisingOwn) {
        notify_locked(previous.bidderSteamId, "auction_outbid", "Outbid",
                      "Somebody outbid you on " + row.itemName + ". Your " + std::to_string(refunded) +
                          " cents are back in your wallet.",
                      auctionId, caller.now);
        pendingInventoryPokes_.push_back(previous.bidderSteamId);
    }
    pendingInventoryPokes_.push_back(caller.steamId);
    json::Value payload = json::Value::object();
    payload.set("auctionId", id_text(auctionId));
    payload.set("scope", "bid");
    broadcast_locked("auction.update", payload);

    json::Value result = json::Value::object();
    AuctionRow fresh;
    bool freshFound = false;
    repo().get_auction(auctionId, fresh, freshFound);
    result.set("auction", auction_json(freshFound ? fresh : row, caller.config, caller.steamId));
    result.set("walletCents", balanceAfter);
    result.set("extended", extended);
    result.set("message", "You are the high bidder at " + std::to_string(amount) + " cents.");
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// buynow: {auctionId, expectedCents} (4 Nov 2026)
//
// Ends the auction at once at its Buy Now price. The money moves exactly as
// a winning bid's does -- the buyer is charged (only the difference when they
// already lead), the high bidder is refunded -- and then the auction is
// settled on the spot by settle_one_locked, so the tax, the pool, the admin
// shares, the trade lock and the notices are the normal ones.
// `expectedCents` is the price the buyer was shown: refused if it differs.
// ---------------------------------------------------------------------------

// Request: buy now.
TeamHttpReply AuctionService::act_buy_now(const Caller& caller)
{
    if (!caller.config.b("auction_enabled")) {
        return fail(403, "The auction house is closed right now.");
    }
    const unsigned long long auctionId = id_of(caller.params["auctionId"]);
    const long long expected = caller.params["expectedCents"].as_integer(0);
    if (auctionId == 0) {
        return fail(400, "Buy Now needs an auction.");
    }
    // The inventory limit (6 Dec 2026), as for a bid.
    {
        const std::string full = full_inventory_refusal(caller.steamId);
        if (!full.empty()) {
            return fail(409, full);
        }
    }
    DatabaseManager& db = repo().database();
    if (!db.begin_transaction()) {
        return fail(503, "Buy Now failed: " + db.last_error());
    }
    const auto abort = [&](int status, const std::string& message) {
        db.rollback();
        return fail(status, message);
    };
    AuctionRow row;
    bool found = false;
    if (!repo().get_auction(auctionId, row, found, true) || !found) {
        return abort(404, "That auction does not exist.");
    }
    if (row.status != "open" || row.endsAt <= caller.now) {
        return abort(409, "That auction has ended.");
    }
    if (row.sellerSteamId == caller.steamId) {
        return abort(403, "You cannot buy your own listing.");
    }
    if (row.buyNowCents <= 0) {
        return abort(409, "That listing has no Buy Now price.");
    }
    if (row.currentCents >= row.buyNowCents) {
        return abort(409, "The bidding has already reached the Buy Now price.");
    }
    if (expected > 0 && expected != row.buyNowCents) {
        return abort(409, "The Buy Now price is not what you were shown. Have another look.");
    }
    const long long price = row.buyNowCents;
    AuctionBidRow previous;
    bool hadPrevious = false;
    if (!repo().high_bid(auctionId, previous, hadPrevious)) {
        return abort(503, "Buy Now failed: " + repo().last_error());
    }
    const bool raisingOwn = hadPrevious && previous.bidderSteamId == caller.steamId;
    const long long refunded = row.currentCents;
    const long long toDebit = raisingOwn ? price - row.currentCents : price;

    AuctionBidRow bid;
    bid.auctionId = auctionId;
    bid.bidderSteamId = caller.steamId;
    bid.amountCents = price;
    bid.placedAt = caller.now;
    bid.status = "high";
    if (!repo().insert_bid(bid)) {
        return abort(503, "Buy Now failed: " + repo().last_error());
    }
    long long balanceAfter = 0;
    std::string walletError;
    if (!repo().wallet_debit(caller.steamId, toDebit, "auction_bid",
                             "auction:" + id_text(auctionId) + ":bid:" + id_text(bid.bidId), caller.steamId,
                             "Buy Now on " + row.itemName, caller.now, balanceAfter, walletError)) {
        return abort(409, walletError.empty() ? "Buy Now could not be charged." : walletError);
    }
    if (hadPrevious) {
        previous.status = raisingOwn ? "raised" : "outbid";
        if (!repo().update_bid(previous)) {
            return abort(503, "Buy Now failed: " + repo().last_error());
        }
        if (!raisingOwn) {
            bool already = false;
            std::string refundError;
            if (!repo().wallet_credit(previous.bidderSteamId, row.currentCents, "auction_refund",
                                      "auction:" + id_text(auctionId) + ":refund:" + id_text(previous.bidId), 0,
                                      "Bought out on " + row.itemName, caller.now, already, refundError)) {
                return abort(503, "Buy Now failed: " + refundError);
            }
        }
    }
    row.currentCents = price;
    row.highBidderSteamId = caller.steamId;
    row.bidCount += 1;
    row.endsAt = caller.now;  // it ends now: the settlement below (or the next tick) takes it
    if (!repo().update_auction_bidding(row)) {
        return abort(503, "Buy Now failed: " + repo().last_error());
    }
    if (!db.commit()) {
        return fail(503, "Buy Now failed: " + db.last_error());
    }
    log("auction " + id_text(auctionId) + " bought now by " + id_text(caller.steamId) + " for " +
        std::to_string(price) + "c");
    if (hadPrevious && !raisingOwn) {
        notify_locked(previous.bidderSteamId, "auction_outbid", "Bought with Buy Now",
                      "Somebody used Buy Now on " + row.itemName + ". Your " + std::to_string(refunded) +
                          " cents are back in your wallet.",
                      auctionId, caller.now);
        pendingInventoryPokes_.push_back(previous.bidderSteamId);
    }
    pendingInventoryPokes_.push_back(caller.steamId);

    // Settle it now. If this fails it stays open-and-ended, and the tick
    // tries again within a second, like any other auction past its end.
    AuctionRow due;
    bool dueFound = false;
    if (repo().get_auction(auctionId, due, dueFound) && dueFound) {
        settle_one_locked(due, caller.config, caller.now);
    }

    json::Value result = json::Value::object();
    AuctionRow fresh;
    bool freshFound = false;
    repo().get_auction(auctionId, fresh, freshFound);
    const AuctionRow& shown = freshFound ? fresh : row;
    result.set("auction", auction_json(shown, caller.config, caller.steamId));
    long long wallet = balanceAfter;
    repo().get_wallet_balance(caller.steamId, wallet);
    result.set("walletCents", wallet);
    result.set("settled", shown.status == "settled");
    result.set("message", shown.status == "settled"
                              ? row.itemName + " is yours. It is in your inventory."
                              : row.itemName + " is yours. It will be in your inventory in a moment.");
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// cancel (seller, no bids yet)
// ---------------------------------------------------------------------------

// Returns the item to the seller and refunds the high bidder; open or failed
// rows only.
bool AuctionService::cancel_locked(const AuctionRow& row, unsigned long long actor, const std::string& reason,
                                   bool refundBidder, long long now, std::string& errorOut)
{
    errorOut.clear();
    DatabaseManager& db = repo().database();
    if (!db.begin_transaction()) {
        errorOut = db.last_error();
        return false;
    }
    AuctionRow live;
    bool found = false;
    if (!repo().get_auction(row.auctionId, live, found, true) || !found) {
        db.rollback();
        errorOut = "That auction does not exist.";
        return false;
    }
    if (live.status != "open" && live.status != "failed") {
        db.rollback();
        errorOut = "That auction is already " + live.status + ".";
        return false;
    }
    if (live.highBidderSteamId != 0) {
        if (!refundBidder) {
            db.rollback();
            errorOut = "There is a bid on it; only an admin can cancel it now.";
            return false;
        }
        AuctionBidRow high;
        bool hasHigh = false;
        repo().high_bid(live.auctionId, high, hasHigh);
        bool already = false;
        std::string refundError;
        if (!repo().wallet_credit(live.highBidderSteamId, live.currentCents, "auction_refund",
                                       "auction:" + id_text(live.auctionId) + ":refund:cancel", actor,
                                       "Auction cancelled: " + live.itemName, now, already, refundError)) {
            db.rollback();
            errorOut = refundError;
            return false;
        }
        if (hasHigh) {
            high.status = "refunded";
            repo().update_bid(high);
        }
    }
    if (!repo().move_item(live.itemId, kAuctionEscrowSteamId, live.sellerSteamId, "auction_return", 0, now)) {
        db.rollback();
        errorOut = "The item could not be returned: " + db.last_error();
        return false;
    }
    if (!repo().update_auction_status(live.auctionId, "cancelled", reason, std::string())) {
        db.rollback();
        errorOut = db.last_error();
        return false;
    }
    if (!db.commit()) {
        errorOut = db.last_error();
        return false;
    }
    pendingInventoryPokes_.push_back(live.sellerSteamId);
    if (live.highBidderSteamId != 0) {
        pendingInventoryPokes_.push_back(live.highBidderSteamId);
        notify_locked(live.highBidderSteamId, "auction_cancelled", "Auction cancelled",
                      live.itemName + " was withdrawn by an admin; your bid is back in your wallet.", live.auctionId, now);
    }
    if (actor != live.sellerSteamId) {
        notify_locked(live.sellerSteamId, "auction_cancelled", "Auction cancelled",
                      live.itemName + " was withdrawn by an admin and is back in your inventory" +
                          (reason.empty() ? "." : ": " + reason),
                      live.auctionId, now);
    }
    json::Value payload = json::Value::object();
    payload.set("auctionId", id_text(live.auctionId));
    payload.set("scope", "cancelled");
    broadcast_locked("auction.update", payload);
    return true;
}

// Request: take your own auction down, while nobody has bid.
TeamHttpReply AuctionService::act_cancel(const Caller& caller)
{
    const unsigned long long auctionId = id_of(caller.params["auctionId"]);
    AuctionRow row;
    bool found = false;
    if (auctionId == 0 || !repo().get_auction(auctionId, row, found) || !found) {
        return fail(404, "That auction does not exist.");
    }
    if (row.sellerSteamId != caller.steamId) {
        return fail(403, "That is not your listing.");
    }
    if (row.status != "open") {
        return fail(409, "That auction is already " + row.status + ".");
    }
    std::string error;
    if (!cancel_locked(row, caller.steamId, "withdrawn by the seller", false, caller.now, error)) {
        return fail(409, error);
    }
    json::Value result = json::Value::object();
    result.set("message", row.itemName + " is back in your inventory.");
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// mine: my listings, my bids, recent outcomes, wallet, what is held
// ---------------------------------------------------------------------------

// 22 Oct 2026: just the outbid ids, for the sidebar badge every launcher keeps.
// act_mine builds both lists of a player's auctions with their items for it;
// this is one query.
TeamHttpReply AuctionService::act_outbid(const Caller& caller)
{
    json::Value result = json::Value::object();
    std::vector<unsigned long long> outbid;
    repo().outbid_auction_ids(caller.steamId, outbid);
    json::Value outbidList = json::Value::array();
    for (unsigned long long id : outbid) {
        outbidList.push_back(id_text(id));
    }
    result.set("outbidAuctionIds", std::move(outbidList));
    result.set("now", caller.now);
    return ok(std::move(result));
}

// Request: your own auctions and bids.
TeamHttpReply AuctionService::act_mine(const Caller& caller)
{
    json::Value result = json::Value::object();

    AuctionListFilter listings;
    listings.sellerSteamId = caller.steamId;
    listings.includeSettledForParty = true;
    listings.sort = "recent";
    listings.pageSize = 100;
    std::vector<AuctionRow> rows;
    int total = 0;
    json::Value listingList = json::Value::array();
    if (repo().list_auctions(listings, rows, total)) {
        // Everything open, and the last week's outcomes. Only those are
        // float-ranked (22 Oct 2026, evening): the rank lookup was run for
        // all 100 rows read, older outcomes that are never shown included.
        std::vector<AuctionRow> shown;
        for (const AuctionRow& row : rows) {
            if (row.status == "open" || row.status == "settling" || row.status == "failed" ||
                std::max(row.settledAt, row.endsAt) >= caller.now - kOutcomeWindowSeconds) {
                shown.push_back(row);
            }
        }
        prime_float_ranks_locked(shown, caller.now);
        for (const AuctionRow& row : shown) {
            listingList.push_back(auction_json(row, caller.config, caller.steamId));
        }
    }
    result.set("listings", std::move(listingList));

    AuctionListFilter bids;
    bids.bidderSteamId = caller.steamId;
    bids.includeSettledForParty = true;
    bids.sort = "recent";
    bids.pageSize = 100;
    json::Value bidList = json::Value::array();
    long long held = 0;
    if (repo().list_auctions(bids, rows, total)) {
        std::vector<AuctionRow> shown;
        for (const AuctionRow& row : rows) {
            if (row.status == "open" || row.status == "settling") {
                if (row.highBidderSteamId == caller.steamId) {
                    held += row.currentCents;
                }
                shown.push_back(row);
            } else if (std::max(row.settledAt, row.endsAt) >= caller.now - kOutcomeWindowSeconds) {
                shown.push_back(row);
            }
        }
        prime_float_ranks_locked(shown, caller.now);
        for (const AuctionRow& row : shown) {
            bidList.push_back(auction_json(row, caller.config, caller.steamId));
        }
    }
    result.set("bids", std::move(bidList));
    result.set("heldCents", held);
    std::vector<unsigned long long> outbid;
    repo().outbid_auction_ids(caller.steamId, outbid);
    json::Value outbidList = json::Value::array();
    for (unsigned long long id : outbid) {
        outbidList.push_back(id_text(id));
    }
    result.set("outbidAuctionIds", std::move(outbidList));
    long long wallet = 0;
    repo().get_wallet_balance(caller.steamId, wallet);
    result.set("walletCents", wallet);
    int open = 0;
    repo().count_open_for_seller(caller.steamId, open);
    result.set("openCount", open);
    result.set("maxOpen", caller.config.i("auction_max_open_per_player"));
    result.set("now", caller.now);
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// Settlement
// ---------------------------------------------------------------------------

void AuctionService::settle_due_locked(long long now)
{
    lastSettleAt_ = now;
    std::vector<AuctionRow> due;
    if (!repo().list_due(now, kSettleBatch, due) || due.empty()) {
        return;
    }
    Config config;
    load_config_locked(config);
    for (const AuctionRow& row : due) {
        settle_one_locked(row, config, now);
    }
}

// Ends one auction: gives the item, pays the seller, gives the others their
// money back.
bool AuctionService::settle_one_locked(const AuctionRow& due, const Config& config, long long now)
{
    bool claimed = false;
    if (!repo().claim_status(due.auctionId, "open", "settling", claimed) || !claimed) {
        return false;
    }
    AuctionRow row;
    bool found = false;
    if (!repo().get_auction(due.auctionId, row, found) || !found) {
        return false;
    }
    DatabaseManager& db = repo().database();
    const auto giveUp = [&](const std::string& error) {
        db.rollback();
        repo().bump_settle_attempts(row.auctionId, error);
        bool back = false;
        // Back to open for another try, or parked as failed for an admin
        // after enough of them -- the item stays in escrow either way.
        if (row.settleAttempts + 1 >= kMaxSettleAttempts) {
            repo().claim_status(row.auctionId, "settling", "failed", back);
            log("auction " + id_text(row.auctionId) + " FAILED to settle after " + std::to_string(kMaxSettleAttempts) +
                " attempts: " + error);
        } else {
            repo().claim_status(row.auctionId, "settling", "open", back);
            log("auction " + id_text(row.auctionId) + " settle attempt failed: " + error);
        }
        return false;
    };
    if (!db.begin_transaction()) {
        return giveUp(db.last_error());
    }

    if (row.highBidderSteamId == 0 || row.currentCents <= 0) {
        // Nobody bid: the item goes home.
        if (!repo().move_item(row.itemId, kAuctionEscrowSteamId, row.sellerSteamId, "auction_return", 0, now)) {
            return giveUp("the item could not be returned: " + db.last_error());
        }
        row.status = "returned";
        row.settledAt = now;
        if (!repo().update_auction_settled(row) || !db.commit()) {
            return giveUp(db.last_error());
        }
        notify_locked(row.sellerSteamId, "auction_returned", "Auction ended without bids",
                      row.itemName + " got no bids and is back in your inventory.", row.auctionId, now);
        pendingInventoryPokes_.push_back(row.sellerSteamId);
        json::Value payload = json::Value::object();
        payload.set("auctionId", id_text(row.auctionId));
        payload.set("scope", "returned");
        broadcast_locked("auction.update", payload);
        log("auction " + id_text(row.auctionId) + " returned to " + id_text(row.sellerSteamId) + " (no bids)");
        return true;
    }

    // The split, floored to whole cents at every step. Nothing is created:
    // seller + admins + pool == sale.
    const long long sale = row.currentCents;
    const long long houseTaxPercent = std::max(0LL, std::min(100LL, config.i("auction_tax_percent")));
    const long long housePoolPercent = std::max(0LL, std::min(houseTaxPercent, config.i("auction_pool_percent")));
    // 25 Oct 2026: a Supporter or Supporter+ seller pays less tax. The Major
    // pool and the admins keep the same SHARE of whatever tax is paid (with
    // the defaults a third and two thirds), so both lose a little rather than
    // one of them losing all of it.
    const MemberSaleTerms sellerTerms = member_terms(row.sellerSteamId, static_cast<int>(houseTaxPercent));
    const long long taxPercent = std::min<long long>(houseTaxPercent, sellerTerms.auctionTaxPercent);
    const long long tax = sale * taxPercent / 100;
    long long pool = houseTaxPercent > 0 ? sale * housePoolPercent * taxPercent / (100 * houseTaxPercent) : 0;
    pool = std::min(pool, tax);
    const long long adminTotal = tax - pool;
    std::vector<unsigned long long> admins;
    repo().admin_steam_ids(admins);
    const long long perAdmin = admins.empty() ? 0 : adminTotal / static_cast<long long>(admins.size());
    const long long adminPaid = perAdmin * static_cast<long long>(admins.size());
    pool += adminTotal - adminPaid;  // the per-admin remainder, and all of it with no admins
    const long long sellerNet = sale - tax;

    const long long lockDays = config.i("auction_won_trade_lock_days");
    const long long lockUntil = lockDays > 0 ? now + lockDays * 86400 : 0;
    if (!repo().move_item(row.itemId, kAuctionEscrowSteamId, row.highBidderSteamId, "auction", lockUntil, now)) {
        return giveUp("the item could not be handed over: " + db.last_error());
    }
    bool already = false;
    std::string walletError;
    if (!repo().wallet_credit(row.sellerSteamId, sellerNet, "auction_sale",
                                   "auction:" + id_text(row.auctionId) + ":seller", 0, "Sold " + row.itemName, now,
                                   already, walletError)) {
        return giveUp("the seller could not be paid: " + walletError);
    }
    for (unsigned long long admin : admins) {
        if (!repo().wallet_credit(admin, perAdmin, "auction_admin",
                                       "auction:" + id_text(row.auctionId) + ":admin:" + id_text(admin), 0,
                                       "Admin share of " + row.itemName, now, already, walletError)) {
            return giveUp("an admin share could not be paid: " + walletError);
        }
    }
    if (pool > 0 && !repo().prize_pool_add(pool, "auction", "auction:" + id_text(row.auctionId), 0,
                                                 row.itemName, now, already)) {
        return giveUp("the prize pool could not be credited: " + db.last_error());
    }
    AuctionBidRow high;
    bool hasHigh = false;
    if (repo().high_bid(row.auctionId, high, hasHigh) && hasHigh) {
        high.status = "won";
        repo().update_bid(high);
    }
    row.status = "settled";
    row.settledAt = now;
    row.saleCents = sale;
    row.taxCents = tax;
    row.poolCents = pool;
    row.adminCents = adminPaid;
    row.sellerNetCents = sellerNet;
    if (!repo().update_auction_settled(row) || !db.commit()) {
        return giveUp(db.last_error());
    }
    notify_locked(row.sellerSteamId, "auction_sold", "Sold at auction",
                  row.itemName + " sold for " + std::to_string(sale) + " cents; " + std::to_string(sellerNet) +
                      " cents are in your wallet after " + std::to_string(taxPercent) + "% tax" +
                      (sellerTerms.tier == 2   ? std::string(" (your Supporter+ rate).")
                       : sellerTerms.tier == 1 ? std::string(" (your Supporter rate).")
                                               : std::string(".")),
                  row.auctionId, now);
    notify_locked(row.highBidderSteamId, "auction_won", "You won an auction",
                  row.itemName + " is yours for " + std::to_string(sale) + " cents. It is in your inventory.",
                  row.auctionId, now);
    pendingInventoryPokes_.push_back(row.sellerSteamId);
    pendingInventoryPokes_.push_back(row.highBidderSteamId);
    for (unsigned long long admin : admins) {
        pendingInventoryPokes_.push_back(admin);
    }
    json::Value payload = json::Value::object();
    payload.set("auctionId", id_text(row.auctionId));
    payload.set("scope", "settled");
    broadcast_locked("auction.update", payload);
    log("auction " + id_text(row.auctionId) + " settled: " + row.itemName + " to " + id_text(row.highBidderSteamId) +
        " for " + std::to_string(sale) + "c (seller " + std::to_string(sellerNet) + ", pool " + std::to_string(pool) +
        ", admins " + std::to_string(adminPaid) + " across " + std::to_string(admins.size()) + ")");
    return true;
}

// ---------------------------------------------------------------------------
// Admin
// ---------------------------------------------------------------------------

// Staff request: the settings.
TeamHttpReply AuctionService::act_admin_config(const Caller& caller)
{
    json::Value keys = json::Value::array();
    for (const auction_config::KeyDef& def : auction_config::kKeys) {
        json::Value entry = json::Value::object();
        entry.set("key", def.key);
        entry.set("kind", def.kind == auction_config::Kind::Bool ? "bool" : def.kind == auction_config::Kind::Int ? "int" : "text");
        entry.set("value", caller.config.s(def.key));
        entry.set("defaultValue", def.defaultValue);
        entry.set("min", def.minValue);
        entry.set("max", def.maxValue);
        entry.set("group", def.group);
        entry.set("description", def.description);
        keys.push_back(std::move(entry));
    }
    json::Value result = json::Value::object();
    result.set("keys", std::move(keys));
    result.set("poolCents", pool_json_locked());
    int open = 0;
    AuctionListFilter filter;
    std::vector<AuctionRow> rows;
    filter.pageSize = 1;
    repo().list_auctions(filter, rows, open);
    result.set("openCount", open);
    return ok(std::move(result));
}

// Staff request: change a setting.
TeamHttpReply AuctionService::act_admin_config_set(const Caller& caller)
{
    const std::string key = caller.params["key"].as_string();
    const auction_config::KeyDef* def = auction_config::find(key);
    if (def == nullptr) {
        return fail(400, "Unknown setting.");
    }
    std::string stored;
    std::string error;
    if (!team_config::normalise(*def, caller.params["value"].as_string(), stored, error)) {
        return fail(400, error);
    }
    if (!repo().set_auction_config(key, stored, caller.steamId)) {
        return fail(503, "The setting could not be saved: " + repo().last_error());
    }
    {
        std::lock_guard<std::mutex> cache(cacheMutex_);
        cachedConfigAt_ = 0;  // the next request reads the new value
        ++configGeneration_;
    }
    repo().audit_admin_action(caller.steamId, "auction_config_set", 0, key + "=" + stored);
    json::Value payload = json::Value::object();
    payload.set("scope", "config");
    broadcast_locked("auction.update", payload);
    json::Value result = json::Value::object();
    result.set("key", key);
    result.set("value", stored);
    result.set("message", key + " saved.");
    return ok(std::move(result));
}

// Staff request: the list of auctions.
TeamHttpReply AuctionService::act_admin_list(const Caller& caller)
{
    AuctionListFilter filter;
    filter.status = caller.params["status"].as_string();
    if (filter.status.empty()) {
        filter.status = "open";
    }
    filter.query = trimmed(caller.params["q"].as_string());
    filter.sellerSteamId = id_of(caller.params["sellerSteamId"]);
    filter.sort = caller.params["sort"].as_string_or("recent");
    filter.page = static_cast<int>(caller.params["page"].as_integer(0));
    filter.pageSize = static_cast<int>(caller.params["pageSize"].as_integer(50));
    if (filter.status == "all") {
        filter.status.clear();
        filter.includeSettledForParty = true;
    }
    std::vector<AuctionRow> rows;
    int total = 0;
    if (!repo().list_auctions(filter, rows, total)) {
        return fail(503, "Auction read failed: " + repo().last_error());
    }
    prime_float_ranks_locked(rows, caller.now);
    json::Value list = json::Value::array();
    for (const AuctionRow& row : rows) {
        list.push_back(auction_json(row, caller.config, caller.steamId));
    }
    json::Value result = json::Value::object();
    result.set("auctions", std::move(list));
    result.set("total", total);
    result.set("poolCents", pool_json_locked());
    result.set("now", caller.now);
    return ok(std::move(result));
}

// Staff request: stop an auction.
TeamHttpReply AuctionService::act_admin_cancel(const Caller& caller)
{
    const unsigned long long auctionId = id_of(caller.params["auctionId"]);
    const std::string reason = trimmed(caller.params["reason"].as_string());
    if (reason.size() < 3) {
        return fail(400, "Give a reason.");
    }
    AuctionRow row;
    bool found = false;
    if (auctionId == 0 || !repo().get_auction(auctionId, row, found) || !found) {
        return fail(404, "That auction does not exist.");
    }
    std::string error;
    if (!cancel_locked(row, caller.steamId, reason, true, caller.now, error)) {
        return fail(409, error);
    }
    repo().audit_admin_action(caller.steamId, "auction_cancel", row.sellerSteamId,
                                   "auction=" + id_text(auctionId) + " item=" + row.itemName + " reason=" + reason);
    json::Value result = json::Value::object();
    result.set("message", row.itemName + " returned to its seller" +
                              (row.highBidderSteamId != 0 ? " and the high bid refunded." : "."));
    return ok(std::move(result));
}

// Staff request: put money in or take it out of the prize pool.
TeamHttpReply AuctionService::act_admin_pool_adjust(const Caller& caller)
{
    const long long delta = caller.params["deltaCents"].as_integer(0);
    const std::string note = trimmed(caller.params["note"].as_string());
    if (delta == 0 || delta < -100000000LL || delta > 100000000LL) {
        return fail(400, "A pool adjustment is a non-zero number of cents up to 100,000,000 either way.");
    }
    if (note.size() < 3) {
        return fail(400, "Give a reason.");
    }
    long long balance = 0;
    repo().prize_pool_balance(balance);
    if (balance + delta < 0) {
        return fail(409, "The pool only holds " + std::to_string(balance) + " cents.");
    }
    bool already = false;
    // A fresh key per press: two identical adjustments are two adjustments.
    const std::string ref = "admin:" + id_text(caller.steamId) + ":" + std::to_string(caller.now) + ":" +
                            std::to_string(std::rand() % 100000);
    if (!repo().prize_pool_add(delta, "admin", ref, caller.steamId, note, caller.now, already)) {
        return fail(503, "The pool could not be adjusted: " + repo().last_error());
    }
    repo().audit_admin_action(caller.steamId, "prize_pool_adjust", 0,
                                   "delta=" + std::to_string(delta) + " note=" + note);
    // A member of staff is looking at the figure, so count all of it again.
    poolDisplay_.forget();
    json::Value payload = json::Value::object();
    payload.set("scope", "pool");
    broadcast_locked("auction.update", payload);
    broadcast_locked("team.update", payload);
    json::Value result = json::Value::object();
    result.set("poolCents", pool_json_locked());
    result.set("message", std::string(delta > 0 ? "Added " : "Removed ") + std::to_string(std::llabs(delta)) +
                              " cents" + (delta > 0 ? " to" : " from") + " the prize pool.");
    return ok(std::move(result));
}

}  // namespace cs
