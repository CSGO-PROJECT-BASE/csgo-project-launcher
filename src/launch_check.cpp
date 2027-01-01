// Whether this PC can start the game at all, asked before a search. What other
// files may use from here is listed in launch_check.hpp.

#include "csgo_project/launch_check.hpp"

#include "csgo_project/client_state.hpp"
#include "csgo_project/game_launch.hpp"

#include <mutex>

namespace cs {
namespace launch_check {

namespace {

std::mutex g_mutex;
std::string g_code;

}  // namespace

Problem look(std::size_t gameItems)
{
    // Read from disk every time, so a file put back a moment ago counts.
    std::string message;
    if (!game_path_ready_for_launch(GameLaunchSettings::load(), message)) {
        return {"game_missing", message};
    }
    if (gameItems > kGameItemLimit) {
        return {"too_many_items", game_item_limit_refusal(gameItems)};
    }
    return {};
}

void remember(const std::string& code)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    g_code = code;
}

std::string remembered()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_code;
}

}  // namespace launch_check
}  // namespace cs
