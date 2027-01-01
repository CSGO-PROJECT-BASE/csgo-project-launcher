// ---------------------------------------------------------------------------
// Whether an admin's sign-in was proved through Steam. See admin_proof.hpp.
// ---------------------------------------------------------------------------

#include "csgo_project/admin_proof.hpp"

#include "csgo_project/account_claim_rules.hpp"
#include "csgo_project/database_manager.hpp"

#include <atomic>
#include <cstdlib>
#include <vector>

namespace cs {
namespace admin_proof {

namespace {
std::atomic<bool> isRequired{true};
}  // namespace

void set_required(bool required)
{
    isRequired.store(required);
}

bool required()
{
    return isRequired.load();
}

// Whether this account's sign-in of this moment gives admin rights. False when
// the database could not answer, and then provedOut is false too.
bool proved(DatabaseManager& database, unsigned long long steamId, bool& provedOut)
{
    provedOut = false;
    if (!required()) {
        provedOut = true;
        return true;
    }
    std::vector<DbRow> rows;
    if (!database.query("SELECT s.proof, s.proved_at FROM sign_in_proofs s JOIN players p ON p.steam_id = s.steam_id"
                        " WHERE s.steam_id = ? AND p.auth_token <> '' AND s.token_hash = SHA2(p.auth_token, 256)",
                        {steamId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        const DbRow& row = rows.front();
        provedOut = account_claim::gives_admin_rights(row.columns[0].value_or(""),
                                                      std::strtoll(row.columns[1].value_or("0").c_str(), nullptr, 10),
                                                      static_cast<long long>(std::time(nullptr)));
    }
    return true;
}

bool remember(DatabaseManager& database, unsigned long long steamId, const std::string& proof, std::time_t now)
{
    return database.execute("REPLACE INTO sign_in_proofs (steam_id, token_hash, proof, proved_at)"
                            " SELECT steam_id, SHA2(auth_token, 256), ?, ? FROM players"
                            " WHERE steam_id = ? AND auth_token <> ''",
                            {proof, static_cast<long long>(now), steamId});
}

}  // namespace admin_proof
}  // namespace cs
