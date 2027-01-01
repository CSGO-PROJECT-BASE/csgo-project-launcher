// ---------------------------------------------------------------------------
// The shop on the host and in the launcher: the rotation, flash rounds, the season it belongs to.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

namespace cs {

namespace {

// Reads one line about a limited sale in the shop.
bool parse_flash_line(const std::string& line, FlashRoundRow& roundOut)
{
    const std::vector<std::string> parts = split_tabs(line);
    if (parts.size() < 12) {
        return false;
    }
    roundOut.flashId = std::strtoull(parts[1].c_str(), nullptr, 10);
    roundOut.seasonNumber = std::atoi(parts[2].c_str());
    roundOut.itemName = decode_field(parts[3]);
    roundOut.price = std::atoi(parts[4].c_str());
    roundOut.stockTotal = std::atoi(parts[5].c_str());
    roundOut.stockSold = std::atoi(parts[6].c_str());
    roundOut.startsAt = static_cast<std::time_t>(std::strtoll(parts[7].c_str(), nullptr, 10));
    roundOut.endsAt = static_cast<std::time_t>(std::strtoll(parts[8].c_str(), nullptr, 10));
    roundOut.createdBy = std::strtoull(parts[9].c_str(), nullptr, 10);
    roundOut.createdAt = static_cast<std::time_t>(std::strtoll(parts[10].c_str(), nullptr, 10));
    roundOut.cancelledAt = static_cast<std::time_t>(std::strtoll(parts[11].c_str(), nullptr, 10));
    // Absent from an older host, and 0 then means "the sheet price exactly" --
    // which pairs with `price` above, the fallback that says what the round was
    // actually scheduled at.
    roundOut.priceOffsetPercent = parts.size() > 12 ? std::atoi(parts[12].c_str()) : 0;
    return true;
}

}  // namespace

// Which season it is, and which is next -- STORED WINDOW FIRST.
bool InventoryManager::resolve_current_season_locked(std::time_t now, SeasonRow& seasonOut)
{
    if (!repository_) {
        return false;
    }
    // A stored window that contains this instant WINS. That is the entire
    // mechanism behind an editable season: nothing downstream knows the
    // calendar was overruled, because nothing downstream asks the calendar.
    SeasonRow stored;
    bool found = false;
    if (repository_->resolve_season_at(now, stored, found) && found) {
        seasonOut = stored;
        return true;
    }

    // Nothing stored covers it, which is the normal case on a backend nobody
    // has ever edited. Derive it and record it, exactly as before.
    const SeasonWindow window = season_for(now);
    SeasonRow derived;
    derived.seasonNumber = window.number;
    derived.startsAt = window.startsAt;
    derived.endsAt = window.endsAt;
    if (!repository_->ensure_season(derived, seasonOut)) {
        seasonOut = derived;
    }
    return true;
}

// Works out when the next season starts.
bool InventoryManager::resolve_next_season_locked(const SeasonRow& current, SeasonRow& seasonOut)
{
    if (!repository_) {
        return false;
    }
    SeasonRow stored;
    bool found = false;
    if (repository_->get_season(current.seasonNumber + 1, stored, found) && found) {
        seasonOut = stored;
        return true;
    }

    // Not stored yet. It starts where this one ends -- which is the definition
    // of the next season and stays true when the current one has been moved --
    // and it ends where the CALENDAR season containing that instant ends. With
    // no overrides anywhere that is exactly next_season_after's answer; with
    // one, it is the sane continuation rather than a window that overlaps the
    // season an operator just extended.
    SeasonRow derived;
    derived.seasonNumber = current.seasonNumber + 1;
    derived.startsAt = current.endsAt;
    derived.endsAt = season_for(current.endsAt).endsAt;
    if (!repository_->ensure_season(derived, seasonOut)) {
        seasonOut = derived;
    }
    return true;
}

// True while `seasonNumber`'s window (stored, else derived) has not closed, with
// a sentence for the operator in `reasonOut`.
bool InventoryManager::season_still_open_locked(int seasonNumber, std::string& reasonOut)
{
    reasonOut.clear();
    if (!repository_) {
        return false;
    }
    // STORED FIRST, for the reason the payout itself reads the stored window:
    // a season an admin extended has not ended when the calendar says it has.
    SeasonRow stored;
    bool found = false;
    std::time_t endsAt = 0;
    if (repository_->get_season(seasonNumber, stored, found) && found) {
        endsAt = stored.endsAt;
    } else {
        endsAt = season_window_for_number(seasonNumber).endsAt;
    }
    const std::time_t now = std::time(nullptr);
    if (endsAt <= now) {
        return false;
    }
    const long long hoursLeft = (static_cast<long long>(endsAt) - static_cast<long long>(now) + 3599) / 3600;
    reasonOut = season_name(seasonNumber) + " has not ended yet (" +
                (hoursLeft >= 48 ? std::to_string(hoursLeft / 24) + " days"
                                 : std::to_string(hoursLeft) + " hours") +
                " to go). Rewards are paid over a closed window; running them now would pay "
                "for matches that have not been played, and every grant it wrote would "
                "freeze the season's dates.";
    return true;
}

// Which season it is now.
bool InventoryManager::current_season(std::time_t now, SeasonRow& seasonOut,
                                     std::string& errorOut)
{
    errorOut.clear();

    // The calendar first, unconditionally, so `seasonOut` is a usable window
    // on every path out of here including the failures. See the header note:
    // a launcher that cannot reach its backend still counts down.
    const SeasonWindow window = season_for(now);
    seasonOut.seasonNumber = window.number;
    seasonOut.startsAt = window.startsAt;
    seasonOut.endsAt = window.endsAt;

    std::ostringstream windowLines;
    windowLines << "season=" << window.number << '\n'
                << "starts=" << static_cast<long long>(window.startsAt) << '\n'
                << "ends=" << static_cast<long long>(window.endsAt) << '\n';
    const auto parse = [&seasonOut](const std::vector<std::string>& lines) {
        const std::string storedSeason = line_value(lines, "season");
        if (!storedSeason.empty()) {
            seasonOut.seasonNumber = std::atoi(storedSeason.c_str());
            seasonOut.startsAt =
                static_cast<std::time_t>(std::strtoll(line_value(lines, "starts").c_str(), nullptr, 10));
            seasonOut.endsAt =
                static_cast<std::time_t>(std::strtoll(line_value(lines, "ends").c_str(), nullptr, 10));
        }
    };
    {
        std::vector<std::string> fastLines;
        const int fast = remote_read("shopstate", windowLines.str(), fastLines, errorOut);
        if (fast >= 0) {
            // Failed or not, the caller has a countdown (see below).
            if (fast == 1) {
                parse(fastLines);
            }
            return true;
        }
    }
    std::lock_guard<std::mutex> lock(backendMutex_);

    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return true;
    }

    if (status_.backendMode == BackendMode::HostDatabase) {
        // The stored window wins where there is one -- the whole mechanism
        // behind an editable season. No rollover check here: this is a READ,
        // and shop_state already owns the one place a season boundary is
        // observed. Doing it in two places would race two payouts.
        resolve_current_season_locked(now, seasonOut);
        return true;
    }

    // Remote mode reuses the host's own shopstate action rather than adding a
    // second season route that could answer differently. The rotation and
    // flash rows it also returns are simply not read here.
    std::vector<std::string> lines;
    if (!remote_call("shopstate", own_request_header() + windowLines.str(), lines, errorOut)) {
        // The derived window stands. Still true: the caller has a countdown.
        return true;
    }
    parse(lines);
    return true;
}

void InventoryManager::read_shop_prices(const std::vector<std::string>& lines)
{
    // 20 Dec 2026: "shopweek=<taken at>", then "SHOPPRICE\t<cents>\t<name>"
    // only when the week differs from the one this launcher sent, and
    // "FLASHPRICE\t<id>\t<cents>" for each live round. No shopweek line (an
    // older host, or one without the weekly table): the sheet is the price.
    const std::string week = line_value(lines, "shopweek");
    std::unordered_map<std::string, long long> prices;
    std::unordered_map<unsigned long long, long long> flashes;
    for (const std::string& line : lines) {
        if (line.rfind("SHOPPRICE\t", 0) == 0) {
            const std::size_t tab = line.find('\t', 10);
            if (tab != std::string::npos && tab + 1 < line.size()) {
                const long long cents = std::strtoll(line.substr(10, tab - 10).c_str(), nullptr, 10);
                if (cents > 0) {
                    prices[line.substr(tab + 1)] = cents;
                }
            }
        } else if (line.rfind("FLASHPRICE\t", 0) == 0) {
            const std::size_t tab = line.find('\t', 11);
            if (tab != std::string::npos) {
                const unsigned long long id = std::strtoull(line.substr(11, tab - 11).c_str(), nullptr, 10);
                const long long cents = std::strtoll(line.substr(tab + 1).c_str(), nullptr, 10);
                if (id != 0 && cents > 0) {
                    flashes[id] = cents;
                }
            }
        }
    }
    std::lock_guard<std::mutex> lock(shopWeekMutex_);
    shopWeekReadAt_ = static_cast<long long>(std::time(nullptr));
    if (week.empty()) {
        shopWeekTakenAt_ = 0;
        shopWeek_.clear();
        shopFlash_.clear();
        return;
    }
    const long long takenAt = std::strtoll(week.c_str(), nullptr, 10);
    if (takenAt != shopWeekTakenAt_) {
        shopWeek_ = std::move(prices);
        shopWeekTakenAt_ = takenAt;
    }
    shopFlash_ = std::move(flashes);
}

long long InventoryManager::shop_week_cents(const std::string& name) const
{
    if (HostShopPrices::instance().configured()) {
        return HostShopPrices::instance().week_cents(name);
    }
    std::lock_guard<std::mutex> lock(shopWeekMutex_);
    const auto found = shopWeek_.find(name);
    return found != shopWeek_.end() ? found->second : 0;
}

long long InventoryManager::studio_sticker_cents(const std::string& name, long long sheetCents) const
{
    const long long week = shop_week_cents(name);
    return week > 0 ? week : sticker_sale_cents(sheetCents);
}

void InventoryManager::refresh_shop_prices()
{
    if (HostShopPrices::instance().configured()) {
        return;  // the host reads its own table
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    {
        std::lock_guard<std::mutex> lock(shopWeekMutex_);
        if (now - shopWeekReadAt_ < 600) {
            return;
        }
        shopWeekReadAt_ = now;  // one try per ten minutes, answered or not
    }
    SeasonRow season;
    std::vector<FlashRoundRow> flash;
    std::string error;
    shop_state(static_cast<std::time_t>(now), season, flash, error);
}

long long InventoryManager::shop_flash_cents(const FlashRoundRow& round)
{
    if (HostShopPrices::instance().configured()) {
        return HostShopPrices::instance().flash_cents(round);
    }
    std::lock_guard<std::mutex> lock(shopWeekMutex_);
    const auto found = shopFlash_.find(round.flashId);
    return found != shopFlash_.end() ? found->second : 0;
}

bool InventoryManager::shop_state(std::time_t now, SeasonRow& seasonOut,
                                  std::vector<FlashRoundRow>& flashOut, std::string& errorOut)
{
    // 6 Nov 2026: the season window and the live flash rounds, and nothing
    // else. The shelf this used to carry -- a season's curated four-and-four,
    // then each player's own rerolled with refresh tokens (22 Oct 2026) -- is
    // gone: the shop sells every priced container at the sheet, so there is
    // no rotation to read and no tokens to count. ROT/tokens lines from an
    // older host are simply not looked at.
    errorOut.clear();
    flashOut.clear();

    // The window is arithmetic, so it is filled in even when the backend is
    // unreachable: the countdown keeps counting on a launcher that cannot
    // reach the shop, which is the honest thing for a clock to do.
    const SeasonWindow window = season_for(now);
    seasonOut.seasonNumber = window.number;
    seasonOut.startsAt = window.startsAt;
    seasonOut.endsAt = window.endsAt;

    std::ostringstream windowLines;
    windowLines << "season=" << window.number << '\n'
                << "starts=" << static_cast<long long>(window.startsAt) << '\n'
                << "ends=" << static_cast<long long>(window.endsAt) << '\n';
    {
        // 20 Dec 2026: the week of shop prices this launcher already has, so
        // the host sends the table only when it has changed.
        std::lock_guard<std::mutex> weekLock(shopWeekMutex_);
        windowLines << "week=" << shopWeekTakenAt_ << '\n';
    }
    const auto parse = [&](const std::vector<std::string>& lines) {
        read_shop_prices(lines);
        const std::string storedSeason = line_value(lines, "season");
        if (!storedSeason.empty()) {
            seasonOut.seasonNumber = std::atoi(storedSeason.c_str());
            seasonOut.startsAt = static_cast<std::time_t>(std::strtoll(line_value(lines, "starts").c_str(), nullptr, 10));
            seasonOut.endsAt = static_cast<std::time_t>(std::strtoll(line_value(lines, "ends").c_str(), nullptr, 10));
        }
        for (const auto& line : lines) {
            if (line.rfind("FLASH\t", 0) == 0) {
                FlashRoundRow round;
                if (parse_flash_line(line, round)) {
                    flashOut.push_back(std::move(round));
                }
            }
        }
    };
    {
        std::vector<std::string> fastLines;
        switch (remote_read("shopstate", windowLines.str(), fastLines, errorOut)) {
        case 1:
            parse(fastLines);
            return true;
        case 0:
            return false;
        default:
            break;
        }
    }
    std::lock_guard<std::mutex> lock(backendMutex_);

    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }

    if (status_.backendMode == BackendMode::HostDatabase) {
        // The season boundary is OBSERVED here, which is the only place it is
        // ever observed: asked for the shop, the host notices the number has
        // moved past the newest one it had stored and pays the season that
        // just ended. Before ensure_season, deliberately -- once the live
        // season's row exists there is nothing left to compare against.
        maybe_start_season_rollover_locked();
        // The stored window first, the calendar second -- see
        // resolve_current_season_locked. The value computed above stays as the
        // answer for an unreachable backend and is replaced here.
        resolve_current_season_locked(now, seasonOut);
        if (!repository_->list_flash_rounds(/*liveOnly=*/true, now, flashOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        return true;
    }

    std::vector<std::string> lines;
    if (!remote_call("shopstate", own_request_header() + windowLines.str(), lines, errorOut)) {
        return false;
    }
    parse(lines);
    return true;
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::shop_admin_state(std::time_t now, SeasonRow& currentOut, SeasonRow& nextOut,
                                        std::vector<ShopRotationRow>& currentRotationOut,
                                        std::vector<ShopRotationRow>& nextRotationOut,
                                        std::vector<FlashRoundRow>& flashOut, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    currentRotationOut.clear();
    nextRotationOut.clear();
    flashOut.clear();

    const SeasonWindow current = season_for(now);
    const SeasonWindow next = next_season_after(now);
    currentOut = SeasonRow{current.number, current.startsAt, current.endsAt};
    nextOut = SeasonRow{next.number, next.startsAt, next.endsAt};

    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }

    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) || !isAdmin) {
            errorOut = "Admin access denied.";
            return false;
        }
        resolve_current_season_locked(now, currentOut);
        resolve_next_season_locked(currentOut, nextOut);
        if (!repository_->get_shop_rotation(currentOut.seasonNumber, currentRotationOut) ||
            !repository_->get_shop_rotation(nextOut.seasonNumber, nextRotationOut) ||
            !repository_->list_flash_rounds(/*liveOnly=*/false, now, flashOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        return true;
    }

    std::ostringstream request;
    request << own_request_header()
            << "season=" << current.number << '\n'
            << "starts=" << static_cast<long long>(current.startsAt) << '\n'
            << "ends=" << static_cast<long long>(current.endsAt) << '\n'
            << "nextseason=" << next.number << '\n'
            << "nextstarts=" << static_cast<long long>(next.startsAt) << '\n'
            << "nextends=" << static_cast<long long>(next.endsAt) << '\n';
    std::vector<std::string> lines;
    if (!remote_call("shopadmin", request.str(), lines, errorOut)) {
        return false;
    }
    for (const auto& line : lines) {
        if (line.rfind("ROT\t", 0) == 0) {
            ShopRotationRow row;
            if (parse_rotation_line(line, row)) {
                currentRotationOut.push_back(std::move(row));
            }
        } else if (line.rfind("NROT\t", 0) == 0) {
            ShopRotationRow row;
            if (parse_rotation_line(line, row)) {
                nextRotationOut.push_back(std::move(row));
            }
        } else if (line.rfind("FLASH\t", 0) == 0) {
            FlashRoundRow round;
            if (parse_flash_line(line, round)) {
                flashOut.push_back(std::move(round));
            }
        }
    }
    return true;
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::shop_set_rotation(int seasonNumber, const std::vector<ShopRotationRow>& rows,
                                         std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) || !isAdmin ||
            !perms.spawnItems) {
            errorOut = "Admin access denied.";
            return false;
        }
        if (!repository_->set_shop_rotation(seasonNumber, rows, errorOut)) {
            return false;
        }
        repository_->audit_admin_action(status_.steamId64, "shop_rotation", 0,
                                        "season=" + std::to_string(seasonNumber) +
                                            " slots=" + std::to_string(rows.size()));
        return true;
    }
    std::ostringstream request;
    request << own_request_header() << "season=" << seasonNumber << '\n';
    for (const ShopRotationRow& row : rows) {
        append_rotation_line(request, "ROT", row);
    }
    std::vector<std::string> lines;
    return remote_call("shoprot", request.str(), lines, errorOut);
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::shop_create_flash_round(const FlashRoundRow& round, unsigned long long& flashIdOut,
                                               std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    flashIdOut = 0;
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) || !isAdmin ||
            !perms.spawnItems) {
            errorOut = "Admin access denied.";
            return false;
        }
        FlashRoundRow row = round;
        row.createdBy = status_.steamId64;
        if (!repository_->create_flash_round(row, flashIdOut, errorOut)) {
            return false;
        }
        repository_->audit_admin_action(status_.steamId64, "flash_round_create", 0,
                                        row.itemName + " x" + std::to_string(row.stockTotal) +
                                            " @" + std::to_string(row.price) + "c (" +
                                            std::to_string(row.priceOffsetPercent) + "% off sheet)");
        if (eventBroadcaster_) {
            eventBroadcaster_("shop.changed", "{}");
        }
        return true;
    }
    std::ostringstream request;
    request << own_request_header()
            << "season=" << round.seasonNumber << '\n'
            << "name=" << encode_field(round.itemName) << '\n'
            << "price=" << round.price << '\n'
            << "offset=" << round.priceOffsetPercent << '\n'
            << "stock=" << round.stockTotal << '\n'
            << "starts=" << static_cast<long long>(round.startsAt) << '\n'
            << "ends=" << static_cast<long long>(round.endsAt) << '\n';
    std::vector<std::string> lines;
    if (!remote_call("flashnew", request.str(), lines, errorOut)) {
        return false;
    }
    flashIdOut = std::strtoull(line_value(lines, "flash").c_str(), nullptr, 10);
    return true;
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::shop_cancel_flash_round(unsigned long long flashId, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) || !isAdmin ||
            !perms.spawnItems) {
            errorOut = "Admin access denied.";
            return false;
        }
        if (!repository_->cancel_flash_round(flashId, errorOut)) {
            return false;
        }
        repository_->audit_admin_action(status_.steamId64, "flash_round_cancel", 0,
                                        "flash=" + std::to_string(flashId));
        if (eventBroadcaster_) {
            eventBroadcaster_("shop.changed", "{}");
        }
        return true;
    }
    std::ostringstream request;
    request << own_request_header() << "flash=" << flashId << '\n';
    std::vector<std::string> lines;
    return remote_call("flashcancel", request.str(), lines, errorOut);
}

// Takes one unit of a flash round's GLOBAL stock for this launcher's own player.
bool InventoryManager::shop_claim_flash_stock(unsigned long long flashId, FlashRoundRow& roundOut,
                                              int& remainingOut, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    remainingOut = 0;
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    const std::time_t now = std::time(nullptr);
    if (status_.backendMode == BackendMode::HostDatabase) {
        return repository_->claim_flash_stock(flashId, status_.steamId64, now, roundOut, remainingOut,
                                              errorOut);
    }
    std::ostringstream request;
    request << own_request_header() << "flash=" << flashId << '\n';
    std::vector<std::string> lines;
    if (!remote_call("flashclaim", request.str(), lines, errorOut)) {
        return false;
    }
    for (const auto& line : lines) {
        if (line.rfind("FLASH\t", 0) == 0 && parse_flash_line(line, roundOut)) {
            break;
        }
    }
    remainingOut = std::atoi(line_value(lines, "remaining").c_str());
    return true;
}

bool InventoryManager::shop_release_flash_claim(unsigned long long flashId)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (!ready()) {
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        return repository_->release_flash_stock(flashId, status_.steamId64);
    }
    std::ostringstream request;
    request << own_request_header() << "flash=" << flashId << '\n';
    std::vector<std::string> lines;
    std::string error;
    return remote_call("flashrelease", request.str(), lines, error);
}

#ifdef CS_ADMIN_BUILD

// The shop part of handle_service_request_locked (which still decides that a
// request belongs here: its "shopAction" list). Same lock, same order of checks.
std::string InventoryManager::handle_shop_action_locked(
        const std::string& action, const std::vector<std::string>& lines,
        unsigned long long steamId64, const std::string& presentedToken)
{
        // 7 Oct 2026: through the short per-player memory of the token
        // (player_token_matches_locked) -- the same check, one database read
        // fewer on nearly every request.
        bool tokenMatches = false;
        if (!player_token_matches_locked(steamId64, presentedToken, tokenMatches)) {
            return error_response("Identity lookup failed: " + repository_->last_error());
        }
        if (!tokenMatches) {
            return error_response("Identity token mismatch — load the inventory first to register this launcher.");
        }
        repository_->touch_player_last_seen(steamId64);

        if (action == "shopstate") {
            // The window arrives computed. The host stores it if it has not
            // seen this season before and answers with what is stored, so a
            // client whose clock is adrift is corrected by the backend rather
            // than quietly shopping in a different season.
            SeasonRow requested;
            requested.seasonNumber = std::atoi(line_value(lines, "season").c_str());
            requested.startsAt =
                static_cast<std::time_t>(std::strtoll(line_value(lines, "starts").c_str(), nullptr, 10));
            requested.endsAt =
                static_cast<std::time_t>(std::strtoll(line_value(lines, "ends").c_str(), nullptr, 10));
            if (requested.seasonNumber <= 0) {
                const SeasonWindow window = season_for(std::time(nullptr));
                requested = SeasonRow{window.number, window.startsAt, window.endsAt};
            }
            // The same observation, from a REMOTE launcher's shop request. A
            // player machine has no database and cannot pay anybody; what it
            // can do is be the thing that noticed, and that is enough -- the
            // work happens here, on the host, exactly once.
            maybe_start_season_rollover_locked();

            // The client's computed window is a HINT about its clock, not the
            // answer: the host resolves the season itself, so a launcher whose
            // clock is adrift -- or whose calendar has been overruled by an
            // admin here -- is corrected rather than left shopping in a
            // different season.
            SeasonRow stored = requested;
            if (!resolve_current_season_locked(std::time(nullptr), stored)) {
                repository_->ensure_season(requested, stored);
            }

            // The window and the live flash rounds, and nothing else (6 Nov
            // 2026). No ROT lines: the shop stocks every priced container at
            // the sheet, so there is no shelf to send. A launcher from before
            // this change falls back to its built-in shelf on an empty
            // rotation and still buys at the sheet, which is what this host
            // now charges everyone.
            std::vector<FlashRoundRow> flash;
            if (!repository_->list_flash_rounds(/*liveOnly=*/true, std::time(nullptr), flash)) {
                return error_response("Flash rounds failed: " + repository_->last_error());
            }
            std::ostringstream response;
            response << "ok=1\n"
                     << "season=" << stored.seasonNumber << '\n'
                     << "starts=" << static_cast<long long>(stored.startsAt) << '\n'
                     << "ends=" << static_cast<long long>(stored.endsAt) << '\n';
            for (const FlashRoundRow& round : flash) {
                append_flash_line(response, round);
            }
            // 20 Dec 2026: the weekly shop prices (host_shop_prices.hpp). The
            // table goes only to a launcher that says which week it has and
            // has another; each live round's fixed price every time.
            if (HostShopPrices::instance().configured()) {
                const long long takenAt = HostShopPrices::instance().week_taken_at();
                response << "shopweek=" << takenAt << '\n';
                const std::string had = line_value(lines, "week");
                if (!had.empty() && std::strtoll(had.c_str(), nullptr, 10) != takenAt) {
                    for (const auto& [name, cents] : HostShopPrices::instance().week_table()) {
                        response << "SHOPPRICE\t" << cents << '\t' << name << '\n';
                    }
                }
                for (const FlashRoundRow& round : flash) {
                    const long long cents = HostShopPrices::instance().flash_cents(round);
                    if (cents > 0) {
                        response << "FLASHPRICE\t" << round.flashId << '\t' << cents << '\n';
                    }
                }
            }
            return response.str();
        }

        if (action == "nameprice") {
            // What the Shop's Name Change costs. Public to any signed-in
            // player: it is a price on a shelf.
            long long cents = 0;
            if (!repository_->name_change_price_cents(cents)) {
                return error_response("Name change price failed: " + repository_->last_error());
            }
            return "ok=1\npriceCents=" + std::to_string(cents) + "\n";
        }

        if (action == "memberperks") {
            // What the memberships give. Open to any signed-in player: the
            // launcher needs it to know whether to offer clips at all.
            MemberPerks perks;
            if (!repository_->member_perks(perks)) {
                return error_response("Member perks failed: " + repository_->last_error());
            }
            return "ok=1\n" + member_perks_text(perks, '\n');
        }

        if (action == "srtable") {
            // The reward table as a PLAYER reads it: what each tier pays, and
            // what the band names mean. No pool, no runs, no ledger -- a page
            // that could see the pool could see the shape of what has not been
            // granted yet, and the runs are somebody else's business.
            std::vector<SeasonRewardTier> tiers;
            std::vector<SeasonRewardBand> bands;
            if (!repository_->get_season_reward_tiers(tiers) ||
                !repository_->get_season_reward_bands(bands)) {
                return error_response("Reward table failed: " + repository_->last_error());
            }
            std::ostringstream response;
            response << "ok=1\n";
            for (const SeasonRewardTier& tier : tiers) {
                append_tier_line(response, "STIER", tier);
            }
            for (const SeasonRewardBand& band : bands) {
                append_band_line(response, "SBAND", band);
            }
            // The asking player's matches this season, for the Rewards tab's
            // "12 of 25 games" line. Left out on failure; the tab then just
            // does not show the line.
            SeasonRow season;
            int games = 0;
            if (resolve_current_season_locked(std::time(nullptr), season) &&
                repository_->count_season_games(steamId64, season.startsAt, season.endsAt,
                                                games)) {
                response << "SGAMES\t" << games << "\n";
            }
            return response.str();
        }

        const unsigned long long flashId =
            std::strtoull(line_value(lines, "flash").c_str(), nullptr, 10);
        if (flashId == 0) {
            return error_response("Missing flash round id.");
        }

        if (action == "flashclaim") {
            FlashRoundRow round;
            int remaining = 0;
            std::string error;
            if (!repository_->claim_flash_stock(flashId, steamId64, std::time(nullptr), round, remaining,
                                                error)) {
                return error_response(error);
            }
            std::ostringstream response;
            response << "ok=1\nremaining=" << remaining << '\n';
            append_flash_line(response, round);
            return response.str();
        }

        // flashrelease: the claim's compensation, sent when the grant that
        // followed it failed. Never fails loudly -- the purchase has already
        // been refused and the player has been told; a stuck unit is a
        // reconciliation problem, not something to report twice.
        repository_->release_flash_stock(flashId, steamId64);
        return "ok=1\n";
}

#endif

}  // namespace cs
