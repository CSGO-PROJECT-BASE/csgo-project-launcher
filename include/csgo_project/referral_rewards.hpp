#pragma once
// ---------------------------------------------------------------------------
// Rewards for friend codes and creator codes (decided by the owner, 20 Dec 2026).
//
// When a new player who typed a code has finished five matches (5v5 and
// Wingman only), they and the player whose code it was each get 5 cheap, 3
// medium and 1 expensive case, at once. For a creator code the creator also
// gets $100 of wallet money. Once for each new player, with no monthly limit.
//
// NOTHING IS PAID TWICE. The whole reward is written down first, in one
// database transaction: which cases, for whom, and the one-time id each case
// and the money will carry. Only then is it handed out, and every step can be
// repeated: a case whose id already exists is not made again, and the wallet
// refuses a second payment with the same id. A host that stops in the middle
// carries on from what was written (tools/referral_rewards_tests.cpp stops it
// at every single step).
//
// FAKE ACCOUNTS, looked at when the fifth match ends:
//   * The new player's PC was ever used by the player who invited them: nobody
//     is paid.
//   * That PC already earned somebody a reward: nobody is paid.
//   * Either player is banned: it waits until the ban is over.
//   * The new player's PC is not known yet: it waits and staff are told.
//   * Only half of the PC's code matches (Windows put on again, for example):
//     paid, and staff are told.
//   * From the 10th paid player of one inviter in 30 days: paid, and staff are
//     told each time.
//   * Banned for cheating within 30 days of the reward: cases nobody opened
//     yet are taken back from both. If staff lift that ban, they come back.
//
// This file is plain logic. The SQL is in inventory_repository_referrals.cpp
// and the handing out in inventory_manager_referrals.cpp.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace cs {
namespace referral {

struct Settings {
    int cheap = 5;
    int medium = 3;
    int expensive = 1;
    long long creatorCents = 10000;  // wallet money is US cents
    int alertFrom = 10;              // staff are told from this many in 30 days
    int takeBackDays = 30;           // 0 = cases are never taken back

    int cases() const { return cheap + medium + expensive; }
};

inline Settings sane(Settings s)
{
    s.cheap = std::clamp(s.cheap, 0, 20);
    s.medium = std::clamp(s.medium, 0, 20);
    s.expensive = std::clamp(s.expensive, 0, 20);
    s.creatorCents = std::clamp(s.creatorCents, 0LL, 100000LL);
    s.alertFrom = std::clamp(s.alertFrom, 1, 1000);
    s.takeBackDays = std::clamp(s.takeBackDays, 0, 365);
    return s;
}

/** As "name=value;" pieces, the way host_settings keeps it. */
inline std::string settings_text(const Settings& s)
{
    std::ostringstream out;
    out << "cheap=" << s.cheap << ";medium=" << s.medium << ";expensive=" << s.expensive
        << ";creatorCents=" << s.creatorCents << ";alertFrom=" << s.alertFrom << ";takeBackDays=" << s.takeBackDays
        << ';';
    return out.str();
}

/** Anything missing or unreadable keeps its value from `base`. */
inline Settings settings_from_text(const std::string& text, Settings base = Settings{})
{
    std::istringstream in(text);
    std::string piece;
    while (std::getline(in, piece, ';')) {
        const std::size_t at = piece.find('=');
        if (at == std::string::npos) {
            continue;
        }
        const std::string name = piece.substr(0, at);
        const std::string value = piece.substr(at + 1);
        char* end = nullptr;
        const long long number = std::strtoll(value.c_str(), &end, 10);
        if (value.empty() || end == nullptr || *end != '\0') {
            continue;
        }
        const int small = static_cast<int>(std::clamp(number, -1LL, 1000000LL));
        if (name == "cheap") base.cheap = small;
        else if (name == "medium") base.medium = small;
        else if (name == "expensive") base.expensive = small;
        else if (name == "creatorCents") base.creatorCents = number;
        else if (name == "alertFrom") base.alertFrom = small;
        else if (name == "takeBackDays") base.takeBackDays = small;
    }
    return sane(base);
}

/** One case of one reward. `uid` is the id the item itself will carry. */
enum CaseState : int {
    kWaiting = 0,
    kGiven = 1,
    kAsMoney = 2,  // the inventory is full: paid like any other full inventory
    kTaken = 3,    // taken back after a cheating ban
    kGone = 4,     // opened, sold or traded before it could be taken back
};
struct CaseLine {
    bool joinedSide = false;  // the new player's, or the inviter's
    int position = 0;
    unsigned long long receiver = 0;
    std::string name;
    std::string uid;
    long long itemId = 0;
    int state = kWaiting;
};

struct Reward {
    unsigned long long newSteamId = 0;
    unsigned long long inviterSteamId = 0;
    bool creator = false;
    long long creatorCents = 0;
    std::string moneyRef;  // random: it must not tell the creator who it was for
    bool moneyPaid = false;
    std::vector<CaseLine> cases;
};

/** A new player with five matches whose reward has not been decided. */
struct Due {
    unsigned long long newSteamId = 0;
    unsigned long long inviterSteamId = 0;
    bool creator = false;
    // One side may already hold its case from before 20 Dec 2026.
    bool joinedPaid = false;
    bool invitedPaid = false;
};

/** How many of the PC's two codes (Windows, main board) are known and match. */
struct PcMatch {
    int known = 0;    // codes the new player has
    int inviter = 0;  // of those, codes the inviter was ever seen with
    int earlier = 0;  // of those, the most shared with one earlier rewarded player
};
enum class Pc { NotKnown, Fine, Partly, Inviters, Used };

inline Pc judge_pc(const PcMatch& m)
{
    if (m.known <= 0) {
        return Pc::NotKnown;
    }
    // Both codes, or the only one there is (cheap boards have no code).
    const int whole = std::min(2, m.known);
    if (m.inviter >= whole) {
        return Pc::Inviters;
    }
    if (m.earlier >= whole) {
        return Pc::Used;
    }
    return m.inviter > 0 || m.earlier > 0 ? Pc::Partly : Pc::Fine;
}

/** Everything the rules need done. Each call answers false when it failed. */
class Store {
public:
    virtual ~Store() = default;
    virtual bool due(unsigned long long steamId, std::vector<Due>& out) = 0;
    virtual bool pc_match(const Due& due, PcMatch& out) = 0;
    /** The cases of a price band; false when they can not be known yet. */
    virtual bool band_cases(const std::string& band, std::vector<std::string>& out) = 0;
    virtual std::size_t random_below(std::size_t count) = 0;
    virtual std::string new_uid() = 0;
    /** Writes the decision and the whole plan in one go. firstOut is false
        when this new player was decided before: then nothing was written. */
    virtual bool decide(const Reward& reward, const std::string& refusedWhy, long long now, bool& firstOut) = 0;
    /** Decided rewards that are not handed out completely. */
    virtual bool open_rewards(unsigned long long steamId, std::vector<Reward>& out) = 0;
    /** Hands out the waiting cases of one player, and is safe to repeat. */
    virtual bool give_cases(unsigned long long newSteamId, std::vector<CaseLine>& waiting) = 0;
    virtual bool pay_money(const Reward& reward) = 0;
    virtual bool finish(const Reward& reward, long long now) = 0;
    /** Other rewards of the same inviter paid in the last 30 days. */
    virtual bool others_paid_in_30_days(const Reward& reward, long long now, int& out) = 0;
    /** One staff message for each ref, however often it is asked. */
    virtual bool tell_staff(const std::string& ref, const std::string& kind, const Due& due, int count,
                            long long now) = 0;
    /** Rewards whose new player is banned for cheating and has cases left to take. */
    virtual bool to_take_back(long long now, int days, std::vector<Reward>& out) = 0;
    /** kTaken, kGone, or kGiven to try again later (it is in a trade). */
    virtual bool take_case(const Reward& reward, const CaseLine& line, int& stateOut) = 0;
    virtual bool take_back_done(unsigned long long newSteamId, long long now) = 0;
    /** Taken cases whose ban staff lifted wait to be given again. */
    virtual bool restore_after_lifted_bans() = 0;
};

/** Hands out everything written down in one reward. */
inline bool pay(Store& store, Reward& reward, const Settings& settings, long long now)
{
    for (const bool joinedSide : {true, false}) {
        std::vector<CaseLine> waiting;
        for (const CaseLine& line : reward.cases) {
            if (line.joinedSide == joinedSide && (line.state == kWaiting || line.state == kAsMoney)) {
                waiting.push_back(line);
            }
        }
        if (!waiting.empty() && !store.give_cases(reward.newSteamId, waiting)) {
            return false;
        }
    }
    if (reward.creatorCents > 0 && !reward.moneyPaid && !store.pay_money(reward)) {
        return false;
    }
    // The message comes before the mark: a stop in between repeats it, and a
    // repeated message is the same message.
    int paid = 0;
    if (!store.others_paid_in_30_days(reward, now, paid)) {
        return false;
    }
    if (paid + 1 >= settings.alertFrom) {
        Due about;
        about.newSteamId = reward.newSteamId;
        about.inviterSteamId = reward.inviterSteamId;
        about.creator = reward.creator;
        if (!store.tell_staff("many:" + std::to_string(reward.newSteamId), "many", about, paid + 1, now)) {
            return false;
        }
    }
    return store.finish(reward, now);
}

/**
 * Pays everything that is due for one player (0 = everybody): first what a
 * stopped host left half done, then new ones. Safe to call at any time.
 */
inline void pay_due(Store& store, const Settings& settings, unsigned long long steamId, long long now)
{
    std::vector<Reward> open;
    if (store.open_rewards(steamId, open)) {
        for (Reward& reward : open) {
            pay(store, reward, settings, now);
        }
    }

    std::vector<Due> dues;
    if (!store.due(steamId, dues)) {
        return;
    }
    for (const Due& due : dues) {
        PcMatch match;
        if (!store.pc_match(due, match)) {
            continue;
        }
        const Pc pc = judge_pc(match);
        const std::string who = std::to_string(due.newSteamId);
        if (pc == Pc::NotKnown) {
            store.tell_staff("no_pc:" + who, "no_pc", due, 0, now);
            continue;
        }
        Reward reward;
        reward.newSteamId = due.newSteamId;
        reward.inviterSteamId = due.inviterSteamId;
        reward.creator = due.creator;
        reward.moneyRef = store.new_uid();
        std::string refusedWhy = pc == Pc::Inviters ? "inviter_pc" : pc == Pc::Used ? "used_pc" : "";
        if (refusedWhy.empty()) {
            reward.creatorCents = due.creator && !due.invitedPaid ? settings.creatorCents : 0;
            bool ready = true;
            const std::pair<const char*, int> bands[] = {
                {"cheap", settings.cheap}, {"medium", settings.medium}, {"expensive", settings.expensive}};
            for (const bool joinedSide : {true, false}) {
                if (joinedSide ? due.joinedPaid : due.invitedPaid) {
                    continue;
                }
                int position = 0;
                for (const auto& [band, count] : bands) {
                    if (count <= 0) {
                        continue;
                    }
                    std::vector<std::string> names;
                    if (!store.band_cases(band, names) || names.empty()) {
                        ready = false;  // nothing is decided: it is tried again
                        break;
                    }
                    for (int i = 0; i < count; ++i) {
                        CaseLine line;
                        line.joinedSide = joinedSide;
                        line.position = position++;
                        line.receiver = joinedSide ? due.newSteamId : due.inviterSteamId;
                        line.name = names[store.random_below(names.size())];
                        line.uid = store.new_uid();
                        reward.cases.push_back(std::move(line));
                    }
                }
            }
            if (!ready) {
                continue;
            }
        }
        // Told before it is written down, so a stop in between can not lose it.
        if (pc != Pc::Fine &&
            !store.tell_staff((refusedWhy.empty() ? "part_pc:" : "refused:") + who,
                              refusedWhy.empty() ? "part_pc" : refusedWhy, due, 0, now)) {
            continue;
        }
        bool first = false;
        if (!store.decide(reward, refusedWhy, now, first) || !first || !refusedWhy.empty()) {
            continue;
        }
        pay(store, reward, settings, now);
    }
}

/** Cheating bans: unopened cases go, and come back when staff lift the ban. */
inline void take_back(Store& store, const Settings& settings, long long now)
{
    store.restore_after_lifted_bans();
    if (settings.takeBackDays <= 0) {
        return;
    }
    std::vector<Reward> rewards;
    if (!store.to_take_back(now, settings.takeBackDays, rewards)) {
        return;
    }
    for (const Reward& reward : rewards) {
        bool done = true;
        for (const CaseLine& line : reward.cases) {
            if (line.state != kGiven) {
                continue;
            }
            int state = kGiven;
            if (!store.take_case(reward, line, state) || state == kGiven) {
                done = false;
            }
        }
        if (done) {
            store.take_back_done(reward.newSteamId, now);
        }
    }
}

}  // namespace referral
}  // namespace cs
