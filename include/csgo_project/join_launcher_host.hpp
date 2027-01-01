#pragma once
// ---------------------------------------------------------------------------
// Join in the launcher, no code (27 Dec 2026): the host's service actions
// join_apply, join_state and join_answer. Answered OUTSIDE the host lock,
// because they wait for the Discord bot (join_launcher_host.cpp).
// Rules and format: join_launcher_rules.hpp.
// ---------------------------------------------------------------------------

#include <string>

namespace cs {
class AppHost;
namespace join_launcher_host {

// True for the three actions this file answers.
bool handles(const std::string& action);

/**
 * Answers service lines:
 *   ok=1
 *   result=state | off | proof | banned | player | down | too_young | missing_answers | no_question | too_soon | wait | closed
 *   state=<encoded JSON for the screen> (with result=state)
 *   again=<seconds until the launcher asks again> (with result=state and result=wait)
 *   closed: signing up is switched off at the Discord bot for now
 *   ontheway=1 (a form the Discord bot has not taken yet)
 * A failed sender check other than these words answers ok=0 with the sentence.
 */
std::string handle_service_request(AppHost& host, const std::string& action, const std::string& body);

}  // namespace join_launcher_host
}  // namespace cs
