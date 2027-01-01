#pragma once

// ---------------------------------------------------------------------------
// WinHTTP transport policy -- the settings a request needs on a stranger's PC.
//
// WHY THIS FILE EXISTS.
//
// The launcher makes exactly one HTTPS request: the release manifest at
// updatedownloads.example.com. Everything else -- the coordinator, the
// inventory service, the Elo service -- is plain HTTP to an IP address. So when
// player logs came back with
//
//     GET https://updatedownloads.example.com/manifest.json
//         FAILED after 34ms: WinHTTP error 12175
//
// while the inventory service answered 200 in the same second, the one thing
// those two requests did not have in common was the TLS handshake. 12175 is
// ERROR_WINHTTP_SECURE_FAILURE: the connection never got as far as HTTP.
//
// The same URL works in the player's browser and in the Python installer,
// because both of those ship their own TLS stack (BoringSSL / OpenSSL) and
// their own idea of which protocol versions to offer. WinHTTP does not. It asks
// Schannel, and Schannel answers out of the machine's registry:
//
//   * The session's protocol list is whatever WinHTTP's DefaultSecureProtocols
//     value says, which on an un-patched Windows -- and on any machine a
//     "debloat"/"optimiser" script has been over, which is a large fraction of
//     a gaming community -- can still be TLS 1.0/1.1 only. Cloudflare, which
//     fronts the R2 bucket, will not negotiate those. Handshake refused in
//     ~30ms, which is exactly the shape in the logs.
//   * The trust decision comes from the machine certificate store. If automatic
//     root update is switched off (same optimiser scripts) the issuing root can
//     simply be absent, and a certificate the whole rest of the internet trusts
//     is untrusted here.
//   * WINHTTP_ACCESS_TYPE_DEFAULT_PROXY reads only the machine-wide `netsh
//     winhttp` proxy. It ignores the per-user proxy that browsers use and that
//     TLS-inspecting antivirus installs itself into -- so behind one of those,
//     the browser goes through the proxy and the launcher walks into the
//     interception blind.
//
// None of that is the player's fault and none of it is fixable by the player.
// So the launcher stops relying on the machine's defaults and states its own
// terms: offer every modern TLS version, and follow the same proxy the browser
// follows. That is what this file does.
//
// It is deliberately a policy module and not part of http_client.cpp: these are
// decisions about the environment we run in, they are the things that will need
// revisiting when Windows moves again, and they should be readable without
// scrolling past a read loop.
// ---------------------------------------------------------------------------

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
// HINTERNET is declared here, not in windows.h, and every function below takes
// one -- so this header brings it rather than making each caller remember an
// include order.
#include <winhttp.h>

#include <string>

namespace cs {

/**
 * Offer every TLS version this machine can actually speak, newest first.
 *
 * Tries TLS 1.3 + 1.2 + 1.1 + 1.0 and falls back to 1.2 + 1.1 + 1.0 if WinHTTP
 * rejects the 1.3 bit (Windows 10 builds before 1903 do not know it). TLS 1.0
 * and 1.1 stay in the list only because dropping them cannot help us -- the
 * server picks the highest both sides know, so their presence never downgrades
 * a connection that could have been better, and their absence would break a
 * player stuck behind a middlebox that only does 1.0.
 *
 * Call on the SESSION handle, before the request is opened. Advisory: if it
 * fails the request still goes out on the machine's defaults, which is what
 * used to happen every time.
 *
 * Returns the protocol mask that was accepted, or 0 if none was.
 */
DWORD apply_modern_tls_protocols(HINTERNET session);

/**
 * Do not wait on a dead IPv6 route: try IPv4 alongside it.
 *
 * On a PC whose IPv6 is switched on but goes nowhere, Windows tries each IPv6
 * address of a host first and gives up on each only after about 21 seconds,
 * then tries IPv4, which works at once. On 23 September 2026 that is what the
 * owner's own PC showed: the update manifest took 42 seconds to start
 * arriving (two IPv6 addresses, 21 seconds each), so the launcher's update
 * gate had given up long before. This turns on WinHTTP's "fast fallback",
 * which races IPv4 against IPv6 the way browsers do.
 *
 * Windows 11 and Windows Server 2022 and later. On older Windows the option
 * is unknown and this quietly does nothing.
 *
 * Call on the SESSION handle. Advisory; failures are ignored.
 */
void apply_fast_address_fallback(HINTERNET session);

/**
 * Send this request through the proxy the CURRENT USER's browser would use.
 *
 * No-op when the user has no proxy configured, which is the common case. When
 * they do -- a corporate network, or an antivirus that man-in-the-middles
 * HTTPS by pointing the per-user proxy at itself -- this is the difference
 * between "works everywhere except your launcher" and working.
 *
 * Call on the REQUEST handle before sending. Advisory; failures are ignored.
 */
void apply_current_user_proxy(HINTERNET request);

/**
 * Accept a certificate this machine cannot verify.
 *
 * ONLY for a deliberate second attempt after a strict one was refused, and only
 * for content that carries its own integrity: the release manifest is a list of
 * sha256 hashes, and every file the installer fetches is verified against those
 * hashes after download. A tampered manifest cannot make a wrong file install;
 * it can at worst send somebody to re-run the installer.
 *
 * The trade is deliberate and narrow: a player whose Windows is missing a root
 * certificate, or whose clock is two years out, otherwise cannot check for
 * updates at all -- and the update gate locks them out of the game entirely.
 * Weakening the check for one hash list is a smaller harm than that, and the
 * fallback is logged loudly every time it is taken.
 *
 * Never call this for anything that carries credentials or is trusted on the
 * strength of the connection alone.
 */
void allow_unverified_certificate(HINTERNET request);

/**
 * Stop WinHTTP from silently following redirects.
 *
 * Needed for the plain-HTTP fallback: Cloudflare's "Always Use HTTPS" answers
 * port 80 with a 301 to the https:// URL, and a followed redirect walks
 * straight back into the handshake that just failed -- reporting the TLS error
 * again and hiding the fact that the server is redirecting. With redirects off
 * the 301 arrives as a 301 and the log says so.
 */
void disable_redirects(HINTERNET request);

}  // namespace cs
