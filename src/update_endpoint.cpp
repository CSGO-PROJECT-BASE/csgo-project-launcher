// Fetches the list of files of the newest update from the internet. What other
// files may use from here is listed in update_endpoint.hpp.

#include "csgo_project/update_endpoint.hpp"

#include "csgo_project/launcher_log.hpp"

#include <winhttp.h>

#include <vector>

namespace cs {
namespace {

/** Trim ASCII whitespace from both ends. */
std::string trimmed(const std::string& text)
{
    const auto isSpace = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && isSpace(text[begin])) {
        ++begin;
    }
    while (end > begin && isSpace(text[end - 1])) {
        --end;
    }
    return text.substr(begin, end - begin);
}

/** The path-and-query part of a URL, for pasting onto a mirror's base. */
std::string path_of(const std::string& url)
{
    const std::size_t schemeEnd = url.find("://");
    const std::size_t hostBegin = (schemeEnd == std::string::npos) ? 0 : schemeEnd + 3;
    const std::size_t pathBegin = url.find('/', hostBegin);
    if (pathBegin == std::string::npos) {
        return "/";
    }
    return url.substr(pathBegin);
}

/**
 * One rung. Logs which rung it was before and after, because the whole point of
 * the ladder is that a support log should say WHERE it got to.
 */
HttpResponse attempt(const char* label, const std::string& url, const HttpOptions& options)
{
    log_debug("update", std::string("manifest attempt [") + label + "]: " + url);
    const HttpResponse response = http_get_url_ex(url, options);
    if (response.success) {
        log_info("update", std::string("manifest fetched via [") + label + "]: " + url);
        return response;
    }
    if (response.statusCode >= 300 && response.statusCode < 400) {
        // Only reachable on the plain-http rung, where redirects are off.
        log_warn("update", std::string("manifest attempt [") + label + "] was redirected (HTTP " +
                               std::to_string(response.statusCode) +
                               "). The host is forcing HTTPS, so plain HTTP cannot be used as a "
                               "fallback until that is turned off for this hostname.");
    } else {
        log_warn("update", std::string("manifest attempt [") + label + "] failed: " +
                               (response.errorMessage.empty()
                                    ? "HTTP " + std::to_string(response.statusCode)
                                    : response.errorMessage));
    }
    return response;
}

/** Climb the ladder for one base URL. `out` keeps the first failure seen. */
bool try_one_url(const std::string& url, int timeoutMs, HttpResponse& out, bool keepFailure)
{
    HttpOptions strict;
    strict.timeoutMs = timeoutMs;

    HttpResponse response = attempt("https", url, strict);
    if (response.success) {
        out = std::move(response);
        return true;
    }
    if (keepFailure) {
        out = response;
    }

    // HTTPS ONLY (26 Oct 2026). This used to try again without checking the
    // certificate, and then over plain http, when HTTPS failed. Everything
    // CS:GO Project uses is on HTTPS now, and the update list says which
    // files to trust, so it must not be fetched over a connection anybody in
    // the middle could change. If HTTPS fails, the mirrors are tried (also
    // over HTTPS) and then the player is told the update check failed.
    if (response.transportError == ERROR_WINHTTP_SECURE_FAILURE) {
        log_warn("update", "The HTTPS certificate for the update host was rejected by this PC. "
                           "Check the PC's date and time are right, and that nothing (antivirus, "
                           "a proxy) is getting in the middle of secure connections.");
    }
    return false;
}

}  // namespace

// Extra hosts serving the same public objects, tried after the primary URL.
std::vector<std::string> configured_patch_mirrors()
{
    std::vector<std::string> mirrors;

    // GetEnvironmentVariableA rather than getenv: the CRT's copy of the
    // environment is a snapshot taken at startup, and this reads the live one.
    const DWORD needed = GetEnvironmentVariableA("CS_PATCH_PUBLIC_MIRRORS", nullptr, 0);
    if (needed == 0) {
        return mirrors;
    }
    std::vector<char> buffer(needed);
    const DWORD written =
        GetEnvironmentVariableA("CS_PATCH_PUBLIC_MIRRORS", buffer.data(), needed);
    if (written == 0 || written >= needed) {
        return mirrors;
    }
    std::string list(buffer.data(), written);
    std::size_t begin = 0;
    while (begin <= list.size()) {
        const std::size_t comma = list.find(',', begin);
        const std::size_t end = (comma == std::string::npos) ? list.size() : comma;
        std::string entry = trimmed(list.substr(begin, end - begin));
        while (!entry.empty() && entry.back() == '/') {
            entry.pop_back();
        }
        if (!entry.empty()) {
            mirrors.push_back(entry);
        }
        if (comma == std::string::npos) {
            break;
        }
        begin = comma + 1;
    }
    return mirrors;
}

// Fetch a public update document over verified HTTPS, then the mirrors. Returns
// the first successful response.
HttpResponse fetch_update_document(const std::string& url, int timeoutMs)
{
    HttpResponse firstFailure;
    if (try_one_url(url, timeoutMs, firstFailure, true)) {
        return firstFailure;
    }

    const std::vector<std::string> mirrors = configured_patch_mirrors();
    const std::string path = path_of(url);
    for (const std::string& mirror : mirrors) {
        HttpResponse mirrorResult;
        if (try_one_url(mirror + path, timeoutMs, mirrorResult, false)) {
            log_warn("update", "The update manifest came from a mirror (" + mirror +
                                   ") because the primary update host could not be used.");
            return mirrorResult;
        }
    }

    // Everything failed. The strict https attempt is the one that names the
    // real problem, so that is the one that travels back to the UI and the log.
    return firstFailure;
}

}  // namespace cs
