// ---------------------------------------------------------------------------
// The launcher's half of the crash ticket button (22 Dec 2026). The host's
// half is inventory_manager_crash_tickets.cpp; the whole road is in
// crash_tickets.hpp. Only text travels, never the crash file.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

namespace cs {

namespace {

std::string cut(const std::string& text, std::size_t most)
{
    return text.size() > most ? text.substr(0, most) : text;
}

}  // namespace

// soonKindOut (round 3): for a "soon" answer, "recent" or "limit" when the host
// says which; empty for anything else or an older host.
bool InventoryManager::send_crash_ticket(const CrashTicketRequest& ticket, std::string& ticketOut,
                                         std::string& stateOut, long long& waitOut, std::string& errorOut,
                                         std::string* soonKindOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (soonKindOut) {
        soonKindOut->clear();
    }
    errorOut.clear();
    ticketOut.clear();
    stateOut.clear();
    waitOut = 0;
    if (!ready() || !serviceClient_) {
        errorOut = "The launcher is not connected to the community server. Check your internet and try again.";
        return false;
    }
    if (status_.steamId64 == 0) {
        errorOut = "Sign in first.";
        return false;
    }
    std::ostringstream request;
    request << own_request_header()
            << "crashed=" << ticket.crashedAt << '\n'
            << "place=" << encode_field(cut(ticket.place, 200)) << '\n'
            << "code=" << encode_field(cut(ticket.code, 200)) << '\n'
            << "reason=" << encode_field(cut(ticket.reason, 300)) << '\n'
            << "lversion=" << encode_field(cut(ticket.launcherVersion, 32)) << '\n'
            << "gversion=" << encode_field(cut(ticket.gameVersion, 32)) << '\n'
            << "dump=" << encode_field(ticket.dumpPath) << '\n'
            << "filesize=" << ticket.fileSize << '\n'
            << "log=" << encode_field(ticket.logPath) << '\n'
            << "inmatch=" << (ticket.inMatch ? "1" : "0") << '\n'
            << "sig=" << encode_field(cut(ticket.signature, 80)) << '\n';
    std::vector<std::string> lines;
    if (!remote_call("crash_ticket", request.str(), lines, errorOut)) {
        return false;
    }
    stateOut = line_value(lines, "state");
    ticketOut = line_value(lines, "ticket");
    waitOut = std::strtoll(line_value(lines, "wait").c_str(), nullptr, 10);
    // Round 3: which "soon" case it is. Only the two known values are kept;
    // anything else (or an older host that leaves it out) stays empty.
    if (soonKindOut && stateOut == "soon") {
        const std::string kind = line_value(lines, "soonKind");
        if (kind == "recent" || kind == "limit") {
            *soonKindOut = kind;
        }
    }
    if (stateOut.empty()) {
        errorOut = "The community server is too old to open crash tickets. Open a ticket in the Discord.";
        return false;
    }
    return true;
}

// Has the bot opened it? stateOut "new", "posted" (channelOut set),
// "not_in_server", "failed" or "unknown".
bool InventoryManager::crash_ticket_state(const std::string& ticket, std::string& stateOut, std::string& channelOut,
                                          std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    stateOut.clear();
    channelOut.clear();
    if (!ready() || !serviceClient_) {
        errorOut = "The launcher is not connected to the community server. Check your internet and try again.";
        return false;
    }
    std::string digits;
    for (const char c : ticket) {
        if (c >= '0' && c <= '9' && digits.size() < 20) {
            digits.push_back(c);
        }
    }
    std::ostringstream request;
    request << own_request_header() << "ticket=" << digits << '\n';
    std::vector<std::string> lines;
    if (!remote_call("crash_ticket_state", request.str(), lines, errorOut)) {
        return false;
    }
    stateOut = line_value(lines, "state");
    channelOut = line_value(lines, "channel");
    // Only a Discord channel link is ever opened from here.
    if (channelOut.rfind("https://discord.com/channels/", 0) != 0) {
        channelOut.clear();
    }
    if (stateOut.empty()) {
        stateOut = "unknown";
    }
    return true;
}

}  // namespace cs
