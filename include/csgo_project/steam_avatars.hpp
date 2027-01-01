#pragma once

// ---------------------------------------------------------------------------
// Steam avatar URLs.
//
// The classic client resolves a Steam id to an avatar URL and then downloads
// the image into a GDI+ bitmap, because it has to draw the pixels itself. The
// web front end needs only the URL: WebView2 fetches and caches the image, and
// index.html already allow-lists the Steam avatar CDNs.
//
// So what is shared is the RESOLUTION half -- the two ways Steam will tell you
// where somebody's avatar lives -- and not the download. Both are pure parsing
// over a response body, which is what makes them testable.
//
// Two paths, in the order the launcher tries them:
//
//   1. GetPlayerSummaries, one request for up to 100 ids. Needs a Web API key.
//   2. The public profile XML, one request per id. No key, much slower.
//
// See tools/steam_avatar_tests.cpp.
// ---------------------------------------------------------------------------

#include <string>
#include <unordered_map>
#include <vector>

namespace cs {

/** The `<avatarFull>` element of a profile XML document, CDATA unwrapped. */
std::string avatar_url_from_profile_xml(const std::string& xml);

/**
 * Steam id -> avatar URL, from a GetPlayerSummaries response body.
 *
 * A hand-rolled scan rather than a JSON parse, moved verbatim from the avatar
 * worker: this path already works against the live API, and swapping the
 * scanner is a behaviour change that deserves its own pass with the suite in
 * place first. Ids come back as STRINGS because that is how Steam sends them
 * and how they cross the bridge.
 */
std::unordered_map<std::string, std::string> avatar_urls_from_summaries(const std::string& body);

/** The request URL for a batch of ids. Steam caps a batch at 100. */
std::string player_summaries_url(const std::string& apiKey,
                                 const std::vector<unsigned long long>& steamIds);

/** The public profile document for one id, used when there is no API key. */
std::string profile_xml_url(unsigned long long steamId);

}  // namespace cs
