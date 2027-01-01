// ---------------------------------------------------------------------------
// Wallet balances and every change to them.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

namespace cs {

// Wallet credits are tied to the Steam id (players.wallet_credits). The wallet,
// in US cents (players.wallet_balance_cents). -1 out means "no row for this
// player", which is not the same as a zero balance.
bool InventoryRepository::get_wallet_balance_cents(unsigned long long steamId64, long long& centsOut)
{
    centsOut = -1;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT wallet_balance_cents FROM players WHERE steam_id = ?", {steamId64},
                         rows)) {
        return false;
    }
    if (!rows.empty()) {
        centsOut = to_ll(rows.front().columns[0]);
    }
    return true;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool InventoryRepository::set_wallet_balance_cents(unsigned long long steamId64, long long cents)
{
    // D4: the service forwards the client's number verbatim, so this is a
    // trust boundary — clamp to a sane range until wallet writes become
    // host-computed deltas.
    //
    // The ceiling is kMaxWalletCents ($1,000,000,000 since 6 Dec 2026). It
    // is not a considered economic limit, it is a guard against a client
    // sending nonsense.
    const long long clamped = std::clamp(cents, 0LL, kMaxWalletCents);
    return database_.execute("UPDATE players SET wallet_balance_cents = ? WHERE steam_id = ?",
                             {clamped, steamId64});
}

// ---------------------------------------------------------------------------
// Wallet ledger
// ---------------------------------------------------------------------------

// Moves money, once, and writes down why. `refKey` IS the idempotency guarantee:
// it goes into wallet_ledger's UNIQUE column inside the same transaction as the
// balance change, so a second call carrying the same key is refused by the
// database rather than by a flag somebody remembered to check.
bool InventoryRepository::credit_wallet_cents(unsigned long long steamId64, long long deltaCents,
                                              const std::string& reason, const std::string& refKey,
                                              unsigned long long actorSteamId,
                                              const std::string& note, long long& balanceAfterOut,
                                              bool& alreadyAppliedOut, std::string& errorOut)
{
    balanceAfterOut = -1;
    alreadyAppliedOut = false;
    errorOut.clear();
    if (steamId64 == 0) {
        errorOut = "No player to credit.";
        return false;
    }
    if (refKey.empty() || refKey.size() > 64) {
        errorOut = "A wallet credit needs an idempotency key.";
        return false;
    }
    if (deltaCents <= 0) {
        // This method credits. A debit needs its own path with its own
        // overdraft rule, and quietly accepting a negative here would give one
        // to every caller that mistyped a sign.
        errorOut = "A wallet credit must be a positive amount.";
        return false;
    }

    if (!database_.begin_transaction()) {
        errorOut = database_.last_error();
        return false;
    }
    const auto fail = [this, &errorOut] {
        if (errorOut.empty()) {
            errorOut = database_.last_error();
        }
        database_.rollback();
        return false;
    };

    // The key first, INSIDE the transaction. Winning this insert is what earns
    // the right to move the balance; losing it means somebody already did.
    // Doing it in this order is what makes the guarantee the database's rather
    // than this function's.
    if (!database_.execute(
            "INSERT IGNORE INTO wallet_ledger"
            " (steam_id, delta_cents, balance_after, reason, ref_key, actor_steam_id, note, created_at)"
            " VALUES (?,?,?,?,?,?,?,?)",
            {steamId64, deltaCents, 0LL, cut_utf8_bytes(reason, 32), refKey,
             actorSteamId, cut_utf8_bytes(note, 255),
             static_cast<long long>(std::time(nullptr))})) {
        return fail();
    }
    if (database_.affected_rows() == 0) {
        // Already applied. This is a SUCCESS: the caller asked for the money to
        // be there once, and it is. Reporting it as a failure would make every
        // retried rollover look broken.
        database_.rollback();
        alreadyAppliedOut = true;
        std::vector<DbRow> balanceRows;
        if (database_.query("SELECT wallet_balance_cents FROM players WHERE steam_id=?",
                            {steamId64}, balanceRows) && !balanceRows.empty()) {
            balanceAfterOut = to_ll(balanceRows.front().columns[0]);
        }
        return true;
    }
    const unsigned long long entryId = database_.last_insert_id();

    // The balance is read FOR UPDATE and written in the same transaction, so
    // two credits arriving at once cannot both read the same starting figure
    // and write the same total. set_wallet_balance_cents cannot do this and
    // never will -- it carries a whole balance rather than a delta, which is a
    // last-writer-wins operation by construction.
    std::vector<DbRow> rows;
    if (!database_.query("SELECT wallet_balance_cents FROM players WHERE steam_id=? FOR UPDATE",
                         {steamId64}, rows)) {
        return fail();
    }
    if (rows.empty()) {
        errorOut = "That player is not registered on this backend.";
        return fail();
    }
    const long long before = to_ll(rows.front().columns[0]);
    // The same ceiling set_wallet_balance_cents clamps to, applied to the
    // RESULT rather than to the delta: a credit may not be the thing that
    // takes an account past the guard rail.
    // A credit never LOWERS a balance: before 6 Dec 2026 a balance already
    // over the ceiling (from quick sells) was cut back to it by any credit,
    // even a 2 cent mission reward.
    const long long after = (deltaCents > 0 && before > kMaxWalletCents - deltaCents)
                                ? std::max(before, kMaxWalletCents)
                                : before + deltaCents;
    if (!database_.execute("UPDATE players SET wallet_balance_cents=? WHERE steam_id=?",
                           {after, steamId64})) {
        return fail();
    }
    if (!database_.execute("UPDATE wallet_ledger SET balance_after=? WHERE entry_id=?",
                           {after, entryId})) {
        return fail();
    }
    if (!database_.commit()) {
        errorOut = database_.last_error();
        return false;
    }
    balanceAfterOut = after;
    return true;
}

}  // namespace cs
