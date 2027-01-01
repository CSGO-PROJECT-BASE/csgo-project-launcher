// windows.h defines min/max as macros unless this is set, which turns
// std::min(a, b) into a syntax error. Same guard matchmaking_service.cpp uses.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "csgo_project/ws_client.hpp"

// Bodies moved verbatim from src/gui_app.cpp. See the header for why.

#include <random>

namespace cs {

// Turns bytes into base64 text.
std::string base64_encode(const unsigned char* data, std::size_t length)
{
    static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string output;
    output.reserve(((length + 2) / 3) * 4);

    for (std::size_t index = 0; index < length; index += 3) {
        const unsigned int octetA = data[index];
        const unsigned int octetB = index + 1 < length ? data[index + 1] : 0;
        const unsigned int octetC = index + 2 < length ? data[index + 2] : 0;
        const unsigned int triple = (octetA << 16U) | (octetB << 8U) | octetC;

        output.push_back(alphabet[(triple >> 18U) & 0x3F]);
        output.push_back(alphabet[(triple >> 12U) & 0x3F]);
        output.push_back(index + 1 < length ? alphabet[(triple >> 6U) & 0x3F] : '=');
        output.push_back(index + 2 < length ? alphabet[triple & 0x3F] : '=');
    }

    return output;
}

std::string random_websocket_key()
{
    std::array<unsigned char, 16> seed{};
    std::random_device device;
    for (unsigned char& byte : seed) {
        byte = static_cast<unsigned char>(device());
    }
    return base64_encode(seed.data(), seed.size());
}

// Blocking send/recv that loop until the whole buffer is transferred, because a
// short send is not an error and a partial frame is unreadable.
bool send_all(SOCKET socketHandle, const void* data, std::size_t length)
{
    const char* bytes = static_cast<const char*>(data);
    std::size_t totalSent = 0;
    while (totalSent < length) {
        const int sent = send(socketHandle, bytes + totalSent, static_cast<int>(length - totalSent), 0);
        if (sent <= 0) {
            return false;
        }
        totalSent += static_cast<std::size_t>(sent);
    }
    return true;
}

bool recv_all(SOCKET socketHandle, void* data, std::size_t length)
{
    char* bytes = static_cast<char*>(data);
    std::size_t totalRead = 0;
    while (totalRead < length) {
        const int received = recv(socketHandle, bytes + totalRead, static_cast<int>(length - totalRead), 0);
        if (received <= 0) {
            return false;
        }
        totalRead += static_cast<std::size_t>(received);
    }
    return true;
}

// Reads up to and including the blank line that ends an HTTP header block.
// Capped so a server that never sends one cannot grow the buffer forever.
// `leftoverOut` matters more than it looks.
std::string recv_http_header_block(SOCKET socketHandle, std::string* leftoverOut)
{
    std::string buffer;
    buffer.reserve(1024);
    char chunk[512]{};

    while (buffer.find("\r\n\r\n") == std::string::npos) {
        const int received = recv(socketHandle, chunk, static_cast<int>(sizeof(chunk)), 0);
        if (received <= 0) {
            break;
        }
        buffer.append(chunk, chunk + received);
        if (buffer.size() > 8192) {
            break;
        }
    }

    if (leftoverOut != nullptr) {
        leftoverOut->clear();
        const std::size_t end = buffer.find("\r\n\r\n");
        if (end != std::string::npos) {
            const std::size_t bodyStart = end + 4;
            leftoverOut->assign(buffer, bodyStart, buffer.size() - bodyStart);
            buffer.resize(bodyStart);
        }
    }

    return buffer;
}
std::string websocket_mask_payload(const std::string& payload, const std::array<unsigned char, 4>& mask)
{
    std::string masked = payload;
    for (std::size_t index = 0; index < masked.size(); ++index) {
        masked[index] = static_cast<char>(masked[index] ^ mask[index % 4]);
    }
    return masked;
}

namespace {

// One masked frame of either kind. The pong and the text frame were two
// copies of this, and the pong's copy had no 64-bit length branch (sweep,
// 27 Sep 2026).
bool send_websocket_frame(SOCKET socketHandle, unsigned char opcode, const std::string& payload)
{
    std::array<unsigned char, 4> mask{};
    std::random_device device;
    for (unsigned char& byte : mask) {
        byte = static_cast<unsigned char>(device());
    }

    std::string frame;
    frame.push_back(static_cast<char>(0x80 | opcode));
    if (payload.size() < 126) {
        frame.push_back(static_cast<char>(0x80 | payload.size()));
    } else if (payload.size() <= 0xFFFF) {
        frame.push_back(static_cast<char>(0x80 | 126));
        frame.push_back(static_cast<char>((payload.size() >> 8) & 0xFF));
        frame.push_back(static_cast<char>(payload.size() & 0xFF));
    } else {
        frame.push_back(static_cast<char>(0x80 | 127));
        for (int shift = 7; shift >= 0; --shift) {
            frame.push_back(static_cast<char>((static_cast<unsigned long long>(payload.size()) >> (shift * 8)) & 0xFF));
        }
    }

    frame.append(reinterpret_cast<const char*>(mask.data()), mask.size());
    frame.append(websocket_mask_payload(payload, mask));
    return send_all(socketHandle, frame.data(), frame.size());
}

}  // namespace

bool send_websocket_pong(SOCKET socketHandle, const std::string& payload)
{
    return send_websocket_frame(socketHandle, 0x0A, payload);
}

bool send_websocket_text_frame(SOCKET socketHandle, const std::string& payload)
{
    return send_websocket_frame(socketHandle, 0x01, payload);
}
}  // namespace cs
