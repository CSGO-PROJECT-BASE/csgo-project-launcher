#pragma once

// Uploading clips to YouTube and TikTok (19 Nov 2026): the plain text rules
// the launcher and the host share. No Windows in here, so the tests and the
// Linux syntax check use the same code.
//
// HOW IT FITS TOGETHER
//
//   * The player connects an account from the launcher's Socials page. The
//     launcher opens the site's sign-in page in the player's own browser and
//     listens on 127.0.0.1 for the site to send them back (both sites allow
//     this for desktop apps, with PKCE).
//   * The launcher hands the one-time code to the host, which swaps it for a
//     key using our app's secret. The secret never leaves the host. The host
//     does not keep the player's key.
//   * The launcher keeps the key on the player's own PC, locked with Windows
//     (video_upload.cpp), and uploads the clip straight from the PC to
//     YouTube or TikTok. The video never goes through our servers.
//
// The app keys live in csgo_project_video_upload.cfg beside the host.

#include <cstdint>
#include <string>

namespace cs {
namespace video_upload {

// The app keys from csgo_project_video_upload.cfg beside the host.
struct Keys {
    std::string googleClientId;
    std::string googleClientSecret;
    std::string tiktokClientKey;
    std::string tiktokClientSecret;
};

inline std::string trim_line(std::string line)
{
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
        line.pop_back();
    }
    std::size_t start = 0;
    while (start < line.size() && (line[start] == ' ' || line[start] == '\t')) {
        ++start;
    }
    return line.substr(start);
}

// Reads the YouTube and TikTok keys from their file.
inline Keys parse_keys(const std::string& text)
{
    Keys keys;
    std::size_t from = 0;
    while (from <= text.size()) {
        std::size_t to = text.find('\n', from);
        if (to == std::string::npos) {
            to = text.size();
        }
        const std::string line = trim_line(text.substr(from, to - from));
        from = to + 1;
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const std::size_t equals = line.find('=');
        if (equals == std::string::npos) {
            continue;
        }
        const std::string key = trim_line(line.substr(0, equals));
        const std::string value = trim_line(line.substr(equals + 1));
        if (key == "google_client_id") {
            keys.googleClientId = value;
        } else if (key == "google_client_secret") {
            keys.googleClientSecret = value;
        } else if (key == "tiktok_client_key") {
            keys.tiktokClientKey = value;
        } else if (key == "tiktok_client_secret") {
            keys.tiktokClientSecret = value;
        }
    }
    return keys;
}

inline const char* keys_file_template()
{
    return "# Uploading clips to YouTube and TikTok from the launcher (19 Nov 2026).\n"
           "# Fill these in from the Google Cloud console and TikTok for Developers.\n"
           "# The steps are in UPDATE STEPS 19 Nov 2026 - clip uploads to YouTube and TikTok.md.\n"
           "# Leave a pair empty and that site's Connect button says it is not set up yet.\n"
           "# The secrets stay on the host: players' launchers never see them.\n"
           "google_client_id=\n"
           "google_client_secret=\n"
           "tiktok_client_key=\n"
           "tiktok_client_secret=\n";
}

inline bool provider_ok(const std::string& provider)
{
    return provider == "youtube" || provider == "tiktok";
}

// Percent-encoding for a form body or a web address part.
inline std::string url_encode(const std::string& text)
{
    static const char* const kHex = "0123456789ABCDEF";
    std::string out;
    for (const char raw : text) {
        const unsigned char c = static_cast<unsigned char>(raw);
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 15]);
        }
    }
    return out;
}

// Turns a web address' special signs back into letters.
inline std::string url_decode(const std::string& text)
{
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '+') {
            out.push_back(' ');
        } else if (c == '%' && i + 2 < text.size()) {
            const auto digit = [](char h) -> int {
                if (h >= '0' && h <= '9') return h - '0';
                if (h >= 'a' && h <= 'f') return h - 'a' + 10;
                if (h >= 'A' && h <= 'F') return h - 'A' + 10;
                return -1;
            };
            const int high = digit(text[i + 1]);
            const int low = digit(text[i + 2]);
            if (high < 0 || low < 0) {
                out.push_back(c);
                continue;
            }
            out.push_back(static_cast<char>(high * 16 + low));
            i += 2;
        } else {
            out.push_back(c);
        }
    }
    return out;
}

// One value from "a=1&b=2" (the part after '?'), decoded. Empty when absent.
inline std::string query_value(const std::string& query, const std::string& key)
{
    std::size_t from = 0;
    while (from <= query.size()) {
        std::size_t to = query.find('&', from);
        if (to == std::string::npos) {
            to = query.size();
        }
        const std::string piece = query.substr(from, to - from);
        from = to + 1;
        const std::size_t equals = piece.find('=');
        if (equals != std::string::npos && piece.substr(0, equals) == key) {
            return url_decode(piece.substr(equals + 1));
        }
    }
    return std::string();
}

// Turns bytes into the base64 form used in web addresses.
inline std::string base64url(const std::uint8_t* data, std::size_t size)
{
    static const char* const kAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    std::size_t i = 0;
    while (i + 2 < size) {
        const std::uint32_t n = (data[i] << 16) | (data[i + 1] << 8) | data[i + 2];
        out.push_back(kAlphabet[(n >> 18) & 63]);
        out.push_back(kAlphabet[(n >> 12) & 63]);
        out.push_back(kAlphabet[(n >> 6) & 63]);
        out.push_back(kAlphabet[n & 63]);
        i += 3;
    }
    if (size - i == 1) {
        const std::uint32_t n = data[i] << 16;
        out.push_back(kAlphabet[(n >> 18) & 63]);
        out.push_back(kAlphabet[(n >> 12) & 63]);
    } else if (size - i == 2) {
        const std::uint32_t n = (data[i] << 16) | (data[i + 1] << 8);
        out.push_back(kAlphabet[(n >> 18) & 63]);
        out.push_back(kAlphabet[(n >> 12) & 63]);
        out.push_back(kAlphabet[(n >> 6) & 63]);
    }
    return out;
}

inline std::string hex_lower(const std::uint8_t* data, std::size_t size)
{
    static const char* const kHex = "0123456789abcdef";
    std::string out;
    for (std::size_t i = 0; i < size; ++i) {
        out.push_back(kHex[data[i] >> 4]);
        out.push_back(kHex[data[i] & 15]);
    }
    return out;
}

// The address of the redirect the launcher listens on. Both sites get the
// same shape. TikTok must have http://127.0.0.1:*/callback/ registered.
inline std::string redirect_uri(int port)
{
    return "http://127.0.0.1:" + std::to_string(port) + "/callback/";
}

// The sign-in page. `challenge` is already worked out for the site: Google
// wants base64url of the SHA-256, TikTok wants it in lowercase hex.
inline std::string authorize_url(const std::string& provider, const std::string& clientId, const std::string& redirect,
                                 const std::string& state, const std::string& challenge)
{
    if (provider == "youtube") {
        return "https://accounts.google.com/o/oauth2/v2/auth?client_id=" + url_encode(clientId) +
               "&redirect_uri=" + url_encode(redirect) + "&response_type=code" +
               "&scope=" + url_encode("https://www.googleapis.com/auth/youtube.upload") +
               "&access_type=offline&prompt=consent&state=" + url_encode(state) +
               "&code_challenge=" + url_encode(challenge) + "&code_challenge_method=S256";
    }
    return "https://www.tiktok.com/v2/auth/authorize/?client_key=" + url_encode(clientId) +
           "&scope=" + url_encode("user.info.basic,video.upload") + "&response_type=code" +
           "&redirect_uri=" + url_encode(redirect) + "&state=" + url_encode(state) +
           "&code_challenge=" + url_encode(challenge) + "&code_challenge_method=S256";
}

// The form the host sends to the site's token address, and that address.
inline std::string token_url(const std::string& provider)
{
    return provider == "youtube" ? "https://oauth2.googleapis.com/token" : "https://open.tiktokapis.com/v2/oauth/token/";
}

inline std::string token_form_for_code(const std::string& provider, const Keys& keys, const std::string& code,
                                       const std::string& verifier, const std::string& redirect)
{
    if (provider == "youtube") {
        return "client_id=" + url_encode(keys.googleClientId) + "&client_secret=" + url_encode(keys.googleClientSecret) +
               "&code=" + url_encode(code) + "&code_verifier=" + url_encode(verifier) +
               "&grant_type=authorization_code&redirect_uri=" + url_encode(redirect);
    }
    return "client_key=" + url_encode(keys.tiktokClientKey) + "&client_secret=" + url_encode(keys.tiktokClientSecret) +
           "&code=" + url_encode(code) + "&code_verifier=" + url_encode(verifier) +
           "&grant_type=authorization_code&redirect_uri=" + url_encode(redirect);
}

inline std::string token_form_for_refresh(const std::string& provider, const Keys& keys, const std::string& refresh)
{
    if (provider == "youtube") {
        return "client_id=" + url_encode(keys.googleClientId) + "&client_secret=" + url_encode(keys.googleClientSecret) +
               "&refresh_token=" + url_encode(refresh) + "&grant_type=refresh_token";
    }
    return "client_key=" + url_encode(keys.tiktokClientKey) + "&client_secret=" + url_encode(keys.tiktokClientSecret) +
           "&refresh_token=" + url_encode(refresh) + "&grant_type=refresh_token";
}

// TikTok's upload in pieces (media transfer guide): each piece 5 to 64 MB,
// the count rounded down, the leftover bytes added to the last piece (which
// may be up to 128 MB). A file under 5 MB is one piece.
struct ChunkPlan {
    std::uint64_t chunkSize = 0;
    std::uint64_t count = 0;
};

inline ChunkPlan tiktok_chunk_plan(std::uint64_t size)
{
    constexpr std::uint64_t kMin = 5ULL * 1024 * 1024;
    constexpr std::uint64_t kChunk = 10ULL * 1024 * 1024;
    ChunkPlan plan;
    if (size == 0) {
        return plan;
    }
    if (size < kMin) {
        plan.chunkSize = size;
        plan.count = 1;
        return plan;
    }
    plan.chunkSize = size < kChunk ? size : kChunk;
    plan.count = size / plan.chunkSize;
    return plan;
}

// The byte range of piece `index` (0-based) under a plan: [first, last].
inline void tiktok_chunk_range(const ChunkPlan& plan, std::uint64_t size, std::uint64_t index, std::uint64_t& first,
                               std::uint64_t& last)
{
    first = index * plan.chunkSize;
    last = index + 1 == plan.count ? size - 1 : first + plan.chunkSize - 1;
}

// YouTube refuses < and > in titles and descriptions, and caps them at 100
// and 5000 characters. Cut on a whole UTF-8 character.
inline std::string youtube_text(const std::string& text, std::size_t maxBytes)
{
    std::string out;
    for (const char c : text) {
        if (c == '<' || c == '>' || (static_cast<unsigned char>(c) < 32 && c != '\n')) {
            continue;
        }
        out.push_back(c);
    }
    if (out.size() > maxBytes) {
        std::size_t cut = maxBytes;
        while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) {
            --cut;
        }
        out.resize(cut);
    }
    return out;
}

}  // namespace video_upload
}  // namespace cs
