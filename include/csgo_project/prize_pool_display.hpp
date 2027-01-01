#pragma once
// ---------------------------------------------------------------------------
// The prize pool figure shown on pages (19 Dec 2026).
//
// The balance is the sum of prize_pool_ledger, 1.8 million rows on the live
// host, and every launcher on the Auctions or Major page asks for it each
// time the pool moves. So the settled part of the ledger is added up once
// every ten minutes and kept, and each answer adds the entries after it,
// read fresh along the primary key.
//
// The figure is therefore exact for anything ADDED to the ledger, the moment
// it is committed: sales, payouts, refunds, admin changes, a repeated ref
// (which adds no row). Nothing is written anywhere, so a crash or a roll-back
// leaves nothing to go wrong. An OLD entry changed or deleted straight in the
// database shows up at the next count, ten minutes at most.
//
// Never for paying money out or for checking what the pool holds: those use
// AuctionRepository::prize_pool_balance, which always adds up every row.
//
// No database in here, so the test can check it against the full sum.
// ---------------------------------------------------------------------------

#include <atomic>
#include <mutex>

namespace cs {

class PrizePoolDisplay {
public:
    static constexpr long long kRecountSeconds = 600;
    // An entry gets its number when it is written but is only seen once its
    // sale commits, so a lower number can appear after a higher one. Entries
    // this old have all been committed or thrown away.
    static constexpr long long kSettledSeconds = 120;

    /**
     * `ledger` reads the database:
     *   bool settled_entry(long long createdUpTo, unsigned long long& entryOut)  0 when there is none
     *   bool sum_up_to(unsigned long long entry, long long& centsOut)
     *   bool sum_after(unsigned long long entry, long long& centsOut)
     * False when a read failed.
     */
    template <typename Ledger>
    bool read(Ledger&& ledger, long long now, long long& centsOut)
    {
        centsOut = 0;
        unsigned long long entry = 0;
        long long settled = 0;
        const unsigned long long failuresBefore = failures_.load();
        {
            // Held while counting, so launchers asking at the same moment
            // wait for one count instead of each making their own.
            std::lock_guard<std::mutex> lock(mutex_);
            if (!counted_ || now - countedAt_ >= kRecountSeconds || now < countedAt_) {
                // The count this one was waiting for failed. Trying again
                // would only keep everybody behind it waiting too.
                if (failures_.load() != failuresBefore) {
                    return false;
                }
                unsigned long long newEntry = 0;
                long long newSettled = 0;
                if (!ledger.settled_entry(now - kSettledSeconds, newEntry) ||
                    !ledger.sum_up_to(newEntry, newSettled)) {
                    failures_.fetch_add(1);
                    return false;
                }
                entry_ = newEntry;
                settledCents_ = newSettled;
                countedAt_ = now;
                counted_ = true;
            }
            entry = entry_;
            settled = settledCents_;
        }
        long long added = 0;
        if (!ledger.sum_after(entry, added)) {
            return false;
        }
        centsOut = settled + added;
        return true;
    }

    /** Count everything again at the next read. */
    void forget()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        counted_ = false;
    }

private:
    std::mutex mutex_;  // leaf: only the ledger reads happen under it
    std::atomic<unsigned long long> failures_{0};  // counts that failed
    bool counted_ = false;
    unsigned long long entry_ = 0;
    long long settledCents_ = 0;
    long long countedAt_ = 0;
};

}  // namespace cs
