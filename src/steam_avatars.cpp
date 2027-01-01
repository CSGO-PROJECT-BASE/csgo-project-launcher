// Finds the web address of a player's Steam picture for the pages. What other
// files may use from here is listed in steam_avatars.hpp.

#include "csgo_project/steam_avatars.hpp"

#include <sstream>

namespace cs {

std::string avatar_url_from_profile_xml(const std::string& xml)
{
    // --- moved from gui_app.cpp (extract_avatarfull_from_profile_xml) -------
    const std::string openTag = "<avatarFull>";
    const std::string closeTag = "</avatarFull>";
    const auto a = xml.find(openTag);
    if (a == std::string::npos) return {};
    const auto b = xml.find(closeTag, a + openTag.size());
    if (b == std::string::npos) return {};
    std::string val = xml.substr(a + openTag.size(), b - (a + openTag.size()));
    while (!val.empty() && (val.front() == '\n' || val.front() == '\r' || val.front() == ' ' || val.front() == '\t')) val.erase(val.begin());
    while (!val.empty() && (val.back() == '\n' || val.back() == '\r' || val.back() == ' ' || val.back() == '\t')) val.pop_back();
    const std::string copen = "<![CDATA[";
    const std::string cclose = "]]>";
    if (val.rfind(copen, 0) == 0 && val.size() > copen.size()) {
        val = val.substr(copen.size());
        if (val.size() >= 3 && val.substr(val.size() - 3) == cclose) {
            val = val.substr(0, val.size() - 3);
        }
    }
    return val;
    // --- end moved ----------------------------------------------------------
}

std::unordered_map<std::string, std::string> avatar_urls_from_summaries(const std::string& body)
{
    std::unordered_map<std::string, std::string> idToUrl;
    // --- moved from the avatar worker's API path ---------------------------
    std::size_t pos = 0;
    while (true) {
        const std::size_t sidPos = body.find("\"steamid\"", pos);
        if (sidPos == std::string::npos) break;
        const std::size_t colon = body.find(':', sidPos);
        if (colon == std::string::npos) break;
        const std::size_t firstQuote = body.find('"', colon);
        if (firstQuote == std::string::npos) break;
        const std::size_t secondQuote = body.find('"', firstQuote + 1);
        if (secondQuote == std::string::npos) break;
        const std::string sid = body.substr(firstQuote + 1, secondQuote - firstQuote - 1);
        // CORRECTED, not moved. The original searched forward for "avatarfull"
        // with no bound, so a player row that HAD no avatar silently consumed
        // the next player's -- and the player it belonged to then got none.
        // Two wrong answers from one missing field, and the visible symptom is
        // one player's face beside another player's name, which in a social
        // client is not a cosmetic bug. The record ends at the next "steamid".
        const std::size_t recordEnd = body.find("\"steamid\"", secondQuote);
        const std::size_t avatarPos = body.find("\"avatarfull\"", secondQuote);
        if (avatarPos == std::string::npos ||
            (recordEnd != std::string::npos && avatarPos > recordEnd)) {
            pos = secondQuote + 1;
            continue;
        }
        const std::size_t avatarColon = body.find(':', avatarPos);
        if (avatarColon == std::string::npos) { pos = avatarPos + 1; continue; }
        const std::size_t aq = body.find('"', avatarColon);
        if (aq == std::string::npos) { pos = avatarColon + 1; continue; }
        const std::size_t aq2 = body.find('"', aq + 1);
        if (aq2 == std::string::npos) { pos = aq + 1; continue; }
        const std::string avatarUrl = body.substr(aq + 1, aq2 - aq - 1);
        idToUrl.emplace(sid, avatarUrl);
        pos = aq2 + 1;
    }
    // --- end moved ----------------------------------------------------------
    return idToUrl;
}

// The request URL for a batch of ids. Steam caps a batch at 100.
std::string player_summaries_url(const std::string& apiKey,
                                 const std::vector<unsigned long long>& steamIds)
{
    std::ostringstream ids;
    for (std::size_t index = 0; index < steamIds.size(); ++index) {
        if (index != 0) {
            ids << ",";
        }
        ids << steamIds[index];
    }
    return "https://api.steampowered.com/ISteamUser/GetPlayerSummaries/v2/?key=" + apiKey +
           "&steamids=" + ids.str() + "&format=json";
}

std::string profile_xml_url(unsigned long long steamId)
{
    return "https://steamcommunity.com/profiles/" + std::to_string(steamId) + "/?xml=1";
}

}  // namespace cs
