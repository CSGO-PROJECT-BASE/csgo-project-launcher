// Short-lived tickets so nobody can link someone else's account. What other
// files may use from here is listed in discord_link_tickets.hpp.

#include "csgo_project/discord_link_tickets.hpp"

#include <chrono>
#include <cstdio>
#include <mutex>
#include <random>
#include <unordered_map>

namespace cs::discord_link {
namespace {

using Clock = std::chrono::steady_clock;

struct Ticket {
    unsigned long long steamId = 0;
    Clock::time_point expires;
};

constexpr std::chrono::minutes kLifetime{5};
// Far more than could ever be waiting at once. When it is reached the tickets
// that have run out are cleared, and if it is still full nothing new is made.
constexpr std::size_t kMostTickets = 20000;

std::mutex g_mutex;
std::unordered_map<std::string, Ticket> g_tickets;

void sweep_locked(Clock::time_point now)
{
    for (auto it = g_tickets.begin(); it != g_tickets.end();) {
        it = it->second.expires <= now ? g_tickets.erase(it) : std::next(it);
    }
}

bool well_formed(const std::string& ticket)
{
    if (ticket.size() != 32) {
        return false;
    }
    for (const char c : ticket) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return false;
        }
    }
    return true;
}

}  // namespace

// A new ticket for this player. Empty when steamId is 0.
std::string issue_ticket(unsigned long long steamId)
{
    if (steamId == 0) {
        return {};
    }
    // std::random_device is the operating system's own source on Windows and
    // Linux, the same one the identity tokens are made from.
    std::random_device source;
    char text[40];
    std::string ticket;
    for (int part = 0; part < 4; ++part) {
        std::snprintf(text, sizeof(text), "%08x", static_cast<unsigned int>(source()));
        ticket += text;
    }

    const Clock::time_point now = Clock::now();
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_tickets.size() >= kMostTickets) {
        sweep_locked(now);
        if (g_tickets.size() >= kMostTickets) {
            return {};
        }
    }
    g_tickets[ticket] = Ticket{steamId, now + kLifetime};
    return ticket;
}

// The Steam id the ticket was made for, or 0 when it is unknown, used already or
// run out. A ticket can only be redeemed once.
unsigned long long redeem_ticket(const std::string& ticket)
{
    if (!well_formed(ticket)) {
        return 0;
    }
    const Clock::time_point now = Clock::now();
    std::lock_guard<std::mutex> lock(g_mutex);
    const auto found = g_tickets.find(ticket);
    if (found == g_tickets.end()) {
        return 0;
    }
    const Ticket entry = found->second;
    g_tickets.erase(found);
    return entry.expires > now ? entry.steamId : 0;
}

}  // namespace cs::discord_link
