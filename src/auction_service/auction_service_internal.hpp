#pragma once

// ---------------------------------------------------------------------------
// Constants and small helpers shared by auction_service.cpp and the files in
// src/auction_service. Not for anyone else to include.
//
// Split out of auction_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "csgo_project/auction_service.hpp"
#include "csgo_project/secret_compare.hpp"
#include "csgo_project/item_limits.hpp"

#include "csgo_project/auction_config.hpp"
#include "csgo_project/database_settings.hpp"
#include "csgo_project/launcher_log.hpp"
#include "csgo_project/quick_sell.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <set>

namespace cs {
namespace auction_service_detail {

inline unsigned long long id_of(const json::Value& value)
{
    if (value.is_string()) {
        return std::strtoull(value.as_string().c_str(), nullptr, 10);
    }
    if (value.is_number()) {
        return static_cast<unsigned long long>(value.as_integer(0));
    }
    return 0;
}

inline std::string id_text(unsigned long long id)
{
    return std::to_string(id);
}

}  // namespace auction_service_detail

using namespace auction_service_detail;

}  // namespace cs
