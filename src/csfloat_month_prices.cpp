// Monthly market prices: every skin about once a month with all its wears,
// spread evenly. The only place that asks CSFloat. What other files may use
// from here is listed in csfloat_month_prices.hpp.

#include "csgo_project/csfloat_month_prices.hpp"

#include "csgo_project/client_state.hpp"
#include "csgo_project/http_client.hpp"
#include "csgo_project/inventory_pricing.hpp"
#include "csgo_project/json.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <sstream>
#include <system_error>

namespace cs {

namespace {
constexpr long long kSaveEverySeconds = 300;
constexpr long long kLongestWaitSeconds = 600;
constexpr int kNotAnAnswer = 599;  // treated as CSFloat being broken
constexpr int kNoPriceInIt = 598;  // an answer, but not one that says "none"
constexpr int kFailuresForOne = 5;  // CSFloat keeps failing on this one item: on to the next
constexpr double kCheapestTournament = 1.1;  // souvenir_tournament_multiplier
constexpr double kDearestTournament = 14.0;

// "<market name>|p<paint>|s<seed>" to "<market name>|p<paint>", with the paint
// only where one name covers several finishes. Everywhere else the name says it
// all, and an item may or may not carry its paint. Empty for a key with a seed.
std::string month_key(const std::string& key)
{
    const std::size_t seedAt = key.rfind("|s");
    const std::size_t paintAt = seedAt == std::string::npos ? std::string::npos : key.rfind("|p", seedAt);
    if (paintAt == std::string::npos || paintAt == 0 || key.compare(seedAt, std::string::npos, "|s0") != 0) {
        return std::string();
    }
    const std::string name = key.substr(0, paintAt);
    const bool paintMatters = name.find("Doppler") != std::string::npos || name.find("Gloves") != std::string::npos ||
                              name.find("Hand Wraps") != std::string::npos;
    return paintMatters ? key.substr(0, seedAt) : name + "|p0";
}

std::string dollars(long long cents)
{
    char text[40];
    std::snprintf(text, sizeof text, "%lld.%02lld", cents / 100, cents % 100);
    return text;
}

std::string day(long long at)
{
    const std::time_t time = static_cast<std::time_t>(at);
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &time);
#else
    gmtime_r(&time, &utc);
#endif
    char text[20];
    std::strftime(text, sizeof text, "%Y-%m-%d", &utc);
    return text;
}

// The price in one answer: only of listings or sales that are this very item. A
// listing of another wear, another phase or without StatTrak is left out. 0: none,
// which only an empty list, or one with others' or no real prices, may say.
// kNotAnAnswer: a page or an error note, even when sent as a good answer.
// kNoPriceInIt: "null" for the list, or rows without a price.
int read_price(const std::string& body, const std::string& name, int paint, bool sales, long long& cents)
{
    std::string error;
    const json::Value answer = json::parse(body, error);
    const json::Value& rows = answer.is_object() ? answer["data"] : answer;
    const bool note = answer.is_object() && (!answer.has("data") || ((answer.has("error") || answer.has("message") || answer.has("code")) && rows.items().empty()));
    if (!error.empty() || note || (!rows.is_array() && !rows.is_null())) {
        return kNotAnAnswer;
    }
    if (rows.is_null() || (!rows.items().empty() && std::none_of(rows.items().begin(), rows.items().end(), [](const json::Value& row) { return row["price"].is_number(); }))) {
        return kNoPriceInIt;
    }
    std::string own = "[";
    for (const json::Value& row : rows.items()) {
        const json::Value& item = row["item"];
        const long long price = row["price"].as_integer(0);
        if (price <= 0 || (item["market_hash_name"].is_string() && item["market_hash_name"].as_string() != name) ||
            (paint > 0 && item["paint_index"].is_number() && item["paint_index"].as_integer(0) != paint)) {
            continue;
        }
        own += (own.size() > 1 ? ",{\"price\":" : "{\"price\":") + std::to_string(price) + "}";
    }
    own += "]";
    cents = thin_market_rule() ? thin_market_cents(own, sales) : parse_first_listing_price_cents(own);
    return 200;
}

bool write_whole(const std::filesystem::path& file, const std::string& text)
{
    std::filesystem::path part = file;
    part += ".part";
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        out << text;
        if (!out.flush()) {
            return false;
        }
    }
    std::error_code error;
    std::filesystem::rename(part, file, error);
    return !error;
}
}  // namespace

// Reads every item and its list price from the tables, once; they are not used
// after that.
CsfloatMonthPrices::CsfloatMonthPrices(const InventoryPricing& tables, std::string apiKey)
    : apiKey_(std::move(apiKey))
{
    static constexpr float kWears[] = {0.03F, 0.10F, 0.20F, 0.40F, 0.60F};
    for (const bool shop : {true, false}) {
        for (const auto& row : all_catalog_entries()) {
            if ((row.collection == std::string_view("Cases")) != shop) {
                continue;
            }
            InventoryItem item;
            item.itemName = std::string(row.name);
            item.paintKit = row.paintKitId;
            item.rarity = row.rarity;
            item.itemType = inventory_item_type_from_name(item.itemName);
            item.statTrakCount = -1;
            if (InventoryItem stock; cs2_item_priced_as(item, stock)) {
                continue;  // priced as the stock item, which has a row of its own
            }
            const int family = static_cast<int>(families_.size());
            families_.push_back({});
            families_.back().order = family;

            const auto key_of = [&tables](const InventoryItem& one) {
                return tables.market_hash_name(one) + "|p" + std::to_string(tables.paint_index(one)) + "|s0";
            };
            item.floatValue = kWears[0];
            const bool hasWear = key_of(item).find(" (Factory New)|p") != std::string::npos;
            const bool knife = item.rarity == RarityTier::Extraordinary;
            const bool doppler = item.itemName.find("Doppler") != std::string::npos;
            const bool kinds = hasWear && stattrak_eligible(item.itemName) &&
                               item.itemName.find("StatTrak") == std::string::npos;
            for (int wear = 0; wear < (hasWear ? 5 : 1); ++wear) {
                item.floatValue = kWears[wear];
                item.statTrakCount = -1;
                item.souvenir = false;
                const long long normal = tables.sheet_cents(item);
                // A Doppler's list price is for the phase, not the wear; its knives end at Minimal Wear.
                add(family, 0, key_of(item), {normal, normal}, normal > 0 && !(doppler && knife && wear > 1));
                if (!kinds) {
                    continue;
                }
                item.statTrakCount = 0;
                const long long statTrak = tables.sheet_cents(item);
                const std::string own = tables.stattrak_sheet_key(item);
                add(family, 1, key_of(item), {statTrak, statTrak}, !own.empty() && tables.sheet_cents_for_key(own) > 0);
                if (!knife) {
                    item.statTrakCount = -1;
                    item.souvenir = true;
                    add(family, 2, key_of(item),
                        {std::llround(static_cast<double>(normal) * kCheapestTournament),
                         std::llround(static_cast<double>(normal) * kDearestTournament)},
                        false);
                }
            }
        }
    }
    for (std::size_t i = 0; i < families_.size(); ++i) {
        place(static_cast<int>(i));
    }
}

CsfloatMonthPrices::~CsfloatMonthPrices()
{
    stop();
}

// Adds an item to the list of prices to fetch.
void CsfloatMonthPrices::add(int family, int kind, const std::string& key, CrazyPriceCheck::ListPrice list, bool active)
{
    const std::string known = month_key(key);
    if (known.empty()) {
        return;
    }
    if (const auto twin = byKey_.find(known); twin != byKey_.end()) {
        // The catalog has some names twice, such as "Karambit | Doppler" beside its
        // phases. The one our list has a price for counts.
        Entry& entry = entries_[static_cast<std::size_t>(twin->second)];
        if (entry.list.low <= 0 && list.low > 0) {
            entry.list = list;
            active_ += active && !entry.active ? 1 : 0;
            entry.active = entry.active || active;
        }
        return;
    }
    byKey_.emplace(known, static_cast<int>(entries_.size()));
    Entry entry;
    const std::size_t paintAt = known.rfind("|p");
    entry.name = known.substr(0, paintAt);
    entry.paint = std::atoi(known.c_str() + paintAt + 2);
    entry.family = family;
    entry.kind = kind;
    entry.list = list;
    entry.active = active;
    active_ += active ? 1 : 0;
    families_[static_cast<std::size_t>(family)].entries.push_back(static_cast<int>(entries_.size()));
    entries_.push_back(std::move(entry));
}

int CsfloatMonthPrices::entry_of(const std::string& key) const
{
    const auto found = byKey_.find(month_key(key));
    return found != byKey_.end() ? found->second : -1;
}

// The family's place in the line: by its oldest reading.
void CsfloatMonthPrices::place(int index)
{
    Family& family = families_[static_cast<std::size_t>(index)];
    long long oldest = -1;
    for (const int one : family.entries) {
        const Entry& entry = entries_[static_cast<std::size_t>(one)];
        if (entry.active && (oldest < 0 || entry.readAt < oldest)) {
            oldest = entry.readAt;
        }
    }
    if (oldest == family.oldest) {
        return;
    }
    if (family.oldest >= 0) {
        byAge_.erase({{family.oldest, family.order}, index});
    }
    family.oldest = oldest;
    if (oldest >= 0) {
        byAge_.insert({{oldest, family.order}, index});
    }
}

// Somebody has one: this item and the same kind in every wear our list knows the
// skin in, or in every wear when the list does not know the skin at all.
void CsfloatMonthPrices::activate(int index)
{
    const int family = entries_[static_cast<std::size_t>(index)].family;
    const int kind = entries_[static_cast<std::size_t>(index)].kind;
    const std::vector<int>& all = families_[static_cast<std::size_t>(family)].entries;
    const auto wear_of = [this](int one) {
        const std::string& name = entries_[static_cast<std::size_t>(one)].name;
        return name.substr(name.rfind(" ("));
    };
    std::set<std::string> wears;
    const bool alone = all.size() == 1;
    for (const int one : all) {
        const Entry& entry = entries_[static_cast<std::size_t>(one)];
        if (!alone && entry.kind == 0 && entry.active && entry.list.low > 0) {
            wears.insert(wear_of(one));
        }
    }
    for (const int one : all) {
        Entry& entry = entries_[static_cast<std::size_t>(one)];
        if (!entry.active && (one == index || (entry.kind == kind && (wears.empty() || wears.count(wear_of(one)) != 0)))) {
            entry.active = true;
            ++active_;
        }
    }
    place(family);
    changed_ = true;
}

CsfloatMonthPrices::Found CsfloatMonthPrices::find(const std::string& key) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    Found out;
    if (const int index = entry_of(key); index >= 0) {
        const Entry& entry = entries_[static_cast<std::size_t>(index)];
        out.known = true;
        out.market = entry.market;
        out.cents = entry.market ? entry.good : 0;
        out.read = entry.readAt > 0;
        out.waiting = !entry.market && entry.list.low <= 0 && entry.readAt == 0;
    }
    return out;
}

// Somebody has this item. True when that changed something: it joined its
// family, or it is asked sooner. `sooner` asks for it even though our list has a
// price, as long as it was never read.
bool CsfloatMonthPrices::want(const std::string& key, bool sooner)
{
    std::lock_guard<std::mutex> lock(mutex_);
    const int index = entry_of(key);
    if (index < 0) {
        return false;
    }
    Entry& entry = entries_[static_cast<std::size_t>(index)];
    bool changed = false;
    if (!entry.active) {
        activate(index);
        changed = true;
    }
    Family& family = families_[static_cast<std::size_t>(entry.family)];
    if (entry.readAt == 0 && (sooner || entry.list.low <= 0) && !family.sooner && sooner_.size() < kMostWaiting) {
        family.sooner = true;
        sooner_.push_back(entry.family);
        changed = true;
    }
    return changed;
}

long long CsfloatMonthPrices::house_cents(const std::string& key) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const int index = entry_of(key);
    if (index < 0) {
        return 0;
    }
    const Entry& entry = entries_[static_cast<std::size_t>(index)];
    return entry.market ? entry.good : std::max(entry.good, entry.list.low);
}

// True when round_ holds something to ask.
bool CsfloatMonthPrices::choose_round(long long now)
{
    const bool running = round_.at < round_.entries.size();
    // What somebody waits for goes before the monthly round, between two items of it.
    if (running && !(round_.planned && !round_.sales && round_.failures == 0 && !sooner_.empty())) {
        return true;
    }
    if (running) {
        nextRoundAt_ = std::min(nextRoundAt_, now);  // its family is still the oldest: picked up again after this
    }
    round_ = Round{};
    const auto take = [this, now](int family) {
        for (const int one : families_[static_cast<std::size_t>(family)].entries) {
            const Entry& entry = entries_[static_cast<std::size_t>(one)];
            if (entry.active && now - entry.readAt >= kFreshSeconds) {
                round_.entries.push_back(one);
            }
        }
        return !round_.entries.empty();
    };
    while (!sooner_.empty()) {
        const int family = sooner_.front();
        sooner_.pop_front();
        families_[static_cast<std::size_t>(family)].sooner = false;
        if (take(family)) {
            return true;
        }
    }
    nextRoundAt_ = nextRoundAt_ == 0 ? now : std::max(nextRoundAt_, now - kCatchUpSeconds);
    if (now < nextRoundAt_ || byAge_.empty() || !take(byAge_.begin()->second)) {
        return false;
    }
    round_.planned = true;
    // To the second over the whole month: what the division leaves goes to the next one.
    paceLeft_ += kMonthSeconds * static_cast<long long>(round_.entries.size());
    nextRoundAt_ += paceLeft_ / static_cast<long long>(active_);
    paceLeft_ %= static_cast<long long>(active_);
    changed_ = true;
    return true;
}

// Fetches the next price, slowly enough for the price website.
bool CsfloatMonthPrices::step(long long now)
{
    if (!MonthPriceSwitch::on()) {
        return false;
    }
    std::string url;
    std::string name;
    int paint = 0;
    bool sales = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (now < lastQuestionAt_) {  // the clock was put back
            lastQuestionAt_ = now;
            waitUntil_ = now;
            nextRoundAt_ = std::min(nextRoundAt_, now);
            lastHour_.clear();
        }
        while (!lastHour_.empty() && now - lastHour_.front().first >= 3600) {
            lastHour_.pop_front();
        }
        if (now < waitUntil_ || now - lastQuestionAt_ < kBetweenQuestionsSeconds ||
            lastHour_.size() >= kQuestionsPerHour || !choose_round(now)) {
            return false;
        }
        if (round_.planned &&
            std::count_if(lastHour_.begin(), lastHour_.end(), [](const auto& one) { return one.second; }) >=
                static_cast<std::ptrdiff_t>(kRoundQuestionsPerHour)) {
            return false;
        }
        const Entry& entry = entries_[static_cast<std::size_t>(round_.entries[round_.at])];
        sales = round_.sales;
        name = entry.name;
        paint = entry.paint;
        url = InventoryPricing::csfloat_urls(entry.name, entry.paint)[sales ? 1 : 0];
        lastQuestionAt_ = now;
        lastHour_.emplace_back(now, round_.planned);
    }
    // Not under the lock: prices are read meanwhile. Only step() touches round_.
    const HttpResponse response = http_get_url(url, 10000, "Authorization: " + apiKey_ + "\r\n");
    long long cents = 0;
    int status = response.success ? 200 : static_cast<int>(response.statusCode);
    if (response.success) {
        status = read_price(response.body, name, paint, sales, cents);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    take_answer(now, status, cents);
    return true;
}

void CsfloatMonthPrices::take_answer(long long now, int status, long long cents)
{
    // Asked too often, key refused, CSFloat broken or out of reach: that says
    // nothing about the item. Everything waits, then the same question again.
    if (status == kNoPriceInIt) {
        // Its other question may still tell; else nothing changes (settle).
        round_.unclear = true;
        status = 200;
        cents = 0;
    }
    const bool unknownItem = status >= 400 && status < 500 && status != 401 && status != 403 && status != 408 && status != 429;
    if (status != 200 && !unknownItem) {
        waitSeconds_ = waitSeconds_ == 0 ? 30 : std::min(kLongestWaitSeconds, waitSeconds_ * 2);
        waitUntil_ = now + waitSeconds_;
        if (status >= 500 && ++round_.failures >= kFailuresForOne) {
            Entry& unread = entries_[static_cast<std::size_t>(round_.entries[round_.at])];
            unread.readAt = now;  // its price stays as it was
            unread.unanswered = unread.unanswered || status == kNotAnAnswer;
            next_entry(now);
        }
        return;
    }
    waitSeconds_ = 0;
    const Entry& entry = entries_[static_cast<std::size_t>(round_.entries[round_.at])];
    const bool listed = entry.list.low > 0;
    const bool crazy = cents > 0 && CrazyPriceCheck::crazy(cents, entry.good, entry.list);
    if (!round_.sales) {
        if (cents > 0 && listed && !crazy) {
            settle(now, cents, false, false);
            return;
        }
        // No listing, a crazy one, or an item our list has no price for: what did it really sell for?
        round_.listing = cents;
        round_.sales = true;
        round_.failures = 0;
        return;
    }
    if (listed) {
        if (cents > 0 && !crazy) {
            settle(now, cents, false, false);
        } else {
            settle(now, round_.listing > 0 ? round_.listing : cents, true, false);
        }
        return;
    }
    // Our list has no price for it. What sellers ask proves nothing: without real
    // sales there is no price (or the last good one stays).
    if (cents <= 0) {
        settle(now, round_.listing, true, false);
        return;
    }
    // The lower of the two, unless only that one is crazy against last month's.
    const long long lower = round_.listing > 0 ? std::min(cents, round_.listing) : cents;
    const long long price = CrazyPriceCheck::crazy(lower, entry.good, entry.list) ? cents : lower;
    settle(now, price, CrazyPriceCheck::crazy(price, entry.good, entry.list), entry.good <= 0);
}

// One item's reading is done. cents 0: CSFloat has no price for it.
void CsfloatMonthPrices::settle(long long now, long long cents, bool crazy, bool unproven)
{
    Entry& entry = entries_[static_cast<std::size_t>(round_.entries[round_.at])];
    entry.readAt = now;
    entry.unanswered = cents <= 0 && round_.unclear;
    if (cents > 0 && !crazy) {
        entry.good = cents;
        entry.market = true;
        entry.unproven = unproven;
        entry.refused = 0;
        entry.refusedSince = 0;
        entry.readings = 0;
    } else if (!entry.unanswered) {
        // Our list counts. Without a list price the last good one stays: never back to nothing.
        entry.market = entry.market && entry.list.low <= 0;
        if (cents > 0) {
            entry.refused = cents;
            entry.refusedSince = entry.refusedSince > 0 ? entry.refusedSince : now;
            ++entry.readings;
        }
    }
    next_entry(now);
}

void CsfloatMonthPrices::next_entry(long long)
{
    place(entries_[static_cast<std::size_t>(round_.entries[round_.at])].family);
    ++round_.at;
    round_.sales = false;
    round_.listing = 0;
    round_.failures = 0;
    round_.unclear = false;
    changed_ = true;
}

// What staff should look at, the biggest difference first.
std::vector<CsfloatMonthPrices::Refused> CsfloatMonthPrices::refused() const
{
    std::vector<Refused> out;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const Entry& entry : entries_) {
            if (entry.refused > 0 || entry.unproven || entry.unanswered) {
                Refused row;
                row.name = entry.name + (entry.paint > 0 ? " (paint " + std::to_string(entry.paint) + ")" : "");
                row.listCents = entry.list.low;
                row.unanswered = entry.unanswered;
                row.lastGoodCents = entry.unproven && !entry.unanswered ? 0 : entry.good;
                row.csfloatCents = entry.unanswered ? 0 : entry.unproven && entry.refused <= 0 ? entry.good : entry.refused;
                row.since = entry.refusedSince > 0 ? entry.refusedSince : entry.readAt;
                row.readings = std::max(1, entry.readings);
                row.unproven = entry.unproven && entry.refused <= 0;
                out.push_back(std::move(row));
            }
        }
    }
    const auto apart = [](const Refused& row) { return row.unanswered ? 0LL : std::llabs(row.csfloatCents - std::max(row.listCents, row.lastGoodCents)); };
    std::stable_sort(out.begin(), out.end(), [&](const Refused& a, const Refused& b) { return apart(a) > apart(b); });
    return out;
}

std::size_t CsfloatMonthPrices::prices() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return active_;
}

std::size_t CsfloatMonthPrices::waiting() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return sooner_.size();
}

// "next" and the time of the next family, then one line for each item that was
// ever read or that somebody has: read at, last good price, whether it counts,
// refused price, since when, how many readings, 1 unproven + 2 not answered, paint, name.
void CsfloatMonthPrices::load(const std::filesystem::path& file, long long now)
{
    std::lock_guard<std::mutex> lock(mutex_);
    file_ = file;
    std::ifstream in(file, std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        std::vector<std::string> cells;
        std::stringstream split(line);
        for (std::string cell; std::getline(split, cell, '\t');) {
            cells.push_back(cell);
        }
        const auto number = [&cells](std::size_t at) { return std::max(0LL, std::strtoll(cells[at].c_str(), nullptr, 10)); };
        if (cells.size() == 2 && cells[0] == "next") {
            nextRoundAt_ = std::min(number(1), now + 24 * 3600);
        } else if (cells.size() == 10 && cells[0] == "p") {
            const auto found = byKey_.find(cells[9] + "|p" + cells[8]);
            if (found == byKey_.end()) {
                continue;  // no longer an item of ours
            }
            Entry& entry = entries_[static_cast<std::size_t>(found->second)];
            entry.readAt = std::min(number(1), now);
            entry.good = number(2);
            // Our list may have lost or gained the item since: never "no price" when a good one is known.
            entry.market = entry.good > 0 && (number(3) != 0 || entry.list.low <= 0);
            entry.refused = number(4);
            entry.refusedSince = number(5);
            entry.readings = static_cast<int>(number(6));
            entry.unproven = number(7) % 2 != 0;
            entry.unanswered = number(7) >= 2;
            if (!entry.active) {
                entry.active = true;
                ++active_;
            }
            place(entry.family);
        }
    }
}

// empty: nothing to save (no real players, or a broken analysis)
void CsfloatMonthPrices::save()
{
    std::lock_guard<std::mutex> writing(fileMutex_);
    std::ostringstream out;
    std::filesystem::path file;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        file = file_;
        if (file.empty() || !changed_) {
            return;
        }
        changed_ = false;
        out << "# CSFloat's prices, each skin once a month. Written by the host; do not edit.\nnext\t" << nextRoundAt_ << '\n';
        for (const Entry& entry : entries_) {
            if (entry.active && (entry.readAt > 0 || entry.list.low <= 0 || entry.kind != 0)) {
                out << "p\t" << entry.readAt << '\t' << entry.good << '\t' << (entry.market ? 1 : 0) << '\t' << entry.refused
                    << '\t' << entry.refusedSince << '\t' << entry.readings << '\t' << (entry.unproven ? 1 : 0) + (entry.unanswered ? 2 : 0) << '\t'
                    << entry.paint << '\t' << entry.name << '\n';
            }
        }
    }
    std::ostringstream staff;
    staff << "Item\tOur list\tLast good CSFloat price\tCSFloat now\tSince\tReadings\tWhat happened\n";
    for (const Refused& row : refused()) {
        staff << row.name << '\t' << (row.listCents > 0 ? dollars(row.listCents) : "none") << '\t'
              << (row.lastGoodCents > 0 ? dollars(row.lastGoodCents) : "none") << '\t' << (row.csfloatCents > 0 ? dollars(row.csfloatCents) : "no answer") << '\t'
              << day(row.since) << '\t' << row.readings << '\t'
              << (row.unanswered        ? "CSFloat's answer had no price in it, nothing was changed"
                  : row.unproven        ? "Taken, but there was nothing to compare it with"
                  : row.listCents > 0 ? "Refused, our list counts"
                  : row.lastGoodCents > 0 ? "Refused, the last good price counts"
                                          : "Nobody bought one lately, so it has no price")
              << '\n';
    }
    if (!write_whole(file, out.str())) {
        std::lock_guard<std::mutex> lock(mutex_);
        changed_ = true;  // tried again at the next save
    }
    write_whole(file.parent_path() / "Refused CSFloat prices.tsv", staff.str());
}

// Starts the thread that does that.
void CsfloatMonthPrices::start()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (worker_.joinable()) {
        return;
    }
    stopping_ = false;
    worker_ = std::thread([this]() {
        long long savedAt = static_cast<long long>(std::time(nullptr));
        std::unique_lock<std::mutex> waiting(mutex_);
        while (!stopping_) {
            wake_.wait_for(waiting, std::chrono::seconds(1));
            if (stopping_) {
                break;
            }
            waiting.unlock();
            const long long now = static_cast<long long>(std::time(nullptr));
            step(now);
            if (now - savedAt >= kSaveEverySeconds || now < savedAt) {
                savedAt = now;
                save();
            }
            waiting.lock();
        }
    });
}

void CsfloatMonthPrices::stop()
{
    std::thread worker;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
        worker = std::move(worker_);
    }
    wake_.notify_all();
    if (worker.joinable()) {
        worker.join();
    }
    save();
}

}  // namespace cs
