#pragma once
// ---------------------------------------------------------------------------
// TeamClient: the launcher's way of calling the team service.
//
// One method. On the machine that IS the host it calls TeamService::handle
// directly (the same object the HTTP route reaches); on every other launcher
// it POSTs /v1/team/{action} to the community host with the identity header
// the inventory service already established (shared api token, steam id,
// per-player identity token). Either way the bridge command on top sees a
// parsed JSON object and does not know which it got.
//
// The 404 is the release gate (TeamService): a gated caller, or a host too
// old to serve the route, both come back as `status == 404`, and the bridge
// turns that into "team mode is not available" rather than an error.
// ---------------------------------------------------------------------------

#include "csgo_project/json.hpp"

#include <string>

namespace cs {

class AppHost;

class TeamClient {
public:
    explicit TeamClient(AppHost& host) : host_(host) {}

    struct Reply {
        bool ok = false;        // the host answered {"ok":true}
        int status = 0;         // HTTP status (200/404), 0 = transport failure
        std::string error;      // a sentence when !ok
        json::Value result;     // the parsed body when the host answered at all
        bool gated() const { return status == 404; }
    };

    /** `params` becomes the request's "p" object. Never throws. */
    Reply call(const std::string& action, const json::Value& params);

private:
    AppHost& host_;
};

}  // namespace cs
