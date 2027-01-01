// Which host address and port are used.

#pragma once

#include <string>
#include <vector>

namespace cs {

struct CoordinatorSettings {
    std::string coordinatorUrl = "http://127.0.0.1:3100";
    // When true the coordinator listens on every network address (0.0.0.0)
    // on coordinatorUrl's port, whatever host coordinatorUrl names. Set for a
    // community host started without --coordinator-url (see main.cpp), so
    // other machines can reach it while it still talks to itself on
    // 127.0.0.1.
    bool listenOnAllAddresses = false;
    // Optional Steam Web API key used to resolve player avatars via
    // https://api.steampowered.com/ISteamUser/GetPlayerSummaries/v2/
    // Leave empty to skip WebAPI requests.
    std::string steamWebApiKey;

    int appId = 730;
    int depotClient = 0;
    int depotServer = 0;
    int depotWindows = 0;
    int depotLinux = 0;
    int depotCommon = 0;

    long long manifestClient = 0;
    long long manifestServer = 0;
    long long manifestWindows = 0;
    long long manifestLinux = 0;
    long long manifestCommon = 0;

    int requiredAppIdVersion = 0;
    int requiredAppIdVersion2 = 0;
    int priceSheetVersion = 0;
    std::string releaseDate;
};

CoordinatorSettings resolve_coordinator_settings(const std::vector<std::string>& args);

}  // namespace cs
