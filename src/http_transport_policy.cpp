// The connection settings that work on a stranger's PC (safe connection
// versions, proxies). What other files may use from here is listed in
// http_transport_policy.hpp.

#include "csgo_project/http_transport_policy.hpp"

#include "csgo_project/launcher_log.hpp"

#include <winhttp.h>

namespace cs {
namespace {

// Windows 10 1903 added TLS 1.3 to WinHTTP. The constant is missing from older
// SDK headers, so it is spelled out rather than assumed -- and the value is set
// through a probe below, never blindly.
#ifndef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
#define WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3 0x00002000
#endif

bool set_protocols(HINTERNET session, DWORD mask)
{
    return WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &mask, sizeof(mask)) != FALSE;
}

}  // namespace

void apply_fast_address_fallback(HINTERNET session)
{
#ifndef WINHTTP_OPTION_IPV6_FAST_FALLBACK
#define WINHTTP_OPTION_IPV6_FAST_FALLBACK 140
#endif
    if (session == nullptr) {
        return;
    }
    BOOL enable = TRUE;
    WinHttpSetOption(session, WINHTTP_OPTION_IPV6_FAST_FALLBACK, &enable, sizeof(enable));
}

// Offer every TLS version this machine can actually speak, newest first.
DWORD apply_modern_tls_protocols(HINTERNET session)
{
    if (session == nullptr) {
        return 0;
    }

    // Newest first, then the same list without TLS 1.3. Two attempts and no
    // version detection: asking Windows what it supports is a registry archaeology
    // exercise with more failure modes than simply trying it.
    const DWORD withTls13 = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3 |
                            WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 |
                            WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_1 |
                            WINHTTP_FLAG_SECURE_PROTOCOL_TLS1;
    const DWORD withoutTls13 = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 |
                               WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_1 |
                               WINHTTP_FLAG_SECURE_PROTOCOL_TLS1;

    if (set_protocols(session, withTls13)) {
        return withTls13;
    }
    if (set_protocols(session, withoutTls13)) {
        return withoutTls13;
    }

    // Nothing took. The request still goes out -- on whatever the machine's
    // DefaultSecureProtocols says, which is the exact condition this function
    // exists to override, so it is worth a line in the log rather than silence.
    log_warn("net", "TLS protocol policy could not be applied (WinHTTP error " +
                        std::to_string(GetLastError()) +
                        "); falling back to this PC's default TLS versions.");
    return 0;
}

// Send this request through the proxy the CURRENT USER's browser would use. No-
// op when the user has no proxy configured, which is the common case.
void apply_current_user_proxy(HINTERNET request)
{
    if (request == nullptr) {
        return;
    }

    WINHTTP_CURRENT_USER_IE_PROXY_CONFIG userProxy{};
    if (!WinHttpGetIEProxyConfigForCurrentUser(&userProxy)) {
        return;
    }

    // The strings come back owned by us either way, so they are freed on every
    // path out of here.
    if (userProxy.lpszProxy != nullptr) {
        WINHTTP_PROXY_INFO info{};
        info.dwAccessType = WINHTTP_ACCESS_TYPE_NAMED_PROXY;
        info.lpszProxy = userProxy.lpszProxy;
        info.lpszProxyBypass = userProxy.lpszProxyBypass;
        WinHttpSetOption(request, WINHTTP_OPTION_PROXY, &info, sizeof(info));
    }

    if (userProxy.lpszProxy != nullptr) {
        GlobalFree(userProxy.lpszProxy);
    }
    if (userProxy.lpszProxyBypass != nullptr) {
        GlobalFree(userProxy.lpszProxyBypass);
    }
    if (userProxy.lpszAutoConfigUrl != nullptr) {
        GlobalFree(userProxy.lpszAutoConfigUrl);
    }
}

void allow_unverified_certificate(HINTERNET request)
{
    if (request == nullptr) {
        return;
    }
    DWORD flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                  SECURITY_FLAG_IGNORE_CERT_CN_INVALID | SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
    WinHttpSetOption(request, WINHTTP_OPTION_SECURITY_FLAGS, &flags, sizeof(flags));
}

void disable_redirects(HINTERNET request)
{
    if (request == nullptr) {
        return;
    }
    DWORD feature = WINHTTP_DISABLE_REDIRECTS;
    WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &feature, sizeof(feature));
}

}  // namespace cs
