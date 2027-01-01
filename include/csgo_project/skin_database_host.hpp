#pragma once

// ---------------------------------------------------------------------------
// The community host's side of the launcher's Skin Database page (19 Dec 2026).
//
// ---------------------------------------------------------------------------

#include <string>

namespace cs {

class AppHost;

namespace skin_database_host {

/**
 * The "skin_database" service action, answered OUTSIDE the host lock because it
 * waits for the website. Body: the launcher's usual request header, then
 *   path=skins | skins/collections | skins/sources | skins/tournaments | skins/stickers
 *   query=<the search, as one line of JSON>
 * Answers "ok=1", then "code=" (empty when it worked) and "data=" with the
 * website's answer on one line. The codes: not_set_up, not_listed, gone, busy,
 * offline, failed. The launcher says each one in the player's own language.
 */
std::string handle_service_request(AppHost& host, const std::string& body);

/** The same question for a launcher that IS the host: no sender to check. */
std::string ask(AppHost& host, unsigned long long steamId, const std::string& path, const std::string& queryJson);

/** Whether `path` is one this page may ask for (the website's Skins Database only). */
bool is_launcher_path(const std::string& path);

}  // namespace skin_database_host
}  // namespace cs
