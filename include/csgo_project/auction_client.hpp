#pragma once
// ---------------------------------------------------------------------------
// AuctionClient (10 Oct 2026): the launcher's way of calling the auction
// service -- TeamClient's shape exactly. On the machine that IS the host it
// calls AuctionService::handle directly; everywhere else it POSTs
// /v1/auction/{action} with the identity envelope the inventory service
// established (shared api token, steam id, per-player identity token).
// ---------------------------------------------------------------------------

#include "csgo_project/json.hpp"

#include <string>

namespace cs {

class AppHost;

class AuctionClient {
public:
    explicit AuctionClient(AppHost& host) : host_(host) {}

    struct Reply {
        bool ok = false;
        int status = 0;         // HTTP status (200/404), 0 = transport failure
        std::string error;
        json::Value result;
        /** A host too old to serve the route. */
        bool unavailable() const { return status == 404; }
    };

    Reply call(const std::string& action, const json::Value& params);

private:
    AppHost& host_;
};

}  // namespace cs
