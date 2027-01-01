#pragma once
// ---------------------------------------------------------------------------
// DuelClient (2 Nov 2026): the launcher's way of calling the honour duels, the
// AuctionClient's shape exactly. On the machine that IS the host it calls
// DuelService::handle directly; everywhere else it POSTs /v1/duel/{action}
// with the identity envelope the inventory service established.
// ---------------------------------------------------------------------------

#include "csgo_project/json.hpp"

#include <string>

namespace cs {

class AppHost;

class DuelClient {
public:
    explicit DuelClient(AppHost& host) : host_(host) {}

    struct Reply {
        bool ok = false;
        int status = 0;         // HTTP status (200/404), 0 = transport failure
        std::string error;
        json::Value result;
    };

    Reply call(const std::string& action, const json::Value& params);

private:
    AppHost& host_;
};

}  // namespace cs
