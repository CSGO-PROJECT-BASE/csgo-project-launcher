#pragma once

// ---------------------------------------------------------------------------
// The record of every launcher sign-in the host gave out, and of every try it
// refused (22 Dec 2026). The rules are in account_claim_rules.hpp.
//
//   account_claims   which account, when, how it was proved (none, steam,
//                    staff), what the account was before (new, empty, other),
//                    the install, the launcher version, the address, and
//                    whether it was given or refused.
//
// The address is wiped after keep_address_days; the rest stays, as it is how a
// stolen account is traced.
// ---------------------------------------------------------------------------

#include "csgo_project/account_claim_rules.hpp"

#include <ctime>
#include <string>

namespace cs {

class DatabaseManager;

namespace account_claim {

struct Record {
    unsigned long long steamId = 0;
    std::string proof;    // none | steam | staff
    std::string before;   // new | empty | other
    std::string outcome;  // given | refused
    std::string why;      // a refusal in a few words
    std::string installId;
    std::string launcherVersion;
    std::string address;
    bool admin = false;
};

bool save_record(DatabaseManager& database, const Record& record, std::time_t now, std::string& errorOut);

// The settings last read without a mistake, kept in the database so a lost or
// broken file does not quietly go back to the first step, also after a restart.
bool load_last_good(DatabaseManager& database, Settings& settingsOut, bool& foundOut, std::string& errorOut);
bool save_last_good(DatabaseManager& database, const Settings& settings, std::time_t now, std::string& errorOut);

// Wipes addresses older than keepAddressDays, a batch at a time.
void wipe_old_addresses(DatabaseManager& database, int keepAddressDays, std::time_t now);

}  // namespace account_claim
}  // namespace cs
