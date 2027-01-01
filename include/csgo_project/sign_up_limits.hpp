#pragma once

// How many sign-ins one internet address may start. Generous, because whole
// households, schools and mobile networks share one address.

#include "csgo_project/account_claim_rules.hpp"

#include <cstddef>

namespace cs {
namespace sign_up_limits {

constexpr long long kSteamWindowSeconds = 10 * 60;
constexpr int kLauncherSignIns = 1000;
// Sign-ins somebody started and did not finish, all together.
constexpr std::size_t kUnfinishedSignIns = 20000;

// Questions about a sign-up, in the window account_claim::Limits keeps.
constexpr int kQuestions = 20000;
constexpr int kQuestionsEach = 90;

inline account_claim::Limits question_limits()
{
    return account_claim::Limits(kQuestions, kQuestionsEach, kQuestionsEach);
}

}  // namespace sign_up_limits
}  // namespace cs
