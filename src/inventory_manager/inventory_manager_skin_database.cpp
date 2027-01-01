// ---------------------------------------------------------------------------
// The launcher's side of the Skin Database page: the question to the community host.
//
// 19 Dec 2026. The host's side is src/skin_database_host.cpp.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

namespace cs {

// 19 Dec 2026: asks the community HOST for a part of the website's Skins
// Database ("skin_database"; see skin_database_host.hpp for the paths).
// `queryJson` is the search on one line. Lock-free (remote_read).
int InventoryManager::skin_database(const std::string& path, const std::string& queryJson, std::string& codeOut,
                                    std::string& dataOut, std::string& errorOut)
{
    codeOut.clear();
    dataOut.clear();
    errorOut.clear();
    std::vector<std::string> lines;
    const int asked = remote_read("skin_database", "path=" + path + "\nquery=" + queryJson + "\n", lines, errorOut);
    if (asked != 1) {
        return asked;
    }
    codeOut = line_value(lines, "code");
    dataOut = line_value(lines, "data");
    return 1;
}

}  // namespace cs
