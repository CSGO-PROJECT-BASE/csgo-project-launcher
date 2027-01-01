// Which host address and port are used. What other files may use from here is
// listed in coordinator_settings.hpp.

#include "csgo_project/coordinator_settings.hpp"

#include <charconv>
#include <string>
#include <vector>

namespace cs {

namespace {

bool parse_int(const std::string& text, int& value)
{
    const char* begin = text.data();
    const char* end = text.data() + text.size();
    const auto result = std::from_chars(begin, end, value);
    return result.ec == std::errc() && result.ptr == end;
}

bool parse_ll(const std::string& text, long long& value)
{
    const char* begin = text.data();
    const char* end = text.data() + text.size();
    const auto result = std::from_chars(begin, end, value);
    return result.ec == std::errc() && result.ptr == end;
}

} // namespace

// Works out which host to use: start options first, then the settings file.
CoordinatorSettings resolve_coordinator_settings(const std::vector<std::string>& args)
{
    CoordinatorSettings settings;

    for (std::size_t index = 0; index < args.size(); ++index) {
        const std::string& arg = args[index];

        auto parse_arg = [&](const std::string& prefix, std::string& out) -> bool {
            if (arg == prefix && index + 1 < args.size()) {
                out = args[++index];
                return true;
            }
            const std::string equalsPrefix = prefix + "=";
            if (arg.rfind(equalsPrefix, 0) == 0) {
                out = arg.substr(equalsPrefix.size());
                return true;
            }
            return false;
        };

        std::string text;
        if (parse_arg("--coordinator-url", text)) {
            settings.coordinatorUrl = text;
            continue;
        }
        if (parse_arg("--app-id", text)) {
            parse_int(text, settings.appId);
            continue;
        }
        if (parse_arg("--depot-client", text)) {
            parse_int(text, settings.depotClient);
            continue;
        }
        if (parse_arg("--depot-server", text)) {
            parse_int(text, settings.depotServer);
            continue;
        }
        if (parse_arg("--depot-windows", text)) {
            parse_int(text, settings.depotWindows);
            continue;
        }
        if (parse_arg("--depot-linux", text)) {
            parse_int(text, settings.depotLinux);
            continue;
        }
        if (parse_arg("--depot-common", text)) {
            parse_int(text, settings.depotCommon);
            continue;
        }
        if (parse_arg("--manifest-client", text)) {
            parse_ll(text, settings.manifestClient);
            continue;
        }
        if (parse_arg("--manifest-server", text)) {
            parse_ll(text, settings.manifestServer);
            continue;
        }
        if (parse_arg("--manifest-windows", text)) {
            parse_ll(text, settings.manifestWindows);
            continue;
        }
        if (parse_arg("--manifest-linux", text)) {
            parse_ll(text, settings.manifestLinux);
            continue;
        }
        if (parse_arg("--manifest-common", text)) {
            parse_ll(text, settings.manifestCommon);
            continue;
        }
        if (parse_arg("--required-app-id-version", text)) {
            parse_int(text, settings.requiredAppIdVersion);
            continue;
        }
        if (parse_arg("--required-app-id-version2", text)) {
            parse_int(text, settings.requiredAppIdVersion2);
            continue;
        }
        if (parse_arg("--price-sheet-version", text)) {
            parse_int(text, settings.priceSheetVersion);
            continue;
        }
        if (parse_arg("--release-date", text)) {
            settings.releaseDate = text;
            continue;
        }
        if (parse_arg("--steam-web-api-key", text)) {
            settings.steamWebApiKey = text;
            continue;
        }
    }

    return settings;
}

} // namespace cs
