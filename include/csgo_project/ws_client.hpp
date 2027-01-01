#pragma once

// ---------------------------------------------------------------------------
// WebSocket CLIENT primitives, shared by every front end.
//
// These were file-local to gui_app.cpp -- at global scope with external
// linkage, which is a name collision waiting to happen for symbols called
// `send_all` and `recv_all`. They moved here unchanged when the coordinator
// event listener was lifted out of GraphicalClient, so both the GDI client and
// the WebView2 host drive one implementation rather than two.
//
// Not to be confused with the SERVER side in local_coordinator.cpp, which has
// its own framing helpers in an anonymous namespace. Those encode unmasked
// frames (server -> client); these mask every frame, as RFC 6455 requires of a
// client. Merging them would mean one of the two silently doing the wrong
// thing, so they stay separate.
// ---------------------------------------------------------------------------

// windows.h defines min/max as macros unless this is set, which turns
// std::min(a, b) into a syntax error. Same guard matchmaking_service.cpp uses.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>

#include <array>
#include <cstddef>
#include <string>

namespace cs {

std::string base64_encode(const unsigned char* data, std::size_t length);

// A fresh 16-byte Sec-WebSocket-Key, base64 encoded.
std::string random_websocket_key();

// Blocking send/recv that loop until the whole buffer is transferred, because a
// short send is not an error and a partial frame is unreadable.
bool send_all(SOCKET socketHandle, const void* data, std::size_t length);
bool recv_all(SOCKET socketHandle, void* data, std::size_t length);

// Reads up to and including the blank line that ends an HTTP header block.
// Capped so a server that never sends one cannot grow the buffer forever.
//
// `leftoverOut` matters more than it looks. A server may send its first
// websocket frame in the SAME TCP segment as the handshake response -- the
// coordinator does exactly that, writing coordinator.hello the moment a
// subscriber connects. recv() returns both together, and anything past the
// blank line used to be thrown away with the buffer. The frame was not
// corrupted or mis-parsed; it silently never existed, and the connection
// carried on looking perfectly healthy.
//
// Pass a string to collect those bytes and feed them to the frame reader
// before touching the socket again. Passing nullptr keeps the old behaviour
// for callers that only read headers.
std::string recv_http_header_block(SOCKET socketHandle, std::string* leftoverOut = nullptr);

std::string websocket_mask_payload(const std::string& payload, const std::array<unsigned char, 4>& mask);

bool send_websocket_pong(SOCKET socketHandle, const std::string& payload);
bool send_websocket_text_frame(SOCKET socketHandle, const std::string& payload);

}  // namespace cs
