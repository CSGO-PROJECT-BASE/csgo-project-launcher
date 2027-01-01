#pragma once
// ---------------------------------------------------------------------------
// CupClient (25 Oct 2026): the launcher's way of calling the Weekly Cup, the
// AuctionClient's shape exactly. On the machine that IS the host it calls
// CupService::handle directly; everywhere else it POSTs /v1/cup/{action}
// with the identity envelope the inventory service established.
// ---------------------------------------------------------------------------

#include "csgo_project/json.hpp"

#include <string>

namespace cs {

class AppHost;

class CupClient {
public:
    explicit CupClient(AppHost& host) : host_(host) {}

    struct Reply {
        bool ok = false;
        int status = 0;         // HTTP status (200/404), 0 = transport failure
        std::string error;
        json::Value result;
    };

    // twoVTwo (24 Dec 2026): the Wednesday 2v2 cup, /v1/cup2/ on the host.
    Reply call(const std::string& action, const json::Value& params, bool twoVTwo = false);

private:
    AppHost& host_;
};

}  // namespace cs
