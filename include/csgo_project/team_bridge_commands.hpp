#pragma once
// The team-mode bridge commands ("team/..." for every build, "admin/team-..."
// for the admin build). Registered from register_bridge_commands so the
// dispatcher's command list -- which the page checks against its contract --
// includes them; kept in their own translation unit because
// bridge_commands.cpp is eight thousand lines and every one of these is a
// pass-through to TeamClient.

namespace cs {

class AppHost;
class BridgeDispatcher;

void register_team_bridge_commands(BridgeDispatcher& dispatcher, AppHost& host, bool adminBuild);

}  // namespace cs
