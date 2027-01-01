#pragma once

// ---------------------------------------------------------------------------
// Who may be given an account's launcher sign-in (22 Dec 2026). Pure rules, no
// database: tools/account_claim_tests.cpp checks them.
//
// WHY. The host knows an account by one secret, players.auth_token. The first
// launcher to ask for an account with no secret used to be given one, and all
// it had to know was the Steam ID, which is public. So after a reset, and for
// an account made by a gift or an admin who had never signed in, anybody could
// take it. Steam was never asked.
//
// NOW a sign-in is given out ("claimed") on one of three proofs:
//   Steam   the player signed in on Steam's own page in the browser on this
//           PC, and Steam told the host which account it was;
//   Staff   for a player who cannot open Steam's website: a moderator said yes
//           to THIS launcher's request, and only that launcher holds the key
//           the request was made with. Never enough for an admin's account;
//   Vps     for an admin while Steam is down: somebody on the host's own PC
//           typed the code THAT launcher shows. Nothing on Discord can.
// A Steam proof also replaces a sign-in that belongs to another launcher, so a
// player with a new PC lets themselves back in without staff.
//
// A launcher whose sign-in still matches is never asked anything.
//
// ADMINS ALWAYS NEED THE STEAM PROOF. Staff can reset an admin's sign-in from
// Discord like anybody's (22 Dec 2026), so this is the only thing in
// front of those accounts. No setting turns it off, an old launcher that cannot
// do it is refused, and while Steam cannot be reached only the VPS can say yes.
//
// ADMIN RIGHTS NEED IT TOO (the owner, 22 Dec 2026, "111 yes"): an account on the
// admin list whose sign-in was not proved through Steam plays as normal and has
// no admin rights, anywhere on the host. See admin_proof.hpp.
//
// AFTER A RESET a proof is always needed, at every step below. Otherwise the
// launcher that was just put out could ask again and be let straight back in.
//
// Who else needs it is steam_proof in csgo_project_account_claim.cfg beside
// the host, read about once a minute:
//   admins     and accounts that were reset. Other claims are written down (at first)
//   existing   every account that is already on the host
//   everyone   and brand new accounts
// ---------------------------------------------------------------------------

#include <cstddef>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <utility>

namespace cs {
namespace account_claim {

enum class Level { Admins, Existing, Everyone };
enum class Proof { None, Steam, Staff, Vps };
enum class Answer {
    SignedIn,    // the launcher already holds this account's sign-in
    Give,        // give this launcher a new one
    NeedProof,   // sign in through Steam first
    OtherOwner,  // another launcher holds it, and there is no proof
};

struct Settings {
    Level level = Level::Admins;
    int keepAddressDays = 30;  // 0: addresses are never written down
    bool adminRightsNeedSteam = true;
};

inline bool operator==(const Settings& a, const Settings& b)
{
    return a.level == b.level && a.keepAddressDays == b.keepAddressDays &&
           a.adminRightsNeedSteam == b.adminRightsNeedSteam;
}

// How long a yes typed on the VPS keeps admin rights without Steam.
constexpr long long kVpsProofSeconds = 24 * 3600;

// Whether a sign-in proved this way, then, still gives admin rights.
inline bool gives_admin_rights(const std::string& proof, long long provedAt, long long now)
{
    return proof == "steam" || (proof == "vps" && now >= provedAt && now - provedAt < kVpsProofSeconds);
}

struct Asked {
    bool exists = false;        // there is a player row
    bool isAdmin = false;
    bool hasSignIn = false;     // the host holds a secret for it
    bool matches = false;       // and this launcher sent that one
    bool grantWaiting = false;  // staff said yes to one launcher, not used yet
    bool wasReset = false;      // it has no sign-in because somebody reset it
    Proof proof = Proof::None;
};

inline Answer decide(Level level, const Asked& asked)
{
    // Before "already signed in": an admin who signs in through Steam once is
    // given a new sign-in, which puts out any copy of the old one.
    if (asked.proof == Proof::Steam || (asked.proof == Proof::Vps && asked.isAdmin)) {
        return Answer::Give;
    }
    if (asked.hasSignIn && asked.matches) {
        return Answer::SignedIn;
    }
    if (asked.hasSignIn) {
        return Answer::OtherOwner;
    }
    if (asked.isAdmin) {
        return Answer::NeedProof;  // before anything a setting or staff can say
    }
    if (asked.proof == Proof::Staff) {
        return Answer::Give;
    }
    // Staff meant one launcher: nobody else slips in before it. And whoever was
    // put out by a reset does not walk back in.
    if (asked.grantWaiting || asked.wasReset) {
        return Answer::NeedProof;
    }
    const bool needed = level == Level::Everyone || (level == Level::Existing && asked.exists);
    return needed ? Answer::NeedProof : Answer::Give;
}

inline const char* level_name(Level level)
{
    return level == Level::Everyone ? "everyone" : level == Level::Existing ? "existing" : "admins";
}

// Reads the file. problemOut says what is wrong with it, or is empty. A file
// with anything wrong in it is not used at all: the host then keeps what it had
// (account_claims.hpp), so a slip never quietly goes back to the first step.
inline Settings parse_settings(const std::string& text, std::string* problemOut = nullptr)
{
    Settings out;
    std::string problem;
    bool levelSeen = false;
    std::istringstream lines(text);
    std::string line;
    const auto trim = [](const std::string& value) {
        const char* blank = " \t\r\n\xEF\xBB\xBF";
        const std::size_t first = value.find_first_not_of(blank);
        return first == std::string::npos ? std::string()
                                          : value.substr(first, value.find_last_not_of(blank) - first + 1);
    };
    while (std::getline(lines, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const std::size_t equals = line.find('=');
        const std::string name = trim(line.substr(0, equals));
        const std::string value = equals == std::string::npos ? std::string() : trim(line.substr(equals + 1));
        bool good = true;
        if (name == "steam_proof") {
            good = !levelSeen && (value == "admins" || value == "existing" || value == "everyone");
            levelSeen = true;
            out.level = value == "existing" ? Level::Existing : value == "everyone" ? Level::Everyone : Level::Admins;
        } else if (name == "admin_rights_need_steam") {
            good = value == "on" || value == "off";
            out.adminRightsNeedSteam = value != "off";
        } else if (name == "keep_address_days") {
            good = !value.empty() && value.size() <= 3 && value.find_first_not_of("0123456789") == std::string::npos;
            if (good) {
                out.keepAddressDays = std::stoi(value);
            }
        } else {
            good = false;
        }
        if (!good && problem.empty()) {
            problem = "the line \"" + line.substr(0, 80) + "\"";
        }
    }
    if (problem.empty() && !levelSeen) {
        problem = "the steam_proof line is missing";
    }
    if (problemOut != nullptr) {
        *problemOut = problem;
    }
    return out;
}

// Writes the settings file with a note above each setting.
inline std::string settings_file(const Settings& settings)
{
    return std::string(
               "# Who has to sign in through Steam before the host gives them an account.\r\n"
               "# Read about once a minute, no restart needed. Players who are already\r\n"
               "# signed in are never asked. Accounts on the admin list, and accounts that\r\n"
               "# were reset, ALWAYS have to, whatever this says.\r\n"
               "#\r\n"
               "#   admins     only them. Every other claim is written down.\r\n"
               "#   existing   and every account already on the host (one made by a gift)\r\n"
               "#   everyone   and brand new accounts\r\n"
               "#\r\n"
               "# Go up one step at a time, and only after the checks in the steps page:\r\n"
               "# new players who can't open Steam have to\r\n"
               "# be able to get in first.\r\n"
               "steam_proof=") + level_name(settings.level) + "\r\n"
           "\r\n"
           "# on: somebody on the admin list has no admin rights until they have signed\r\n"
           "# in through Steam once, in the new admin launcher. They can always play.\r\n"
           "# off opens admin rights to anybody who holds an admin's old sign-in. Steam\r\n"
           "# down? Don't turn this off: use \"Let one admin in while Steam is down\".\r\n"
           "admin_rights_need_steam=" + (settings.adminRightsNeedSteam ? "on" : "off") + "\r\n"
           "\r\n"
           "# How many days the internet address of a claim is kept. 0 = never kept.\r\n"
           "keep_address_days=" + std::to_string(settings.keepAddressDays) + "\r\n"
           "\r\n"
           "# A mistake in this file changes nothing: the host keeps what it had and\r\n"
           "# says so in its log.\r\n";
}

// How often one address, install or account may try without a good Steam proof.
// A good proof is never counted: players in one household
// share an address, and must not lock each other out.
//
// THE ADDRESS IS LOOKED AT FIRST, and one that is over its number is stopped
// there and adds nothing more to the list. Otherwise one PC could fill it with
// made-up installs, and a full list used to turn every new player away. A full
// list never turns anybody away now.
class Limits {
public:
    static constexpr long long kWindowSeconds = 3600;
    static constexpr std::size_t kMost = 30000;

    explicit Limits(int perAddress = 30, int perInstall = 8, int perAccount = 8)
        : perAddress_(perAddress), perInstall_(perInstall), perAccount_(perAccount)
    {
    }

    // Counts one try. False when it is one too many. An empty name is not counted.
    bool allow(const std::string& address, const std::string& install, const std::string& account, long long now)
    {
        if (!one(addresses_, address_key(address), perAddress_, now)) {
            return false;
        }
        const bool b = one(names_, install.empty() ? install : "i:" + install, perInstall_, now);
        const bool c = one(names_, account_key(address, account), perAccount_, now);
        return b && c;
    }

    // Whether the next one would be too many, without counting it.
    bool full(const std::string& address, const std::string& install, const std::string& account, long long now) const
    {
        return at(addresses_, address_key(address), now) >= perAddress_ ||
               (!install.empty() && at(names_, "i:" + install, now) >= perInstall_) ||
               (!account.empty() && at(names_, account_key(address, account), now) >= perAccount_);
    }

    std::size_t size() const { return addresses_.size() + names_.size(); }

    // One home connection has millions of the long addresses; the first half is
    // the connection.
    static std::string address_key(const std::string& address)
    {
        std::size_t at = std::string::npos;
        for (int colons = 0; colons < 4; ++colons) {
            at = address.find(':', at == std::string::npos ? 0 : at + 1);
            if (at == std::string::npos) {
                return address;
            }
        }
        return address.substr(0, at);
    }

private:
    // An account is counted for each address: counted for everybody together, a
    // stranger could use up somebody else's tries.
    static std::string account_key(const std::string& address, const std::string& account)
    {
        return account.empty() ? account : "s:" + account + "@" + address_key(address);
    }

    using Tries = std::map<std::string, std::pair<long long, int>>;

    static int at(const Tries& tries, const std::string& key, long long now)
    {
        const auto found = tries.find(key);
        return key.empty() || found == tries.end() || now - found->second.first >= kWindowSeconds ? 0
                                                                                                   : found->second.second;
    }

    static bool one(Tries& tries, const std::string& key, int most, long long now)
    {
        if (key.empty()) {
            return true;
        }
        if (tries.size() >= kMost && tries.count(key) == 0) {
            for (auto entry = tries.begin(); entry != tries.end();) {
                entry = now - entry->second.first >= kWindowSeconds ? tries.erase(entry) : std::next(entry);
            }
            if (tries.size() >= kMost) {
                tries.clear();  // takes hundreds of addresses at once; players come first
            }
        }
        auto& entry = tries[key];
        if (now - entry.first >= kWindowSeconds) {
            entry = {now, 0};
        }
        if (entry.second <= most) {
            ++entry.second;
        }
        return entry.second <= most;
    }

    int perAddress_;
    int perInstall_;
    int perAccount_;
    Tries addresses_;
    Tries names_;
};

}  // namespace account_claim
}  // namespace cs
