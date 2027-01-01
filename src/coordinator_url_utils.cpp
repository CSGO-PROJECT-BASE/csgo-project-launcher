// Takes a host address apart into name, port and path. What other files may
// use from here is listed in coordinator_url_utils.hpp.

#include "csgo_project/coordinator_url_utils.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <string>

namespace cs {

namespace {

std::string to_lower_copy(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

} // namespace

// Takes a host address apart and says what is wrong with it.
bool try_parse_coordinator_url(const std::string& coordinatorUrl,
                               CoordinatorUrlParseResult& parsed,
                               std::string& errorMessage)
{
    std::string url = coordinatorUrl;
    if (url.empty()) {
        errorMessage = "Coordinator URL is empty.";
        return false;
    }

    const std::string lowerUrl = to_lower_copy(url);
    bool secure = false;
    if (lowerUrl.rfind("https://", 0) == 0) {
        secure = true;
        url = url.substr(8);
    } else if (lowerUrl.rfind("http://", 0) == 0) {
        secure = false;
        url = url.substr(7);
    }

    const std::size_t slashPos = url.find('/');
    if (slashPos != std::string::npos) {
        url = url.substr(0, slashPos);
    }

    std::string host = url;
    std::uint16_t port = secure ? 443 : 3100;

    const std::size_t colonPos = url.rfind(':');
    if (colonPos != std::string::npos && colonPos != 0 && colonPos != url.size() - 1) {
        host = url.substr(0, colonPos);
        const std::string portText = url.substr(colonPos + 1);
        int portValue = 0;
        const auto result = std::from_chars(portText.data(), portText.data() + portText.size(), portValue);
        if (result.ec != std::errc() || portValue <= 0 || portValue > 65535) {
            errorMessage = "Invalid port in coordinator URL: " + portText;
            return false;
        }
        port = static_cast<std::uint16_t>(portValue);
    }

    if (host.empty()) {
        errorMessage = "Coordinator URL host is empty.";
        return false;
    }

    parsed.host = host;
    parsed.port = port;
    parsed.secure = secure;
    return true;
}

} // namespace cs
