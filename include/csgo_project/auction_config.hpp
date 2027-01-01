#pragma once
// ---------------------------------------------------------------------------
// Auction house configuration (10 Oct 2026): every dial the auction service
// reads, with its default, bounds and the line the admin card shows. Same
// shape and rules as team_config.hpp -- the values live in `auction_config`
// (key/value), a missing key reads as its default, the service re-reads the
// table per request so a change in the admin panel is live at once.
// ---------------------------------------------------------------------------

#include "csgo_project/team_config.hpp"

namespace cs {
namespace auction_config {

using team_config::KeyDef;
using team_config::Kind;

// clang-format off
inline const KeyDef kKeys[] = {
    {"auction_enabled",               Kind::Bool, "1", 0, 1, "Auction house",
     "Whether players can list and bid. Off: open auctions still settle when they end; nothing new can be listed or bid on."},
    {"auction_tax_percent",           Kind::Int, "15", 0, 50, "Auction house",
     "Taken from every sale, in percent of the final bid. The seller receives the rest."},
    {"auction_pool_percent",          Kind::Int, "5", 0, 50, "Auction house",
     "Part of the tax that goes to the Major prize pool, in percent of the final bid. The remainder of the tax is split evenly between the admins."},
    {"auction_durations_minutes",     Kind::Text, "5,10,30,60,180,480,1440,10080", 0, 0, "Auction house",
     "The lengths a seller may choose, in minutes (5 min ... 1 week)."},
    {"auction_min_start_cents",       Kind::Int, "1", 1, 100000000, "Auction house",
     "Lowest starting price, in US cents."},
    {"auction_max_start_cents",       Kind::Int, "100000000", 1, 1000000000, "Auction house",
     "Highest starting price, in US cents."},
    {"auction_min_increment_percent", Kind::Int, "5", 0, 100, "Auction house",
     "A new bid must beat the current one by at least this percent..."},
    {"auction_min_increment_cents",   Kind::Int, "1", 1, 100000000, "Auction house",
     "...and by at least this many cents, whichever is more."},
    {"auction_max_open_per_player",   Kind::Int, "50", 1, 500, "Auction house",
     "Open listings one player may have at once."},
    {"auction_snipe_window_s",        Kind::Int, "30", 0, 3600, "Auction house",
     "A bid inside the last N seconds extends the auction (0 = never)."},
    {"auction_snipe_extend_s",        Kind::Int, "30", 1, 3600, "Auction house",
     "How many seconds such a bid adds."},
    {"auction_snipe_max_extensions",  Kind::Int, "60", 0, 1000, "Auction house",
     "Most extensions one auction gets (0 = unlimited)."},
    {"auction_won_trade_lock_days",   Kind::Int, "0", 0, 30, "Auction house",
     "Trade lock on an item won at auction, in days (0 = none)."},

    // Quick sell (10 Oct 2026): selling a skin straight back for wallet
    // money. The maths is in quick_sell.hpp; these are its dials.
    {"quicksell_enabled",             Kind::Bool, "1", 0, 1, "Quick sell",
     "Whether players can quick sell skins and stickers for wallet money."},
    {"quicksell_stickers_enabled",    Kind::Bool, "1", 0, 1, "Quick sell",
     "Whether stickers can be quick sold as well as skins (a sticker on its own, not one stuck on a skin). They get the same rates as skins. Turn off to keep quick sell to skins only."},
    {"quicksell_cases_enabled",       Kind::Bool, "1", 0, 1, "Quick sell",
     "Whether cases can be quick sold as well as skins (6 Dec 2026). They get the same rates as skins. Turn off to keep cases out of quick sell."},
    {"quicksell_max_percent",         Kind::Int, "33", 1, 100, "Quick sell",
     "The most a quick sell ever pays, in percent of the item's price sheet value. Cheap items get this when the player has not quick sold lately."},
    {"quicksell_min_percent",         Kind::Int, "15", 0, 100, "Quick sell",
     "The least a quick sell ever pays, in percent. The dearest items always get this, and heavy quick selling wears every rate down to it."},
    {"quicksell_full_rate_up_to_cents", Kind::Int, "125", 1, 1000000000, "Quick sell",
     "Items worth this or less (US cents) get the top rate. 125 cents is 1 pound."},
    {"quicksell_floor_from_cents",    Kind::Int, "1250000", 2, 1000000000, "Quick sell",
     "Items worth this or more (US cents) get the lowest rate. 1,250,000 cents is 10,000 pounds. In between, the rate falls the dearer the item is."},
    {"quicksell_sales_to_floor",      Kind::Int, "50", 1, 100000, "Quick sell",
     "How many quick sells inside the recovery time wear a player's rate all the way down to the lowest rate. Each one wears it down a little."},
    {"quicksell_recovery_days",       Kind::Int, "7", 1, 60, "Quick sell",
     "How long each quick sell takes to stop counting. A player who stops quick selling is back to the full rate after this many days."},
    {"quicksell_full_weight_cents",   Kind::Int, "625", 1, 1000000000, "Quick sell",
     "An item worth this or more (US cents) counts as one whole sale towards wearing the rate down; a cheaper one counts as part of one. 625 cents is 5 pounds."},
    {"quicksell_pool_percent",        Kind::Int, "3", 0, 50, "Quick sell",
     "Of the money every quick sell pays out, this percent is added to the Major prize pool on top. The player's money is not cut."},
    {"quicksell_max_items",           Kind::Int, "100", 1, 500, "Quick sell",
     "Most items (skins, stickers and cases) in one quick sell. Quick selling down to the inventory limit sells in larger parts and ignores this."},
};
// clang-format on

inline const KeyDef* find(const std::string& key)
{
    for (const KeyDef& def : kKeys) {
        if (key == def.key) {
            return &def;
        }
    }
    return nullptr;
}

}  // namespace auction_config
}  // namespace cs
