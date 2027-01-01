// ---------------------------------------------------------------------------
// The host's answers to a player's friends, profile, loadout, clip and trading requests.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

namespace cs {

namespace {

void append_friend_line(std::ostringstream& out, const FriendLinkRow& link)
{
    out << "FRIEND\t" << link.steamId
        << '\t' << encode_field(link.persona)
        << '\t' << link.state
        << '\t' << static_cast<long long>(link.addedAt)
        << '\t' << static_cast<long long>(link.lastSeenAt)
        << '\t' << link.presence
        << '\n';
}

// BLOCK line: one player this player has blocked.
void append_block_line(std::ostringstream& out, const BlockRow& block)
{
    out << "BLOCK\t" << block.steamId << '\t' << encode_field(block.persona) << '\t'
        << static_cast<long long>(block.createdAt) << '\n';
}

// WANT line: one Looking-for entry.
void append_want_line(std::ostringstream& out, const TradeWantRow& want)
{
    out << "WANT\t" << want.wantId << '\t' << want.definitionId << '\t' << encode_field(want.displayName)
        << '\t' << want.wearMin << '\t' << want.wearMax << '\t' << want.statTrak
        << '\t' << static_cast<long long>(want.createdAt) << '\n';
}

// DEF line: one catalog search hit for the Looking-for composer.
void append_definition_line(std::ostringstream& out, const DefinitionSearchRow& row)
{
    out << "DEF\t" << row.definitionId << '\t' << encode_field(row.displayName) << '\t' << row.itemType
        << '\t' << row.rarity << '\n';
}

// MATCH line: one owner of an item that satisfies a want (or, on the reverse
// view, one seeker of an item this player owns -- same shape, `tag` says
// which). The item rides as its ITEM encoding after a fixed prefix, the way
// TITEM carries a trade item; the prefix is fixed-width so the ITEM tail's
// own varying field count never shifts anything.
void append_match_line(std::ostringstream& out, const char* tag, const TradeWantMatchRow& match)
{
    std::ostringstream itemLine;
    append_item_line(itemLine, match.item);
    std::string encoded = itemLine.str();  // "ITEM\t...\n"
    encoded.erase(0, 5);
    if (!encoded.empty() && encoded.back() == '\n') {
        encoded.pop_back();
    }
    out << tag << '\t' << match.wantId << '\t' << match.ownerSteamId << '\t' << encode_field(match.ownerPersona)
        << '\t' << static_cast<long long>(match.ownerLastSeenAt) << '\t' << match.ownerPresence << '\t' << encoded
        << '\n';
}

// DROP line (28 Sep 2026): one match drop for the big drops feed or the
// after-match screen. Same shape as MATCH: a fixed prefix, then the item's
// ITEM encoding, so the item's own varying field count never shifts anything.
//   DROP  ownerSteamId  ownerName  droppedAt  priceCents  <ITEM fields...>
void append_drop_line(std::ostringstream& out, const InventoryRepository::RecentDrop& drop)
{
    std::ostringstream itemLine;
    append_item_line(itemLine, drop.item);
    std::string encoded = itemLine.str();  // "ITEM\t...\n"
    encoded.erase(0, 5);
    if (!encoded.empty() && encoded.back() == '\n') {
        encoded.pop_back();
    }
    out << "DROP\t" << drop.ownerSteamId << '\t' << encode_field(drop.ownerName) << '\t'
        << static_cast<long long>(drop.droppedAt) << '\t' << drop.priceCents << '\t' << encoded << '\n';
}

std::vector<unsigned long long> parse_id_list(const std::string& text)
{
    std::vector<unsigned long long> ids;
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find(',', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        const unsigned long long id = std::strtoull(text.substr(start, end - start).c_str(), nullptr, 10);
        if (id != 0) {
            ids.push_back(id);
        }
        start = end + 1;
    }
    return ids;
}

}  // namespace

#ifdef CS_ADMIN_BUILD

// The social part of handle_service_request_locked (which still decides that a
// request belongs here: its "socialAction" list). Same lock, same order of checks.
std::string InventoryManager::handle_social_action_locked(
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

        const unsigned long long targetSteamId =
            std::strtoull(line_value(lines, "target").c_str(), nullptr, 10);

        if (action == "psearch") {
            std::vector<std::pair<unsigned long long, std::string>> players;
            if (!repository_->search_players(decode_field(line_value(lines, "q")), players)) {
                return error_response("Player search failed: " + repository_->last_error());
            }
            std::ostringstream response;
            response << "ok=1\n";
            for (const auto& player : players) {
                if (player.first == steamId64) {
                    continue;  // no point offering yourself
                }
                response << "PLAYER\t" << player.first << '\t' << encode_field(player.second) << '\n';
            }
            return response.str();
        }

        if (action == "report") {
            std::string error;
            if (!repository_->create_report(steamId64, targetSteamId,
                                            decode_field(line_value(lines, "reason")), error,
                                            decode_field(line_value(lines, "match")))) {
                return error_response(error);
            }
            return "ok=1\n";
        }

        if (action == "fsend" || action == "faccept" || action == "fremove") {
            std::string error;
            bool ok = false;
            if (action == "fsend") {
                ok = repository_->send_friend_request(steamId64, targetSteamId, error);
            } else if (action == "faccept") {
                ok = repository_->accept_friend_request(steamId64, targetSteamId, error);
            } else {
                ok = repository_->remove_friend_link(steamId64, targetSteamId, error);
            }
            return ok ? std::string("ok=1\n") : error_response(error);
        }

        if (action == "flist") {
            std::vector<FriendLinkRow> links;
            if (!repository_->list_friend_links(steamId64, links)) {
                return error_response("Friend list failed: " + repository_->last_error());
            }
            std::ostringstream response;
            response << "ok=1\n";
            for (auto& link : links) {
                link.presence = effective_presence_locked(link.steamId, link.lastSeenAt);
                append_friend_line(response, link);
            }
            return response.str();
        }

        if (action == "hb") {
            // Presence heartbeat: record what this player is doing right now
            // and answer with the live status of everyone on their friends
            // list, so a single 10s round-trip keeps both directions fresh.
            int reported = std::atoi(line_value(lines, "pstatus").c_str());
            if (reported < 1 || reported > 5) {
                reported = 1;
            }
            livePresence_[steamId64] = LivePresence{reported, std::time(nullptr)};
            std::vector<FriendLinkRow> links;
            if (!repository_->list_friend_links(steamId64, links)) {
                return error_response("Friend list failed: " + repository_->last_error());
            }
            std::ostringstream response;
            response << "ok=1\n";
            // Own row first: the server-confirmed status (e.g. "in game" from
            // the RCON probe) that the requesting launcher should display.
            response << "PRES\t" << steamId64 << '\t'
                     << effective_presence_locked(steamId64, std::time(nullptr)) << '\n';
            for (const auto& link : links) {
                response << "PRES\t" << link.steamId << '\t'
                         << effective_presence_locked(link.steamId, link.lastSeenAt) << '\n';
            }
            return response.str();
        }

        if (action == "floatranks") {
            // No target = the caller. A target is allowed because a profile
            // backpack is public and its medals are the same public fact.
            const unsigned long long subject = targetSteamId != 0 ? targetSteamId : steamId64;
            // M27: the ranking is a window function over every live item of
            // every definition the subject holds -- the single most expensive
            // read the host serves, and it was run under the host lock on
            // every inventory change of every player. Cached per subject for
            // kFloatRanksHostTtlSeconds ❓; the launcher's own cache sits in
            // front of this one, so a player sees a new medal within the sum.
            std::vector<InventoryRepository::FloatRank> ranks;
            const std::time_t nowRanks = std::time(nullptr);
            const auto cached = floatRanksHostCache_.find(subject);
            if (cached != floatRanksHostCache_.end() &&
                nowRanks - cached->second.first < kFloatRanksHostTtlSeconds) {
                ranks = cached->second.second;
            } else {
                if (!repository_->float_ranks(subject, ranks)) {
                    return error_response("Float ranking failed: " + repository_->last_error());
                }
                if (floatRanksHostCache_.size() > 2000) {
                    floatRanksHostCache_.clear();  // bounded, crudely; it refills
                }
                floatRanksHostCache_[subject] = {nowRanks, ranks};
            }
            std::ostringstream response;
            response << "ok=1\n";
            for (const auto& rank : ranks) {
                // 8 Nov 2026: a fifth field, the highest float medal. Older
                // launchers read the first four and ignore it.
                response << "RANK\t" << rank.dbItemId << '\t' << rank.rank << '\t'
                         << rank.contenders << '\t' << rank.worstRank << '\n';
            }
            return response.str();
        }

        if (action == "bigdrops") {
            std::vector<InventoryRepository::RecentDrop> drops;
            std::string dropsError;
            if (!big_drops_host_locked(drops, dropsError)) {
                return error_response(dropsError);
            }
            std::ostringstream response;
            response << "ok=1\n";
            for (const auto& drop : drops) {
                append_drop_line(response, drop);
            }
            return response.str();
        }

        if (action == "mydrops") {
            // Always the requesting player's own: no target, so nobody can
            // read another player's drops through this door.
            long long since = std::strtoll(line_value(lines, "since").c_str(), nullptr, 10);
            const long long floor = static_cast<long long>(std::time(nullptr)) - kBigDropsWindowSeconds;
            if (since < floor) {
                since = floor;
            }
            std::vector<InventoryRepository::RecentDrop> drops;
            if (!repository_->recent_drops(since, steamId64, false, 50, drops)) {
                return error_response("Drops lookup failed: " + repository_->last_error());
            }
            std::ostringstream response;
            response << "ok=1\n";
            for (auto& drop : drops) {
                if (itemPriceLookup_) {
                    drop.priceCents = itemPriceLookup_(drop.item);
                }
                append_drop_line(response, drop);
            }
            return response.str();
        }

        if (action == "pinv") {
            std::vector<InventoryItem> items;
            std::vector<DefaultEquip> ignoredEquips;
            if (!repository_->load_inventory(targetSteamId, items, ignoredEquips)) {
                return error_response("Inventory load failed: " + repository_->last_error());
            }
            std::ostringstream response;
            response << "ok=1\n";
            for (const auto& item : items) {
                append_item_line(response, item);
            }
            // M39: the profile showcase rides along, one line per slot.
            std::vector<long long> showcase;
            if (repository_->load_showcase(targetSteamId, showcase)) {
                for (std::size_t position = 0; position < showcase.size(); ++position) {
                    response << "SHOWCASE\t" << position << '\t' << showcase[position] << '\n';
                }
            }
            // Trades overhaul: the target's not-for-trade marks, so the
            // composer never offers for an item the door would refuse.
            std::vector<unsigned long long> noOffers;
            if (repository_->list_no_offers(targetSteamId, noOffers)) {
                for (const unsigned long long itemId : noOffers) {
                    response << "NF\t" << itemId << '\n';
                }
            }
            return response.str();
        }

        if (action == "sshow") {
            // M39: the subject is the requesting player, never target=.
            const std::vector<unsigned long long> raw = parse_id_list(line_value(lines, "items"));
            std::vector<long long> itemIds(raw.begin(), raw.end());
            std::string showcaseError;
            if (!repository_->set_showcase(steamId64, itemIds, showcaseError)) {
                return error_response(showcaseError.empty() ? "That showcase could not be saved." : showcaseError);
            }
            return "ok=1\n";
        }

        if (action == "pfriends") {
            // Public friends list of any registered player. Accepted links
            // only — list_public_friends() filters pending requests out, so
            // this cannot expose who somebody has asked or been asked by.
            std::vector<FriendLinkRow> links;
            if (!repository_->list_public_friends(targetSteamId, links)) {
                return error_response("Friend list failed: " + repository_->last_error());
            }
            std::ostringstream response;
            response << "ok=1\n";
            for (auto& link : links) {
                link.presence = effective_presence_locked(link.steamId, link.lastSeenAt);
                append_friend_line(response, link);
            }
            return response.str();
        }

        // --- profile bios ---------------------------------------------
        //
        // Read is open to any signed-in launcher: a bio is written to be read
        // by whoever opens the profile. Write is the SIGNED-IN account's own,
        // with no target field at all -- there is no shape of this request
        // that puts text on somebody else's profile.
        if (action == "ihist") {
            const unsigned long long itemId = std::strtoull(line_value(lines, "item").c_str(), nullptr, 10);
            InventoryRepository::ItemOwnership ownership;
            if (itemId == 0 || !repository_->load_item_ownership(itemId, ownership)) {
                const std::string why = repository_->last_error();
                return error_response(why.empty() ? "That item is not on the host." : "History read failed: " + why);
            }
            std::ostringstream response;
            response << "ok=1\nowner=" << ownership.currentOwner << '\t' << (ownership.deleted ? 1 : 0) << '\t'
                     << encode_field(ownership.currentOwnerName) << '\n';
            for (const InventoryRepository::OwnershipRecord& record : ownership.history) {
                response << "H\t" << record.historyId << '\t' << record.previousOwner << '\t' << record.newOwner
                         << '\t' << static_cast<long long>(record.changedAt) << '\t' << encode_field(record.reason)
                         << '\t' << encode_field(record.newOwnerName) << '\n';
            }
            return response.str();
        }

        if (action == "bioget") {
            std::string bio;
            if (!repository_->get_player_bio(targetSteamId, bio)) {
                return error_response("Bio read failed: " + repository_->last_error());
            }
            long long commends = 0;
            repository_->count_commends(targetSteamId, commends);
            long long mvps = 0;
            repository_->count_mvps(targetSteamId, mvps);
            std::ostringstream response;
            response << "ok=1\nbio=" << encode_multiline_field(bio) << '\n'
                     << "commends=" << commends << '\n'
                     << "mvps=" << mvps << '\n';
            return response.str();
        }

        if (action == "socget") {
            std::string socials;
            if (!repository_->get_player_socials(targetSteamId, socials)) {
                return error_response("Socials read failed: " + repository_->last_error());
            }
            // How many players used this player's creator code: the number and
            // nothing else leaves the host. -1 = not a creator.
            int broughtIn = -1;
            repository_->creator_code_uses(targetSteamId, broughtIn);
            return "ok=1\nsocials=" + encode_field(socials) + "\nbroughtIn=" + std::to_string(broughtIn) + "\n";
        }

        if (action == "socset") {
            // The subject is whoever authenticated, never target=.
            std::string socialsError;
            if (!repository_->set_player_socials(steamId64, decode_field(line_value(lines, "socials")),
                                                 socialsError)) {
                return error_response(socialsError.empty() ? "Those socials could not be saved." : socialsError);
            }
            return "ok=1\n";
        }

        // 30 Nov 2026: three loadouts to switch between (loadout_sets.hpp).
        // The subject is whoever authenticated, never target=.
        if (action == "loadsets") {
            int active = 1;
            std::vector<InventoryRepository::LoadoutSetRow> used;
            bool pending = false;
            std::string equips;
            std::string defaults;
            if (!repository_->get_loadout_sets(steamId64, active, used, pending, equips, defaults)) {
                return error_response("Loadouts read failed: " + repository_->last_error());
            }
            std::ostringstream response;
            response << "ok=1\nactive=" << active << "\nused=";
            bool firstUsed = true;
            for (const auto& row : used) {
                // A row that only holds a name is not a used loadout.
                if (!row.used) {
                    continue;
                }
                response << (firstUsed ? "" : ",") << row.number << ':' << row.itemCount;
                firstUsed = false;
            }
            response << "\npending=" << (pending ? 1 : 0) << '\n';
            for (const auto& row : used) {
                if (!row.name.empty()) {
                    response << "name" << row.number << '=' << encode_field(row.name) << '\n';
                }
            }
            if (pending) {
                response << "equips=" << encode_field(equips) << '\n'
                         << "defaults=" << encode_field(defaults) << '\n';
            }
            return response.str();
        }

        if (action == "loadswitch") {
            const int to = std::atoi(line_value(lines, "to").c_str());
            int active = 1;
            bool fresh = false;
            bool apply = false;
            std::string equips;
            std::string defaults;
            std::string switchError;
            if (!repository_->switch_loadout_set(steamId64, to, decode_field(line_value(lines, "equips")),
                                                 decode_field(line_value(lines, "defaults")), active, fresh, apply,
                                                 equips, defaults, switchError)) {
                return error_response(switchError.empty() ? "That loadout could not be switched to." : switchError);
            }
            std::ostringstream response;
            response << "ok=1\nactive=" << active << "\nfresh=" << (fresh ? 1 : 0) << "\napply=" << (apply ? 1 : 0)
                     << '\n';
            if (apply) {
                response << "equips=" << encode_field(equips) << '\n'
                         << "defaults=" << encode_field(defaults) << '\n';
            }
            return response.str();
        }

        if (action == "loadname") {
            std::string cleanName;
            std::string nameError;
            if (!repository_->rename_loadout_set(steamId64, std::atoi(line_value(lines, "set").c_str()),
                                                 decode_field(line_value(lines, "name")), cleanName, nameError)) {
                return error_response(nameError.empty() ? "That loadout could not be renamed." : nameError);
            }
            return "ok=1\nname=" + encode_field(cleanName) + "\n";
        }

        if (action == "loadack") {
            if (!repository_->confirm_loadout_set(steamId64, std::atoi(line_value(lines, "set").c_str()))) {
                return error_response("Loadout confirm failed: " + repository_->last_error());
            }
            return "ok=1\n";
        }

        if (action == "clipcount" || action == "clipuse") {
            const long long today =
                mission_period_start(MissionPeriod::Daily, static_cast<long long>(std::time(nullptr)));
            int uses = 0;
            const bool ok = action == "clipuse" ? repository_->add_clip_use(steamId64, today, uses)
                                                : repository_->clip_uses(steamId64, today, uses);
            if (!ok) {
                return error_response("Clip count failed: " + repository_->last_error());
            }
            return "ok=1\nuses=" + std::to_string(uses) + "\n";
        }

        if (action == "coachroleset") {
            std::string roleError;
            // The subject is whoever this request authenticated as.
            if (!repository_->set_coach_role(steamId64, decode_field(line_value(lines, "t")),
                                             decode_field(line_value(lines, "ct")), line_value(lines, "igl") == "1",
                                             roleError)) {
                return error_response(roleError.empty() ? "That role could not be saved." : roleError);
            }
            return "ok=1\n";
        }

        if (action == "bioset") {
            std::string bioError;
            // steamId64, deliberately, and never targetSteamId: the subject is
            // whoever this request authenticated as.
            if (!repository_->set_player_bio(steamId64,
                                             decode_multiline_field(line_value(lines, "bio")),
                                             bioError)) {
                return error_response(bioError.empty() ? "That bio could not be saved." : bioError);
            }
            return "ok=1\n";
        }

        if (action == "nameset") {
            std::string nameError;
            // Same rule as the bio: the subject is whoever authenticated.
            if (!repository_->set_player_display_name(steamId64,
                                                      decode_field(line_value(lines, "name")),
                                                      nameError)) {
                return error_response(nameError.empty() ? "That name could not be saved." : nameError);
            }
            // What the player is now called, so the launcher adopts exactly
            // what was stored (sanitised) rather than what it typed.
            // Read back after the save. If that read fails the name WAS
            // saved, so the answer is still ok, but it carries what the
            // player asked for rather than an empty name that a launcher
            // would take as "no name" (10 Oct 2026).
            std::string chosen;
            if (!repository_->get_player_display_name(steamId64, chosen)) {
                chosen = decode_field(line_value(lines, "name"));
            }
            if (nameChangedHandler_ && !chosen.empty()) {
                nameChangedHandler_(steamId64, chosen);
            }
            return "ok=1\nname=" + encode_field(chosen) + "\n";
        }

        if (action == "namebuy") {
            // The subject is whoever authenticated; the price is the host's.
            std::string stored;
            std::string buyError;
            long long charged = 0;
            long long balance = -1;
            if (!repository_->buy_display_name_change(steamId64, decode_field(line_value(lines, "name")),
                                                      decode_field(line_value(lines, "key")), stored,
                                                      charged, balance, buyError)) {
                return error_response(buyError.empty() ? "That name change could not be made." : buyError);
            }
            if (nameChangedHandler_ && !stored.empty()) {
                nameChangedHandler_(steamId64, stored);
            }
            std::ostringstream response;
            response << "ok=1\nname=" << encode_field(stored) << '\n'
                     << "priceCents=" << charged << '\n'
                     << "balanceCents=" << balance << '\n';
            return response.str();
        }

        // Two names for one handler. "tcreatecash" exists so that a launcher
        // offering MONEY gets an "Unknown action." from a host too old to move
        // any -- rather than an item-only trade quietly created in its place.
        // See create_trade_offer for the whole of that argument.
        // And a third, "tcreateunit", for an offer with a storage unit in it:
        // a host that has never heard of units travelling with their contents
        // answers "Unknown action." rather than moving an empty box. The three
        // are one handler because the repository expands units itself.
        // And a fourth, "tcounter" (2026-09-14): a counter offer, which also
        // resolves the offer it answers. Its own verb for the same reason:
        // an old host that ignored "counter=" would create a plain offer and
        // leave the original open -- two offers over the same items.
        if (action == "tcreate" || action == "tcreatecash" || action == "tcreateunit" || action == "tcounter") {
            const std::vector<unsigned long long> give = parse_id_list(line_value(lines, "give"));
            const std::vector<unsigned long long> take = parse_id_list(line_value(lines, "take"));
            // Absent on an older launcher, which means it is offering items
            // only. std::strtoll of "" is 0, so no branch is needed to say so.
            const long long giveCash = std::strtoll(line_value(lines, "givecash").c_str(), nullptr, 10);
            const long long takeCash = std::strtoll(line_value(lines, "takecash").c_str(), nullptr, 10);
            // Absent on an older launcher too, which means no note.
            const std::string note = decode_field(line_value(lines, "note"));
            const unsigned long long counterOf = action == "tcounter"
                ? std::strtoull(line_value(lines, "counter").c_str(), nullptr, 10)
                : 0;
            if (action == "tcounter" && counterOf == 0) {
                return error_response("A counter offer has to name the offer it answers.");
            }
            unsigned long long tradeId = 0;
            std::string error;
            if (!repository_->create_trade(steamId64, targetSteamId, give, take,
                                           giveCash, takeCash, tradeId, error, note, counterOf)) {
                return error_response(error);
            }
            return "ok=1\ntrade=" + std::to_string(tradeId) + "\n";
        }

        // ---- trades overhaul: blocks, settings, Looking-for, not-for-trade ----
        if (action == "bset" || action == "bdel") {
            std::string error;
            const bool ok = action == "bset"
                ? repository_->block_player(steamId64, targetSteamId, error)
                : repository_->unblock_player(steamId64, targetSteamId, error);
            return ok ? std::string("ok=1\n") : error_response(error);
        }
        if (action == "blist") {
            std::vector<BlockRow> blocks;
            if (!repository_->list_blocks(steamId64, blocks)) {
                return error_response("Block list failed: " + repository_->last_error());
            }
            std::ostringstream response;
            response << "ok=1\n";
            for (const auto& block : blocks) {
                append_block_line(response, block);
            }
            return response.str();
        }
        if (action == "tsget") {
            int offersFrom = 0;
            bool reverse = false;
            if (!repository_->get_offers_from(steamId64, offersFrom) ||
                !repository_->get_wants_reverse_view(steamId64, reverse)) {
                return error_response("Settings read failed: " + repository_->last_error());
            }
            return "ok=1\noffers=" + std::to_string(offersFrom) + "\nreverse=" + (reverse ? "1" : "0") + "\n";
        }
        if (action == "tsset") {
            std::string error;
            const int offersFrom = std::atoi(line_value(lines, "offers").c_str());
            const bool reverse = line_value(lines, "reverse") == "1";
            if (!repository_->set_offers_from(steamId64, offersFrom, error) ||
                !repository_->set_wants_reverse_view(steamId64, reverse, error)) {
                return error_response(error);
            }
            return "ok=1\n";
        }
        if (action == "dsearch") {
            std::vector<DefinitionSearchRow> rows;
            if (!repository_->search_definitions(decode_field(line_value(lines, "q")), rows)) {
                return error_response("Catalog search failed: " + repository_->last_error());
            }
            std::ostringstream response;
            response << "ok=1\n";
            for (const auto& row : rows) {
                append_definition_line(response, row);
            }
            return response.str();
        }
        if (action == "lflist") {
            std::vector<TradeWantRow> wants;
            if (!repository_->list_wants(steamId64, wants)) {
                return error_response("Looking-for list failed: " + repository_->last_error());
            }
            std::ostringstream response;
            response << "ok=1\n";
            for (const auto& want : wants) {
                append_want_line(response, want);
            }
            return response.str();
        }
        if (action == "lfadd") {
            const unsigned long long definitionId = std::strtoull(line_value(lines, "def").c_str(), nullptr, 10);
            const double wearMin = std::strtod(line_value(lines, "wmin").c_str(), nullptr);
            const std::string wearMaxText = line_value(lines, "wmax");
            const double wearMax = wearMaxText.empty() ? 1.0 : std::strtod(wearMaxText.c_str(), nullptr);
            const std::string statText = line_value(lines, "st");
            const int statTrak = statText.empty() ? -1 : std::atoi(statText.c_str());
            unsigned long long wantId = 0;
            std::string error;
            if (!repository_->add_want(steamId64, definitionId, wearMin, wearMax, statTrak, wantId, error)) {
                return error_response(error);
            }
            return "ok=1\nwant=" + std::to_string(wantId) + "\n";
        }
        if (action == "lfdel") {
            const unsigned long long wantId = std::strtoull(line_value(lines, "want").c_str(), nullptr, 10);
            std::string error;
            if (!repository_->remove_want(steamId64, wantId, error)) {
                return error_response(error);
            }
            return "ok=1\n";
        }
        if (action == "lfmatch") {
            std::vector<TradeWantMatchRow> matches;
            if (!repository_->match_wants(steamId64, matches)) {
                return error_response("Looking-for search failed: " + repository_->last_error());
            }
            std::vector<TradeWantMatchRow> wanted;
            bool reverse = false;
            if (repository_->get_wants_reverse_view(steamId64, reverse) && reverse &&
                !repository_->match_wanted_from_me(steamId64, wanted)) {
                return error_response("Looking-for search failed: " + repository_->last_error());
            }
            std::ostringstream response;
            response << "ok=1\n";
            for (auto& match : matches) {
                match.ownerPresence = effective_presence_locked(match.ownerSteamId, match.ownerLastSeenAt);
                append_match_line(response, "MATCH", match);
            }
            for (auto& match : wanted) {
                match.ownerPresence = effective_presence_locked(match.ownerSteamId, match.ownerLastSeenAt);
                append_match_line(response, "WANTED", match);
            }
            return response.str();
        }
        if (action == "nflist") {
            std::vector<unsigned long long> itemIds;
            if (!repository_->list_no_offers(steamId64, itemIds)) {
                return error_response("Not-for-trade list failed: " + repository_->last_error());
            }
            std::ostringstream response;
            response << "ok=1\n";
            for (const unsigned long long itemId : itemIds) {
                response << "NF\t" << itemId << '\n';
            }
            return response.str();
        }
        if (action == "nfset") {
            std::string error;
            if (!repository_->set_no_offers(steamId64, parse_id_list(line_value(lines, "items")), error)) {
                return error_response(error);
            }
            return "ok=1\n";
        }

        if (action == "taccept" || action == "tcancel") {
            const unsigned long long tradeId =
                std::strtoull(line_value(lines, "trade").c_str(), nullptr, 10);
            std::string error;
            const bool ok = action == "taccept"
                ? repository_->accept_trade(tradeId, steamId64, error)
                : repository_->cancel_trade(tradeId, steamId64, error);
            if (!ok) {
                return error_response(error);
            }
            int version = 0;
            repository_->get_inventory_version(steamId64, version);
            return "ok=1\nversion=" + std::to_string(version) + "\n";
        }

        if (action == "tlist") {
            // Trades overhaul: flip anything that has expired BEFORE the
            // signature is computed. The signature sums statuses, so a flip
            // is exactly what makes a launcher holding the old list refetch.
            int flipped = 0;
            static_cast<void>(repository_->expire_due_trades(std::time(nullptr), flipped));
            // M28: the launcher sends the signature of the list it holds;
            // an unchanged list is answered in one statement and no bytes.
            std::string signature;
            const std::string theirSignature = line_value(lines, "sig");
            if (repository_->trade_list_signature(steamId64, signature) && !theirSignature.empty() &&
                theirSignature == signature) {
                return "ok=1\nunchanged=1\nsig=" + signature + "\n";
            }
            std::vector<TradeRow> trades;
            std::vector<TradeItemRow> tradeItems;
            if (!repository_->list_trades(steamId64, trades, tradeItems)) {
                return error_response("Trade list failed: " + repository_->last_error());
            }
            std::ostringstream response;
            response << "ok=1\n";
            if (!signature.empty()) {
                response << "sig=" << signature << '\n';
            }
            for (const auto& trade : trades) {
                append_trade_line(response, trade);
            }
            for (const auto& entry : tradeItems) {
                append_trade_item_line(response, entry);
            }
            return response.str();
        }

        return error_response("Unknown action.");
}

#endif

}  // namespace cs
