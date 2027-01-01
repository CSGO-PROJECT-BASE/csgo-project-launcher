#include "discord_status.hpp"

// ---------------------------------------------------------------------------
// Rich Presence, spoken directly to the Discord desktop client.
//
// WHY THERE IS NO SDK HERE. src/discord.cpp is written against the Discord
// Social SDK, and it has never run: CMake excludes it unless discordpp.h is
// present, that header is not in this repository, and getting it means a
// download, a licence, a .lib to link and a .dll to ship beside the launcher
// -- for every build machine, forever. It also drags in an SDK built for voice
// and friends lists, none of which this launcher uses, and whose Rich Presence
// call may require an authenticated session that the launcher deliberately
// never establishes.
//
// So this talks to Discord the way Rich Presence has always worked, and the
// way every third-party presence library still does: a named pipe the Discord
// desktop client opens on the local machine, and small framed JSON messages
// over it. No SDK, no download, no DLL, no extra file to ship. The protocol is
// four things wide:
//
//   pipe     \\.\pipe\discord-ipc-0 .. -9   (whichever answers; several
//            Discord installs can run at once, hence the range)
//   frame    int32 opcode, int32 length, then that many bytes of JSON,
//            both integers little-endian
//   opcode 0 HANDSHAKE -- {"v":1,"client_id":"..."}
//   opcode 1 FRAME     -- {"cmd":"SET_ACTIVITY","nonce":"...","args":{...}}
//
// Nothing here needs the client secret, an access token or a player to
// authorise anything. Rich Presence is local: the launcher tells the Discord
// running on the same machine what to show, and Discord decides whether the
// player has that switched on.
//
// src/discord.cpp is left alone. If the Social SDK is ever wanted -- for voice,
// which this protocol genuinely cannot do -- it is still there.
//
// This file is Windows-only in practice, which the launcher already is.
// ---------------------------------------------------------------------------

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace cs {
namespace discord_status {

namespace {

/**
 * The CS:GO Project Discord application's CLIENT ID.
 *
 * Public by design -- it is in the OAuth URL every player is shown, and it is
 * what tells Discord which application's name and artwork to put on the
 * presence. The client SECRET is a different thing entirely and never appears
 * in the launcher; see cogs/discord_link.py in the bot, which is where the
 * secret lives and why the OAuth exchange happens there.
 *
 * Matches CSGO_PROJECT_DISCORD_APPLICATION_ID in src/discord.hpp.
 */
constexpr const char* kApplicationId = "0";  // your own Discord application id

/** Discord's own frame opcodes. Only two of them are used. */
constexpr std::uint32_t kOpHandshake = 0;
constexpr std::uint32_t kOpFrame = 1;

/**
 * The floor between two presence updates.
 *
 * Discord rate-limits SET_ACTIVITY, and exceeding it gets the connection
 * dropped rather than the update queued. The caller is already fingerprinted
 * so it only asks when something changed, but a veto can change several times
 * in a few seconds and a player bouncing in and out of a party can change it
 * faster than that. Updates inside the window are COALESCED, not dropped: the
 * latest state is kept and sent when the window opens, so the presence is
 * never wrong, only occasionally a couple of seconds late.
 */
constexpr auto kMinUpdateInterval = std::chrono::seconds(3);

/** How often the pump wakes: to reconnect, to drain, to send a pending state. */
constexpr int kPumpIntervalMs = 250;

/**
 * IDLE COST (28 Sep 2026). The pump used to wake four times a second for the
 * whole life of the launcher, and with Discord closed each wake tried to open
 * all ten discord-ipc pipes -- forty failed opens a second, for nothing. It now
 * sleeps until there is something to do: a new state to show wakes it at once
 * (see want), a coalesced update wakes it when its window opens, Discord is
 * looked for every two seconds while it is closed, and an open connection is
 * drained once a second (Discord's replies are tiny; nothing fills up).
 */
constexpr int kReconnectIntervalMs = 2000;
constexpr int kDrainIntervalMs = 1000;

/** Escapes a string for a JSON string literal. */
std::string json_escape(const std::string& value)
{
    std::string out;
    out.reserve(value.size() + 8);
    for (const unsigned char c : value) {
        switch (c) {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                // Control characters must be escaped or the frame is invalid
                // JSON and Discord closes the pipe on us. A player name is
                // arbitrary bytes and this is the only thing standing between
                // one of them and a presence that silently stops working.
                char buffer[7];
                std::snprintf(buffer, sizeof(buffer), "\\u%04X", c);
                out += buffer;
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    return out;
}

/**
 * Discord's field limit is 128 bytes. Truncated here rather than left to
 * Discord, which rejects the whole frame rather than trimming the field.
 */
std::string clamp_field(const std::string& value, std::size_t maxLength = 128)
{
    if (value.size() <= maxLength) {
        return value;
    }
    // Back off to a UTF-8 boundary so a multi-byte character is never cut in
    // half -- half a character is invalid UTF-8, and Discord rejects the frame
    // exactly as it would for bad JSON.
    std::size_t cut = maxLength;
    while (cut > 0 && (static_cast<unsigned char>(value[cut]) & 0xC0) == 0x80) {
        --cut;
    }
    return value.substr(0, cut);
}

/**
 * Where the presence pictures and the two buttons point (19 Nov 2026).
 *
 * Discord takes a web address for a Rich Presence picture, so nothing has to
 * be uploaded to the Discord developer page: the pictures live on the
 * website, in assets/presence (one 512 x 512 picture per map) and the logo in
 * assets/icons. A picture that is missing just shows blank; it never stops
 * the rest of the presence.
 */
constexpr const char* kWebsite = "https://example.com";
constexpr const char* kDiscordInvite = "https://discord.gg/your-invite";
constexpr const char* kLogoPicture = "https://example.com/assets/icons/favicon-512.png";

/** Maps that have a picture in assets/presence, by file name. */
constexpr const char* kMapsWithPicture[] = {
    "ancient", "anubis",    "cache",     "cobblestone", "dust2", "inferno", "lake",
    "mirage",  "nuke",      "overpass",  "shortdust",   "shortnuke", "train", "vertigo",
};

/** "Dust 2" -> "dust2", "de_mirage" -> "mirage". Empty when there is no picture. */
std::string map_picture(const std::string& map)
{
    std::string slug;
    std::string name = map;
    if (name.rfind("de_", 0) == 0 || name.rfind("cs_", 0) == 0) {
        name = name.substr(3);
    }
    for (const unsigned char c : name) {
        if (c >= 'A' && c <= 'Z') {
            slug.push_back(static_cast<char>(c - 'A' + 'a'));
        } else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            slug.push_back(static_cast<char>(c));
        }
    }
    if (slug == "cbble") {
        slug = "cobblestone";
    }
    for (const char* known : kMapsWithPicture) {
        if (slug == known) {
            return std::string(kWebsite) + "/assets/presence/" + slug + ".jpg";
        }
    }
    return std::string();
}

/** Everything the presence can say, in one value that is cheap to compare. */
struct Activity {
    std::string details;
    std::string state;
    long long startedAt = 0;      // unix seconds; 0 = no elapsed timer
    std::string partyId;
    int partySize = 0;
    int partyMax = 0;
    std::string largeImage;       // web address; empty = the logo
    std::string largeText;
    std::string smallImage;       // web address; empty = none
    std::string smallText;
    bool cleared = true;          // true = show nothing at all

    bool operator==(const Activity& other) const
    {
        return details == other.details && state == other.state &&
               startedAt == other.startedAt && partyId == other.partyId &&
               partySize == other.partySize && partyMax == other.partyMax &&
               largeImage == other.largeImage && largeText == other.largeText &&
               smallImage == other.smallImage && smallText == other.smallText &&
               cleared == other.cleared;
    }
    bool operator!=(const Activity& other) const { return !(*this == other); }
};

/** The activity object, as Discord's SET_ACTIVITY wants it. */
std::string activity_json(const Activity& activity)
{
    if (activity.cleared) {
        return "null";
    }
    std::string json = "{";
    json += "\"details\":\"" + json_escape(clamp_field(activity.details)) + "\"";
    json += ",\"state\":\"" + json_escape(clamp_field(activity.state)) + "\"";
    if (activity.startedAt > 0) {
        json += ",\"timestamps\":{\"start\":" + std::to_string(activity.startedAt) + "}";
    }

    // The pictures. Web addresses can be up to 256 characters, not 128.
    const std::string large = activity.largeImage.empty() ? std::string(kLogoPicture)
                                                          : activity.largeImage;
    json += ",\"assets\":{\"large_image\":\"" + json_escape(clamp_field(large, 256)) + "\"";
    json += ",\"large_text\":\"" +
            json_escape(clamp_field(activity.largeText.empty() ? std::string("CS:GO Project")
                                                               : activity.largeText)) + "\"";
    if (!activity.smallImage.empty()) {
        json += ",\"small_image\":\"" + json_escape(clamp_field(activity.smallImage, 256)) + "\"";
        if (!activity.smallText.empty()) {
            json += ",\"small_text\":\"" + json_escape(clamp_field(activity.smallText)) + "\"";
        }
    }
    json += "}";

    if (activity.partyMax > 0) {
        json += ",\"party\":{\"id\":\"" +
                json_escape(clamp_field(activity.partyId.empty()
                                            ? std::string("csgo-project-party")
                                            : activity.partyId, 64)) +
                "\",\"size\":[" + std::to_string(activity.partySize > 0 ? activity.partySize : 1) +
                "," + std::to_string(activity.partyMax) + "]}";
    }

    // Two buttons under the presence, so anyone who sees it can get the game
    // or find the community. Discord does not show a player their OWN
    // buttons, only everyone else; that is Discord, not a fault here.
    json += ",\"buttons\":[{\"label\":\"Play CSGO Project\",\"url\":\"";
    json += kWebsite;
    json += "\"},{\"label\":\"Join the Discord\",\"url\":\"";
    json += kDiscordInvite;
    json += "\"}]";
    json += "}";
    return json;
}

// -- The pipe --------------------------------------------------------------

HANDLE g_pipe = INVALID_HANDLE_VALUE;

bool pipe_connected()
{
    return g_pipe != INVALID_HANDLE_VALUE;
}

void pipe_close()
{
    if (g_pipe != INVALID_HANDLE_VALUE) {
        CloseHandle(g_pipe);
        g_pipe = INVALID_HANDLE_VALUE;
    }
}

/** One frame out. False means the pipe died; the caller drops it and retries. */
bool pipe_write(std::uint32_t opcode, const std::string& payload)
{
    if (!pipe_connected()) {
        return false;
    }
    std::vector<char> frame(8 + payload.size());
    const std::uint32_t length = static_cast<std::uint32_t>(payload.size());
    // Little-endian by hand rather than memcpy of a uint32: every Windows
    // target this builds for is little-endian, but writing it out says what
    // the wire format IS rather than relying on the host's byte order being
    // the same thing.
    frame[0] = static_cast<char>(opcode & 0xFF);
    frame[1] = static_cast<char>((opcode >> 8) & 0xFF);
    frame[2] = static_cast<char>((opcode >> 16) & 0xFF);
    frame[3] = static_cast<char>((opcode >> 24) & 0xFF);
    frame[4] = static_cast<char>(length & 0xFF);
    frame[5] = static_cast<char>((length >> 8) & 0xFF);
    frame[6] = static_cast<char>((length >> 16) & 0xFF);
    frame[7] = static_cast<char>((length >> 24) & 0xFF);
    if (!payload.empty()) {
        std::memcpy(frame.data() + 8, payload.data(), payload.size());
    }

    DWORD written = 0;
    if (!WriteFile(g_pipe, frame.data(), static_cast<DWORD>(frame.size()), &written, nullptr) ||
        written != frame.size()) {
        pipe_close();
        return false;
    }
    return true;
}

/**
 * Throws away whatever Discord has sent us.
 *
 * NOT OPTIONAL, even though nothing here reads the replies. Discord answers
 * every frame, and a pipe nobody drains fills up and then blocks the next
 * write -- on the pump thread, forever. PeekNamedPipe first so this never
 * blocks when there is nothing waiting.
 */
void pipe_drain()
{
    if (!pipe_connected()) {
        return;
    }
    for (;;) {
        DWORD available = 0;
        if (!PeekNamedPipe(g_pipe, nullptr, 0, nullptr, &available, nullptr)) {
            pipe_close();
            return;
        }
        if (available == 0) {
            return;
        }
        char buffer[1024];
        DWORD read = 0;
        const DWORD want = available > sizeof(buffer) ? sizeof(buffer) : available;
        if (!ReadFile(g_pipe, buffer, want, &read, nullptr) || read == 0) {
            pipe_close();
            return;
        }
    }
}

/**
 * Opens whichever discord-ipc pipe answers and says hello.
 *
 * Ten of them because Discord numbers its pipes, and a machine running both
 * Discord and Discord PTB (or one that restarted without releasing the first)
 * will have the low numbers taken. Every presence library walks the same range.
 */
bool pipe_connect()
{
    for (int index = 0; index < 10; ++index) {
        wchar_t name[64];
        swprintf(name, 64, L"\\\\.\\pipe\\discord-ipc-%d", index);
        const HANDLE handle = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                          OPEN_EXISTING, 0, nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
            continue;
        }
        g_pipe = handle;
        const std::string handshake =
            std::string("{\"v\":1,\"client_id\":\"") + kApplicationId + "\"}";
        if (!pipe_write(kOpHandshake, handshake)) {
            continue;  // pipe_write closed it; try the next number
        }
        return true;
    }
    return false;
}

// -- State shared with the launcher ---------------------------------------

std::mutex g_mutex;
std::thread g_pump;
std::atomic<bool> g_stop{false};
std::atomic<bool> g_started{false};
/** True once a handshake has gone out. What running() reports. */
std::atomic<bool> g_live{false};

Activity g_wanted;      // what the launcher last asked for
Activity g_published;   // what Discord was last actually told
std::chrono::steady_clock::time_point g_lastPublish{};

/** The rating line, which rides on every state. */
std::string g_rank;
int g_rating = 0;

/** "B2 • SR 2184", or empty before there is a rating (and in placements). */
std::string rank_line()
{
    if (g_rating <= 0) {
        return std::string();
    }
    return (g_rank.empty() ? std::string("Unranked") : g_rank) +
           " • SR " + std::to_string(g_rating);
}

/** "B2 • SR 2184", or `fallback` when there is no rating yet. */
std::string rank_or(const std::string& fallback)
{
    const std::string line = rank_line();
    return line.empty() ? fallback : line;
}

/** "wingman" -> "Wingman" and so on. Anything unknown is Competitive. */
std::string mode_label(const std::string& mode)
{
    if (mode == "wingman") {
        return "Wingman";
    }
    // The team queue is only used for Major matches since the old League
    // closed (24 Dec 2026).
    if (mode == "league" || mode == "team") {
        return "Major match";
    }
    if (mode == "major") {
        return "Major";
    }
    if (mode == "cup") {
        return "Cup";
    }
    return "Competitive";
}

/**
 * WHAT THE LAUNCHER LAST SAID, kept so the presence can be rebuilt.
 *
 * 19 Nov 2026: set_rating used to only store the new rating and wait for the
 * next set_* call to show it. But web_view_host only calls set_* when the
 * player's state CHANGES, so a player sitting in the launcher kept
 * "Competitive" (no rating) for the whole session: the rating arrived a
 * moment after the first set_launcher and nothing ever asked again. Keeping
 * the last call here means a new rating is shown straight away.
 */
enum class Kind { None, Launcher, Party, Queueing, MatchFound, InGame };
struct LastCall {
    Kind kind = Kind::None;
    std::string mode;
    std::string map;
    std::string score;
    std::string kad;
    std::string partyId;
    int partySize = 0;
    int partyMax = 0;
    long long startedAt = 0;
};
LastCall g_last;

/** Builds what Discord should show from the last call and the rating. */
Activity build(const LastCall& last)
{
    Activity activity;
    const std::string rank = rank_line();
    // The logo as the small picture, with the rank when the player hovers
    // over it, whenever the big picture is a map.
    switch (last.kind) {
    case Kind::None:
    case Kind::Launcher:
        activity.details = "In the launcher";
        activity.state = rank_or("Ready to play");
        break;
    case Kind::Party:
        activity.details = "In a party";
        activity.state = rank_or("Waiting to queue");
        activity.partyId = last.partyId;
        activity.partySize = last.partySize;
        activity.partyMax = last.partyMax;
        break;
    case Kind::Queueing:
        activity.details = "Searching • " + mode_label(last.mode);
        activity.state = rank_or("Looking for a match");
        activity.startedAt = last.startedAt;
        activity.partyId = last.partyId;
        activity.partySize = last.partySize;
        activity.partyMax = last.partyMax;
        break;
    case Kind::MatchFound:
        activity.details = "Match found • " + mode_label(last.mode);
        activity.state = "Accepting the match";
        break;
    case Kind::InGame: {
        const std::string mode = mode_label(last.mode);
        if (!last.score.empty()) {
            // "Mirage • Team the owner 7 - 5 Team Darek". The mode moves to the
            // picture's hover text: Discord cuts long lines short on a
            // profile, and the score is the part people want to see.
            activity.details = last.map.empty() ? last.score : (last.map + " • " + last.score);
        } else if (!last.map.empty()) {
            activity.details = mode + " • " + last.map;
        } else {
            // In a lobby, before one map is left.
            activity.details = mode + " • Map veto";
        }
        // "K/A/D 12 / 3 / 8 • B2 • SR 2184"
        std::string state = last.kad;
        if (!rank.empty()) {
            state += state.empty() ? rank : (" • " + rank);
        }
        activity.state = state.empty() ? mode : state;
        activity.startedAt = last.startedAt;
        activity.largeImage = map_picture(last.map);
        activity.largeText = last.map.empty() ? mode : (last.map + " • " + mode);
        if (!activity.largeImage.empty()) {
            activity.smallImage = kLogoPicture;
            activity.smallText = rank.empty() ? std::string("CS:GO Project") : rank;
        }
        break;
    }
    }
    return activity;
}

/** Wakes the pump early. Set with g_mutex held. */
std::condition_variable g_wake;
bool g_nudged = false;

/** Called with g_mutex held, by every set_* below. */
void want(Activity activity)
{
    activity.cleared = false;
    g_wanted = std::move(activity);
    // The pump sends it now rather than on its next scheduled wake.
    g_nudged = true;
    g_wake.notify_one();
}

// THE PIPE IS THE PUMP'S ALONE, and is used WITHOUT g_mutex (sweep, 27 Sep
// 2026). The pump used to hold g_mutex across WriteFile on Discord's pipe,
// which blocks for as long as Discord is not reading -- and every set_* call
// waits on g_mutex, including the matchmaking poll's, so a Discord that hung
// froze the queue, the ready-check sound and the match-found alert with it.
// Only the pump touches g_pipe, g_published and g_lastPublish while it runs
// (start() sets them before the thread exists, stop() after joining it), so
// the lock is now held only to copy what the launcher wants shown.
// Returns how long the pump may sleep before it next has something to do.
std::chrono::milliseconds pump_once()
{
    Activity wanted;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        wanted = g_wanted;
    }
    {
        {
            if (!pipe_connected()) {
                // Discord may not be running yet, or may have restarted under
                // us. Retrying every pass is cheap -- CreateFileW on a pipe
                // that does not exist fails immediately -- and it means the
                // player can start Discord after the launcher and still get
                // their presence.
                if (pipe_connect()) {
                    g_live.store(true);
                    // Whatever we last wanted has to go out again: the new
                    // connection knows nothing about the old one.
                    g_published = Activity{};
                    g_lastPublish = {};
                } else {
                    g_live.store(false);
                }
            }

            if (pipe_connected()) {
                pipe_drain();

                const auto now = std::chrono::steady_clock::now();
                if (wanted != g_published && now - g_lastPublish >= kMinUpdateInterval) {
                    const std::string frame =
                        std::string("{\"cmd\":\"SET_ACTIVITY\",\"nonce\":\"cs-") +
                        std::to_string(static_cast<unsigned long long>(
                            std::chrono::duration_cast<std::chrono::milliseconds>(
                                now.time_since_epoch()).count())) +
                        "\",\"args\":{\"pid\":" + std::to_string(GetCurrentProcessId()) +
                        ",\"activity\":" + activity_json(wanted) + "}}";
                    if (pipe_write(kOpFrame, frame)) {
                        g_published = wanted;
                        g_lastPublish = now;
                    } else {
                        g_live.store(false);
                    }
                }
            }
        }
    }

    if (!pipe_connected()) {
        return std::chrono::milliseconds(kReconnectIntervalMs);
    }
    if (wanted != g_published) {
        // Held back by the rate limit: wake exactly when the window opens.
        const auto open = g_lastPublish + kMinUpdateInterval - std::chrono::steady_clock::now();
        const auto untilOpen = std::chrono::duration_cast<std::chrono::milliseconds>(open);
        if (untilOpen.count() <= 0) {
            return std::chrono::milliseconds(kPumpIntervalMs);
        }
        return std::min(untilOpen + std::chrono::milliseconds(1),
                        std::chrono::milliseconds(kDrainIntervalMs));
    }
    return std::chrono::milliseconds(kDrainIntervalMs);
}

void pump()
{
    while (!g_stop.load()) {
        std::chrono::milliseconds sleep(kPumpIntervalMs);
        // Rich Presence is decoration: nothing in it may close the launcher.
        try {
            sleep = pump_once();
        } catch (...) {
        }
        std::unique_lock<std::mutex> lock(g_mutex);
        g_wake.wait_for(lock, sleep, []() { return g_stop.load() || g_nudged; });
        g_nudged = false;
    }
}

}  // namespace

bool available()
{
    // Always. There is nothing to be missing any more -- that was the whole
    // point of dropping the SDK.
    return true;
}

bool running()
{
    return g_live.load();
}

void start()
{
    if (g_started.exchange(true)) {
        return;
    }
    g_stop.store(false);
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_wanted = Activity{};
        g_published = Activity{};
    }
    // The connection is made ON the pump rather than here: Discord may not be
    // running yet, and a launcher that only shows presence when Discord
    // happened to start first would look broken to half the people using it.
    g_pump = std::thread(pump);
}

// Stops showing a status.
void stop()
{
    if (!g_started.exchange(false)) {
        return;
    }
    {
        // Under the lock, so the pump cannot miss the wake between checking
        // for it and going to sleep.
        std::lock_guard<std::mutex> lock(g_mutex);
        g_stop.store(true);
    }
    g_wake.notify_all();
    if (g_pump.joinable()) {
        g_pump.join();
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    if (pipe_connected()) {
        // Clear the activity on the way out. Without this the player is shown
        // as playing CS:GO Project until Discord notices the pipe closed,
        // which is not immediate.
        const std::string frame =
            std::string("{\"cmd\":\"SET_ACTIVITY\",\"nonce\":\"cs-stop\",\"args\":{\"pid\":") +
            std::to_string(GetCurrentProcessId()) + ",\"activity\":null}}";
        pipe_write(kOpFrame, frame);
        pipe_close();
    }
    g_live.store(false);
}

// The player's rating, shown on every state. `rank` may be empty, which reads as
// "Unranked" -- the launcher has no rank ladder in C++, only in the front end,
// so an empty rank here is the ordinary case rather than a missing value.
void set_rating(const std::string& rank, int skillRating)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_rank == rank && g_rating == skillRating) {
        return;  // the caller is a poll loop; unchanged is not an update
    }
    g_rank = rank;
    g_rating = skillRating;
    // Show it now, on whatever the player is doing (see LastCall).
    if (g_last.kind != Kind::None) {
        want(build(g_last));
    }
}

void set_launcher()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    g_last = LastCall{};
    g_last.kind = Kind::Launcher;
    want(build(g_last));
}

void set_party(const std::string& partyId, int size, int maxSize)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    g_last = LastCall{};
    g_last.kind = Kind::Party;
    g_last.partyId = partyId;
    g_last.partySize = size;
    g_last.partyMax = maxSize;
    want(build(g_last));
}

// Searching for a match. `mode` is the queue's mode ("competitive", "wingman",
// "league", "major", "cup"; anything else reads as Competitive). `startedAtUnix`
// is when the search began on THIS PC's clock, and drives Discord's elapsed
// timer, so the profile shows how long the player has been searching. 0 = no
// timer.
void set_queueing(const std::string& mode, long long startedAtUnix, const std::string& partyId,
                  int partySize, int partyMax)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    g_last = LastCall{};
    g_last.kind = Kind::Queueing;
    g_last.mode = mode;
    g_last.startedAt = startedAtUnix;
    g_last.partyId = partyId;
    g_last.partySize = partySize;
    g_last.partyMax = partyMax;
    want(build(g_last));
}

void set_match_found(const std::string& mode)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    g_last = LastCall{};
    g_last.kind = Kind::MatchFound;
    g_last.mode = mode;
    want(build(g_last));
}

// In a match. `startedAtUnix` drives Discord's own elapsed-time counter, so it
// must be when the MATCH started rather than when this call was made --
// otherwise the timer restarts every time anything else about the activity
// changes. `score` ("Team the owner 7 - 5 Team Darek", never CT or T) and `kad`
// ("K/A/D 12 / 3 / 8") come from the game itself (see game_state_feed.hpp).
void set_in_game(const std::string& map, const std::string& score,
                 const std::string& matchId, long long startedAtUnix,
                 const std::string& kad, const std::string& mode)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    g_last = LastCall{};
    g_last.kind = Kind::InGame;
    g_last.mode = mode;
    g_last.map = map;
    g_last.score = score;
    g_last.kad = kad;
    g_last.startedAt = startedAtUnix;
    // The match id is not shown. It is the lobby's, it means nothing to anyone
    // reading a Discord profile, and a party id built from it would make every
    // player in the match look like one party of one.
    (void)matchId;
    want(build(g_last));
}

}  // namespace discord_status
}  // namespace cs
