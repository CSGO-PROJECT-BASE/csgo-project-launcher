#pragma once
// ---------------------------------------------------------------------------
// The fixed uids of a cup's prize cases (25 Dec 2026): the Supporter extra
// cases ("cx...") and, since review round 2, the normal prize cases ("cc...").
//
// One stem per cup and receiver ("<place>:<steam id>"), the same on every try,
// so the cases are given once (inventory_manager_cases_once.cpp adds "-<n>").
// "cx" and 16 hex digits of an FNV-1a hash of "cupx:<cup id>:<key>" (the normal
// cases: "cc" and "cupc:..."): 18
// characters, inside item_instances.client_uid's 32 with the "-<n>". The 5v5
// and 2v2 cups have their own id ranges (the 2v2 from 1,000,000), so a cup id
// is never shared.
// ---------------------------------------------------------------------------

#include <cstdint>
#include <cstdio>
#include <string>

namespace cs {
namespace cup_extras {

inline std::string case_uid_stem(unsigned long long cupId, const std::string& key, bool extra = true)
{
    const std::string text = std::string(extra ? "cupx:" : "cupc:") + std::to_string(cupId) + ":" + key;
    std::uint64_t hash = 1469598103934665603ULL;
    for (unsigned char c : text) {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    char out[24];
    std::snprintf(out, sizeof(out), extra ? "cx%016llx" : "cc%016llx", static_cast<unsigned long long>(hash));
    return out;
}

}  // namespace cup_extras
}  // namespace cs
