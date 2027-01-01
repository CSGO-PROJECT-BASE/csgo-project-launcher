// The launcher's way of fetching and sending web requests. What other files
// may use from here is listed in http_client.hpp.

#include "csgo_project/http_client.hpp"

#include "csgo_project/client_state.hpp"  // debug_log
#include "csgo_project/http_transport_policy.hpp"
#include "csgo_project/launcher_log.hpp"

#include <winhttp.h>

#include <chrono>
#include <mutex>
#include <vector>

namespace cs {

// [moved to csgo_project/client_state.hpp] utf8_to_wide

namespace {

/**
 * Why a TLS handshake was refused.
 *
 * WinHTTP says this exactly once, through a status callback, and then throws
 * the detail away: WinHttpSendRequest fails with ERROR_WINHTTP_SECURE_FAILURE
 * (12175) and there is no way to ask afterwards which of eight quite different
 * problems it was. An expired certificate, a hostname that does not match, an
 * untrusted issuer and a TLS version nobody agrees on all arrive as the same
 * number -- and they have nothing in common except that a player cannot fix
 * any of them, while an operator can fix each one in a different way.
 *
 * So the flags are caught on the way past and kept.
 */
struct SecureFailure {
    DWORD flags = 0;
};

void CALLBACK on_winhttp_status(HINTERNET, DWORD_PTR context, DWORD status, LPVOID information,
                                DWORD informationLength)
{
    if (status != WINHTTP_CALLBACK_STATUS_SECURE_FAILURE || context == 0 || information == nullptr ||
        informationLength < sizeof(DWORD)) {
        return;
    }
    // Synchronous WinHTTP calls this on the requesting thread, which is the
    // thread waiting inside WinHttpSendRequest -- so there is nothing to
    // synchronise here.
    reinterpret_cast<SecureFailure*>(context)->flags = *static_cast<DWORD*>(information);
}

/** The TLS flags, as a sentence naming what an operator would have to fix. */
std::string describe_secure_failure(DWORD flags)
{
    if (flags == 0) {
        return std::string();
    }
    std::string reason;
    const auto add = [&reason](const char* text) {
        if (!reason.empty()) {
            reason += "; ";
        }
        reason += text;
    };
    if (flags & WINHTTP_CALLBACK_STATUS_FLAG_CERT_DATE_INVALID) {
        // Named in both directions on purpose. This is by far the most common
        // one, it is usually the server, and it is occasionally a player whose
        // clock is years out -- and those two look identical from here.
        add("its certificate has expired or is not valid yet (or this PC's clock is wrong)");
    }
    if (flags & WINHTTP_CALLBACK_STATUS_FLAG_CERT_CN_INVALID) {
        add("the certificate was issued for a different hostname");
    }
    if (flags & WINHTTP_CALLBACK_STATUS_FLAG_INVALID_CA) {
        add("the certificate was issued by an authority this PC does not trust "
            "(often a missing intermediate certificate on the server)");
    }
    if (flags & WINHTTP_CALLBACK_STATUS_FLAG_CERT_REVOKED) {
        add("the certificate has been revoked");
    }
    if (flags & WINHTTP_CALLBACK_STATUS_FLAG_CERT_REV_FAILED) {
        add("the certificate's revocation status could not be checked");
    }
    if (flags & WINHTTP_CALLBACK_STATUS_FLAG_INVALID_CERT) {
        add("the certificate is malformed");
    }
    if (flags & WINHTTP_CALLBACK_STATUS_FLAG_CERT_WRONG_USAGE) {
        add("the certificate is not valid for server authentication");
    }
    if (flags & WINHTTP_CALLBACK_STATUS_FLAG_SECURITY_CHANNEL_ERROR) {
        add("no TLS version or cipher this PC supports was offered");
    }
    if (reason.empty()) {
        reason = "the secure connection was refused (flags 0x" + std::to_string(flags) + ")";
    }
    return reason;
}

/**
 * A WinHTTP error code, as something a person can act on.
 *
 * The number stays in the message. It is what a search engine and a bug report
 * need, and it is the only part that cannot be wrong -- but on its own it told
 * a player with a perfectly good connection to "check your connection", which
 * is how an expired certificate on a server becomes a hundred people
 * reinstalling their launcher.
 */
std::string describe_winhttp_error(DWORD code, const SecureFailure& secure)
{
    const std::string suffix = " (WinHTTP error " + std::to_string(code) + ")";
    switch (code) {
        case ERROR_WINHTTP_SECURE_FAILURE: {
            const std::string reason = describe_secure_failure(secure.flags);
            return "the server's HTTPS certificate was rejected" +
                   (reason.empty() ? std::string() : ": " + reason) + suffix;
        }
        case ERROR_WINHTTP_TIMEOUT:
            return "the server did not answer in time" + suffix;
        case ERROR_WINHTTP_NAME_NOT_RESOLVED:
            return "that address does not resolve -- DNS returned nothing" + suffix;
        case ERROR_WINHTTP_CANNOT_CONNECT:
            return "nothing accepted a connection on that address and port" + suffix;
        case ERROR_WINHTTP_CONNECTION_ERROR:
            return "the connection was reset" + suffix;
        case ERROR_WINHTTP_INVALID_URL:
            return "that is not a valid URL" + suffix;
        case ERROR_WINHTTP_UNRECOGNIZED_SCHEME:
            return "that URL's scheme is not http or https" + suffix;
        default:
            return "the request failed" + suffix;
    }
}

/**
 * An address as it may be written to the log (7 Oct 2026).
 *
 * The log lines below used to print the whole address. Some addresses carry a
 * password in the part after the "?" -- the Steam Web API key (key=) is the
 * one in use today -- and these log files get sent to other people. The value
 * of any such part is replaced with "(hidden)"; everything else is unchanged,
 * and the request itself still uses the real address.
 */
std::string url_for_log(const std::string& url)
{
    static const char* const kSecretNames[] = {"key", "token", "ptoken", "api_key", "apikey", "access_token"};
    // 28 Dec 2026: the key of a press on Discord is in the path (owner_admin_reset.hpp).
    const std::size_t press = url.find("discord.com/api/v10/webhooks/");
    if (press != std::string::npos) {
        return url.substr(0, press) + "discord.com/api/v10/webhooks/(hidden)";
    }
    const std::size_t question = url.find('?');
    if (question == std::string::npos) {
        return url;
    }
    std::string shown = url.substr(0, question + 1);
    std::size_t cursor = question + 1;
    while (cursor <= url.size()) {
        const std::size_t amp = url.find('&', cursor);
        std::string pair = url.substr(cursor, amp == std::string::npos ? std::string::npos : amp - cursor);
        const std::size_t equals = pair.find('=');
        if (equals != std::string::npos) {
            std::string name = pair.substr(0, equals);
            for (char& c : name) {
                if (c >= 'A' && c <= 'Z') {
                    c = static_cast<char>(c - 'A' + 'a');
                }
            }
            for (const char* secret : kSecretNames) {
                if (name == secret) {
                    pair = pair.substr(0, equals + 1) + "(hidden)";
                    break;
                }
            }
        }
        shown += pair;
        if (amp == std::string::npos) {
            break;
        }
        shown += '&';
        cursor = amp + 1;
    }
    return shown;
}

/**
 * The WinHTTP session every ordinary request shares (speed, 28 Sep 2026).
 *
 * Each request used to open a session and close it again, and closing a
 * session drops its connections, so every call paid a fresh TCP connect and,
 * for https, a full TLS handshake. A session that lives for the whole run
 * keeps connections to each server warm between calls. WinHTTP sessions are
 * safe to share between threads; each call still opens and closes its own
 * connection and request handles. Modern TLS terms are stated once, here,
 * for the same reason the per-call code states them (see below).
 */
HINTERNET shared_http_session()
{
    // Made on first use and kept. A failed open is NOT kept: the next call
    // tries again, exactly as every call did when each had its own session.
    static std::mutex mutex;
    static HINTERNET session = nullptr;
    std::lock_guard<std::mutex> lock(mutex);
    if (!session) {
        session = WinHttpOpen(L"CsgoProjectLauncher/1.0",
                              WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (session) {
            apply_fast_address_fallback(session);
            apply_modern_tls_protocols(session);
        }
    }
    return session;
}

}  // namespace


/**
 * One WinHTTP request, any method, optional body.
 *
 * This was http_get_url's body. It was lifted out rather than copied when POST
 * was needed: the two differ by a verb, a header and a payload pointer, and the
 * hundred lines around them -- URL cracking, handle lifetimes, the read loop,
 * the four close paths on every early return -- are exactly the code you do not
 * want two of. A leaked HINTERNET in a copy nobody looked at again is the whole
 * reason.
 */
static HttpResponse http_request_url_once(const wchar_t* method,
                                     const std::string& url,
                                     const std::string& body,
                                     const HttpOptions& options)
{
    const int timeoutMs = options.timeoutMs;
    const std::string& extraHeaders = options.extraHeaders;

    HttpResponse resp;

    // Every outbound call, named and timed. This is the launcher's whole
    // conversation with the world -- the coordinator, the community host, the
    // Steam Web API, the price sheet -- and "the launcher hung" almost always
    // resolves to one of these taking the full timeout against something that
    // is not answering. A request line with no matching response line names it.
    //
    // The URL and the body SIZE, never the body itself and never the headers:
    // extraHeaders is where the service token travels, and these files get
    // emailed.
    const auto startedAt = std::chrono::steady_clock::now();
    const std::string methodText =
        (method != nullptr && method[0] == L'P') ? "POST" : "GET";
    // 7 Oct 2026: logged with any password in the address hidden (url_for_log).
    const std::string logUrl = url_for_log(url);
    log_debug("net", methodText + " " + logUrl +
                         (body.empty() ? std::string()
                                       : " (" + std::to_string(body.size()) + " byte body)") +
                         " timeout=" + std::to_string(timeoutMs) + "ms");
    const std::wstring wideUrl = utf8_to_wide(url);
    if (wideUrl.empty()) {
        resp.success = false;
        resp.errorMessage = "Invalid URL encoding.";
        return resp;
    }

    URL_COMPONENTSW urlComponents{};
    urlComponents.dwStructSize = sizeof(urlComponents);
    urlComponents.dwSchemeLength = static_cast<DWORD>(-1);
    urlComponents.dwHostNameLength = static_cast<DWORD>(-1);
    urlComponents.dwUrlPathLength = static_cast<DWORD>(-1);
    urlComponents.dwExtraInfoLength = static_cast<DWORD>(-1);

    if (!WinHttpCrackUrl(wideUrl.c_str(), 0, 0, &urlComponents)) {
        resp.success = false;
        resp.errorMessage = "WinHttpCrackUrl failed.";
        return resp;
    }

    std::wstring host(urlComponents.lpszHostName, urlComponents.dwHostNameLength);
    std::wstring path;
    if (urlComponents.dwUrlPathLength > 0) {
        path.assign(urlComponents.lpszUrlPath, urlComponents.dwUrlPathLength);
    }
    if (urlComponents.dwExtraInfoLength > 0) {
        path.append(urlComponents.lpszExtraInfo, urlComponents.dwExtraInfoLength);
    }

    const bool secure = urlComponents.nScheme == INTERNET_SCHEME_HTTPS;

    // Speed, 28 Sep 2026: requests share one session for the life of the
    // process (see shared_http_session), so a second call to the same server
    // -- the next avatar, the next host call -- reuses the open connection
    // instead of paying a new connect and TLS handshake. The one exception is
    // a request that has asked to skip certificate checks: it gets a private
    // session, exactly as before, so a connection made without those checks
    // can never be handed to a request that needs them.
    const bool ownSession = secure && options.allowUnverifiedCertificate;
    HINTERNET session = ownSession
        ? WinHttpOpen(L"CsgoProjectLauncher/1.0",
                      WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)
        : shared_http_session();
    if (!session) {
        resp.success = false;
        resp.errorMessage = "WinHttpOpen failed.";
        return resp;
    }
    const auto release_session = [&]() {
        if (ownSession) {
            WinHttpCloseHandle(session);
        }
    };
    if (ownSession) {
        apply_fast_address_fallback(session);
    }

    // State our own TLS terms rather than inheriting this PC's.
    //
    // This is the fix for the failure that locked players out of the update
    // gate: WinHTTP's session default comes from the machine's registry, and on
    // a Windows that has never been patched -- or that a "debloat" script has
    // been over -- that default can still be TLS 1.0/1.1 only. Cloudflare, in
    // front of the release bucket, will not negotiate those, so the handshake
    // is refused in ~30ms and the launcher reports 12175 while the same URL
    // opens fine in the player's browser, which brings its own TLS stack.
    if (secure && ownSession) {
        apply_modern_tls_protocols(session);  // the shared session already has it
    }

    HINTERNET connection = WinHttpConnect(session, host.c_str(), urlComponents.nPort, 0);
    if (!connection) {
        release_session();
        resp.success = false;
        resp.errorMessage = "WinHttpConnect failed.";
        return resp;
    }

    HINTERNET request = WinHttpOpenRequest(connection, method, path.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           secure ? WINHTTP_FLAG_SECURE : 0);
    if (!request) {
        WinHttpCloseHandle(connection);
        release_session();
        resp.success = false;
        resp.errorMessage = "WinHttpOpenRequest failed.";
        return resp;
    }
    // Timeouts on the request, not the (possibly shared) session, so every
    // call keeps its own limit exactly as before.
    WinHttpSetTimeouts(request, timeoutMs, timeoutMs, timeoutMs, timeoutMs);

    // The proxy the BROWSER would use. WINHTTP_ACCESS_TYPE_DEFAULT_PROXY above
    // reads only the machine-wide `netsh winhttp` configuration and ignores the
    // per-user one -- which is where a corporate proxy, and every antivirus
    // that inspects HTTPS, actually lives. No-op for almost everybody.
    apply_current_user_proxy(request);

    if (!options.followRedirects) {
        disable_redirects(request);
    }

    // Catch the TLS verdict on its way past. Costs nothing when the handshake
    // succeeds, and is the difference between a number and a diagnosis when it
    // does not. Both calls are advisory: a failure here loses the detail, not
    // the request, so neither is checked.
    SecureFailure secureFailure;
    if (secure) {
        DWORD_PTR callbackContext = reinterpret_cast<DWORD_PTR>(&secureFailure);
        WinHttpSetOption(request, WINHTTP_OPTION_CONTEXT_VALUE, &callbackContext,
                         sizeof(callbackContext));
        WinHttpSetStatusCallback(request, on_winhttp_status,
                                 WINHTTP_CALLBACK_FLAG_SECURE_FAILURE, 0);
        if (options.allowUnverifiedCertificate) {
            // Deliberate, narrow, and never silent -- the caller that asks for
            // this logs why. See allow_unverified_certificate().
            allow_unverified_certificate(request);
        }
    }

    // A request with a body declares its type. Prepended rather than appended
    // so a caller that passes its own Content-Type wins -- the last header of a
    // given name is the one WinHTTP keeps.
    std::string headers = extraHeaders;
    if (!body.empty() && headers.find("Content-Type:") == std::string::npos) {
        headers = "Content-Type: application/json\r\n" + headers;
    }

    const std::wstring wideHeaders = headers.empty() ? std::wstring() : utf8_to_wide(headers);
    // Phase 0 (M24): the exchange is timed in its three synchronous parts.
    // WinHttpSendRequest is connect + TLS + the request body; ReceiveResponse
    // is the wait for the first byte of the answer -- the host's queue and
    // its work; the read loop is the answer's size over the wire. "The host
    // is slow" and "the network is slow" are different repairs, and one total
    // could not tell them apart.
    const auto beforeSend = std::chrono::steady_clock::now();
    const bool sent = WinHttpSendRequest(request,
                            wideHeaders.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : wideHeaders.c_str(),
                            wideHeaders.empty() ? 0 : static_cast<DWORD>(-1),
                            body.empty() ? WINHTTP_NO_REQUEST_DATA
                                         : const_cast<char*>(body.data()),
                            static_cast<DWORD>(body.size()),
                            static_cast<DWORD>(body.size()), 0) != FALSE;
    const auto afterSend = std::chrono::steady_clock::now();
    const bool received = sent && WinHttpReceiveResponse(request, nullptr) != FALSE;
    const auto afterFirstByte = std::chrono::steady_clock::now();
    resp.sendMs = std::chrono::duration_cast<std::chrono::milliseconds>(afterSend - beforeSend).count();
    resp.firstByteMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(afterFirstByte - afterSend).count();
    resp.requestSent = sent;
    if (!received) {
        const DWORD lastError = GetLastError();
        // Read BEFORE the handle closes: closing it tears down the callback,
        // and the flags live in a local the callback wrote into.
        const std::string reason = describe_winhttp_error(lastError, secureFailure);
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        release_session();
        resp.success = false;
        resp.errorMessage = reason;
        // The number as well as the sentence: a caller that wants to react to a
        // refused handshake should not have to read English to detect one.
        resp.transportError = lastError;
        const auto failedAfter = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - startedAt)
                                     .count();
        // A warning, not a debug line. An unreachable backend is the single
        // most common cause of a launcher that looks broken, and it should not
        // need a level change to become visible.
        //
        // The REASON, not just the number. "WinHTTP error 12175" is a search
        // engine's problem; "the server's HTTPS certificate was rejected: its
        // certificate has expired" is something the person reading the log can
        // act on the same afternoon.
        log_warn("net", methodText + " " + logUrl + " FAILED after " +
                            std::to_string(failedAfter) + "ms: " + reason);
        return resp;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);

    std::string responseBody;
    while (true) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available) || available == 0) {
            break;
        }
        std::vector<char> buffer(available);
        DWORD read = 0;
        if (!WinHttpReadData(request, buffer.data(), available, &read) || read == 0) {
            break;
        }
        responseBody.append(buffer.data(), read);
    }

    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connection);
    release_session();

    resp.statusCode = statusCode;
    resp.body = std::move(responseBody);
    resp.success = statusCode >= 200 && statusCode < 300;

    const auto finishedAt = std::chrono::steady_clock::now();
    const auto tookMs = std::chrono::duration_cast<std::chrono::milliseconds>(finishedAt - startedAt).count();
    resp.readMs = std::chrono::duration_cast<std::chrono::milliseconds>(finishedAt - afterFirstByte).count();
    const std::string summary = methodText + " " + logUrl + " -> " + std::to_string(statusCode) +
                                " (" + std::to_string(resp.body.size()) + " bytes in " +
                                std::to_string(tookMs) + "ms: send " + std::to_string(resp.sendMs) +
                                ", first-byte " + std::to_string(resp.firstByteMs) + ", read " +
                                std::to_string(resp.readMs) + ")";
    if (resp.success) {
        log_debug("net", summary);
    } else {
        // A non-2xx carries a reason in its body and it is usually one
        // sentence. Worth the first 200 characters: "invite code already
        // redeemed" in the log is the difference between a diagnosis and a
        // status number.
        log_warn("net", summary + " body=" + log_abbreviate(resp.body, 200));
    }
    return resp;
}

// Defaults are on the declarations in http_client.hpp; repeating them here is
// a redefinition.
/**
 * http_request_url_once, with ONE retry when the connection was reset or
 * closed under the request (speed, 28 Sep 2026). Connections are now kept
 * alive between requests (see shared_http_session), and one the server let go
 * while it sat idle fails the first request sent on it. The retry goes out on
 * a new connection. A server that cannot be reached, a refused handshake or
 * any HTTP answer is reported as-is, with no retry.
 */
static HttpResponse http_request_url(const wchar_t* method,
                                     const std::string& url,
                                     const std::string& body,
                                     const HttpOptions& options)
{
    HttpResponse resp = http_request_url_once(method, url, body, options);
    // 7 Oct 2026: a POST is only sent again when the first try never left this
    // PC. If it went out and the connection then dropped, the far side may
    // already have done the work (bought the item, made the trade), and
    // sending it a second time would do it twice; the caller is told it
    // failed instead. A GET changes nothing on the far side, so it is still
    // tried again as before.
    const bool isGet = method != nullptr && method[0] == L'G';
    if (!resp.success && resp.statusCode == 0 &&
        (resp.transportError == ERROR_WINHTTP_CONNECTION_ERROR ||
         resp.transportError == ERROR_WINHTTP_INVALID_SERVER_RESPONSE) &&
        (isGet || !resp.requestSent)) {
        resp = http_request_url_once(method, url, body, options);
    }
    return resp;
}

HttpResponse http_get_url(const std::string& url, int timeoutMs, const std::string& extraHeaders)
{
    HttpOptions options;
    options.timeoutMs = timeoutMs;
    options.extraHeaders = extraHeaders;
    return http_request_url(L"GET", url, std::string(), options);
}

HttpResponse http_get_url_ex(const std::string& url, const HttpOptions& options)
{
    return http_request_url(L"GET", url, std::string(), options);
}

HttpResponse http_post_url(const std::string& url, const std::string& body, int timeoutMs,
                           const std::string& extraHeaders)
{
    HttpOptions options;
    options.timeoutMs = timeoutMs;
    options.extraHeaders = extraHeaders;
    return http_request_url(L"POST", url, body, options);
}
}  // namespace cs
