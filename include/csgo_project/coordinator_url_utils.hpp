// Takes a host address apart into name, port and path.

#pragma once

#include <cstdint>
#include <string>

namespace cs {

struct CoordinatorUrlParseResult {
    std::string host;
    std::uint16_t port = 0;
    bool secure = false;
};

bool try_parse_coordinator_url(const std::string& coordinatorUrl,
                               CoordinatorUrlParseResult& parsed,
                               std::string& errorMessage);

}  // namespace cs
