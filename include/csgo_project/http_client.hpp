#pragma once

// ---------------------------------------------------------------------------
// The launcher's HTTP client, shared by every front end.
//
// WinHTTP, blocking, with a timeout. It was file-local to gui_app.cpp, which
// meant everything that needs to fetch something -- the skill-rating profile,
// match history, Steam avatars -- could only be done from the GDI client.
//
// Blocking is the point rather than a shortcoming: callers run it on a worker
// and report back. Never call it on a UI thread.
// ---------------------------------------------------------------------------

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <string>

namespace cs {

struct HttpResponse {
    bool success = false;
    DWORD statusCode = 0;
    std::string body;
    std::string errorMessage;
    /**
     * The raw WinHTTP error when the request never became an HTTP exchange,
     * 0 otherwise.
     *
     * errorMessage is written for a person and will keep being reworded; a
     * caller that needs to BRANCH on the failure -- "was this a refused TLS
     * handshake, and should I therefore try a different transport?" -- cannot
     * be made to grep English. ERROR_WINHTTP_SECURE_FAILURE (12175) is the one
     * that matters today; see update_endpoint.hpp.
     */
    DWORD transportError = 0;
    /**
     * 7 Oct 2026: true once the request was handed to the network, even if
     * no answer came back. When this is true and the request failed, the far
     * side MAY have received and acted on it -- so a POST is not sent again.
     */
    bool requestSent = false;
    /**
     * Phase 0 (M24): where the time went. sendMs is connect + TLS + the
     * request body (WinHttpSendRequest); firstByteMs is the wait for the
     * answer's first byte (the far side's queue and work); readMs is the
     * answer over the wire. All three also appear in the `net` log line.
     */
    long long sendMs = 0;
    long long firstByteMs = 0;
    long long readMs = 0;
};

/**
 * Everything a request can be told, beyond its URL.
 *
 * A struct rather than more overloads because the last two are rare, dangerous
 * and only meaningful together with a reason -- and an argument list ending in
 * `20000, "", true, false` is how the dangerous one ends up switched on by
 * accident.
 */
struct HttpOptions {
    int timeoutMs = 5000;
    /** Raw CRLF-separated header block, e.g. "Authorization: <key>\r\n". */
    std::string extraHeaders;
    /**
     * Accept a certificate this PC cannot verify.
     *
     * ONLY for content that carries its own integrity and only as a deliberate
     * retry after a strict attempt was refused -- today that is the release
     * manifest and nothing else. See allow_unverified_certificate().
     */
    bool allowUnverifiedCertificate = false;
    /**
     * Follow 3xx. Turn OFF when the redirect itself is the information -- e.g.
     * probing whether a host answers port 80 or bounces everything to HTTPS.
     */
    bool followRedirects = true;
};

// extraHeaders (optional) is a raw CRLF-separated header block, e.g.
// "Authorization: <key>\r\n".
HttpResponse http_get_url(const std::string& url,
                          int timeoutMs = 5000,
                          const std::string& extraHeaders = std::string());

// POST with a body. Content-Type defaults to application/json unless
// extraHeaders already sets one.
//
// Both of these are thin wrappers over one implementation: the difference
// between a GET and a POST is a verb and a payload, and the hundred lines
// around them -- URL cracking, handle lifetimes, the read loop -- are exactly
// the code you do not want two copies of.
HttpResponse http_post_url(const std::string& url,
                           const std::string& body,
                           int timeoutMs = 5000,
                           const std::string& extraHeaders = std::string());

/**
 * GET with the full option set. The two calls above are this with defaults.
 */
HttpResponse http_get_url_ex(const std::string& url, const HttpOptions& options);

}  // namespace cs
