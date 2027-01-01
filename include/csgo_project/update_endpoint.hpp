#pragma once

// ---------------------------------------------------------------------------
// Fetching the release manifest from a PC we do not control.
//
// The manifest is the one thing every player MUST be able to read: the update
// gate sits in front of sign-in, so a machine that cannot fetch it cannot play,
// no matter how healthy everything else is. That makes this the wrong place for
// a single attempt down a single path.
//
// 26 Oct 2026: HTTPS ONLY. This used to be a ladder that, when HTTPS failed,
// tried again without checking the certificate and then over plain http.
// Those two rungs are gone: signing in and everything else in the launcher
// now goes over HTTPS anyway, so a PC that cannot do HTTPS cannot play
// whatever this does, and an update list fetched over a connection nobody
// checked could be changed on the way. What is left:
//
//   1. The configured https:// URL, verified normally.
//
//   2. Any mirrors (CS_PATCH_PUBLIC_MIRRORS), each over verified HTTPS too.
//
// Every rung is logged with which one it was and why the previous failed, so a
// player's log says what happened rather than "check your connection".
// ---------------------------------------------------------------------------

#include "csgo_project/http_client.hpp"

#include <string>
#include <vector>

namespace cs {

/**
 * Extra hosts serving the same public objects, tried after the primary URL.
 *
 * Read from CS_PATCH_PUBLIC_MIRRORS -- comma-separated base URLs, no trailing
 * slash needed -- exactly like the installer's variable of the same name. An
 * environment variable rather than a constant so a mirror can be handed to one
 * stuck player, or to everybody through the launch shortcut, WITHOUT shipping a
 * new build on the day the primary host is the thing that is broken.
 */
std::vector<std::string> configured_patch_mirrors();

/**
 * Fetch a public update document over verified HTTPS, then the mirrors.
 *
 * Returns the first successful response. If every rung fails, returns the
 * response from the FIRST attempt -- the strict https one -- because that is
 * the failure an operator needs to fix; the fallbacks failing too is a
 * consequence, not the cause.
 */
HttpResponse fetch_update_document(const std::string& url, int timeoutMs);

}  // namespace cs
