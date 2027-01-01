#pragma once

// PUTTING A PLAYER'S SETTINGS FILE BACK (29 Dec 2026).
//
// Before something of ours changes a settings file, a copy is kept, and put
// back afterwards. The copy may never overwrite settings the player changed
// since: when putting back fails, the fingerprint of the file is noted, and a
// later try only happens while the file is still that same file.
// Used for the Montage Maker's camera points (clip_maker_montage.inc).
// Tests: tools/run_settings_put_back_tests.sh

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>

namespace cs {
namespace settings_put_back {

// False when it could not be read to the end: never the same as an empty file.
inline bool read_whole(const std::filesystem::path& path, std::string& text)
{
    text.clear();
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) {
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return !in.bad() && text.size() == size;
}

// Written beside it first and then moved over it, so it is never half written.
inline bool replace_file(const std::filesystem::path& path, const std::string& text)
{
    std::filesystem::path beside = path;
    beside += ".cs_launcher_tmp";
    std::error_code ec;
    {
        std::ofstream out(beside, std::ios::binary | std::ios::trunc);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.close();
        if (!out) {
            std::filesystem::remove(beside, ec);
            return false;
        }
    }
    std::string back;
    if (read_whole(beside, back) && back == text) {
        std::filesystem::rename(beside, path, ec);
        if (!ec) {
            return true;
        }
    }
    std::filesystem::remove(beside, ec);
    return false;
}

// Only to tell whether a file changed, not for safety against anybody.
inline std::string fingerprint(const std::string& text)
{
    std::uint64_t hash = 1469598103934665603ULL;
    for (const char c : text) {
        hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
    }
    char out[48];
    std::snprintf(out, sizeof(out), "%016llx-%llu", static_cast<unsigned long long>(hash),
                  static_cast<unsigned long long>(text.size()));
    return out;
}

inline std::string without_line_end(std::string text)
{
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
        text.pop_back();
    }
    return text;
}

enum class Result {
    Nothing,   // no copy was waiting
    PutBack,   // the file is as it was
    Same,      // it already was
    NewerKept, // the player changed it since: theirs stays
    Waiting,   // could not be put back, tried again later
    Dropped,   // the copy was no use, or could not be kept safely
};

struct Copy {
    std::filesystem::path backup; // the file as it was
    std::filesystem::path where;  // where it goes back to
    std::filesystem::path tried;  // the fingerprint of the file when putting back failed
};

inline Copy copy_in(const std::filesystem::path& folder, const std::string& backup, const std::string& where)
{
    return Copy{folder / backup, folder / where, folder / (backup + ".tried.txt")};
}

inline bool waiting(const Copy& copy)
{
    std::error_code ec;
    return std::filesystem::exists(copy.backup, ec) && std::filesystem::exists(copy.where, ec);
}

inline void forget(const Copy& copy)
{
    // The copy goes first: without it the rest means nothing.
    std::error_code ec;
    std::filesystem::remove(copy.backup, ec);
    std::filesystem::remove(copy.where, ec);
    std::filesystem::remove(copy.tried, ec);
}

// Before the file is changed. A copy still waiting is the player's own, so it
// is kept, and the note goes: the file is about to be changed by us again.
inline bool keep(const Copy& copy, const std::filesystem::path& file)
{
    std::error_code ec;
    if (waiting(copy)) {
        std::filesystem::remove(copy.tried, ec);
        return true;
    }
    forget(copy);
    std::string text;
    if (!read_whole(file, text) || text.empty()) {
        return false;
    }
    if (replace_file(copy.backup, text) && replace_file(copy.where, file.u8string() + "\n")) {
        return true;
    }
    forget(copy);
    return false;
}

// What tells a file apart later: its fingerprint, or its size and time when it
// cannot be read just then. Empty when not even that is known.
inline std::string stamp(const std::filesystem::path& file)
{
    std::error_code ec;
    const auto size = std::filesystem::file_size(file, ec);
    if (ec) {
        return std::string();
    }
    const auto time = std::filesystem::last_write_time(file, ec);
    if (ec) {
        return std::string();
    }
    return "size and time " + std::to_string(size) + " " +
           std::to_string(static_cast<long long>(time.time_since_epoch().count()));
}

inline std::string mark_of(const std::filesystem::path& file)
{
    std::error_code ec;
    std::string text;
    if (!std::filesystem::exists(file, ec)) {
        return ec ? std::string() : std::string("no file");
    }
    return read_whole(file, text) ? fingerprint(text) : stamp(file);
}

// Not put back this time: notes the file as it is now. A note already there
// stays, it is about an earlier moment. Without a note a later try could
// overwrite newer settings, so then the copy goes.
inline Result wait_with_note(const Copy& copy, const std::filesystem::path& file)
{
    std::error_code ec;
    if (std::filesystem::exists(copy.tried, ec)) {
        return Result::Waiting;
    }
    const std::string mark = mark_of(file);
    if (mark.empty() || !replace_file(copy.tried, mark + "\n")) {
        forget(copy);
        return Result::Dropped;
    }
    return Result::Waiting;
}

// For when a game is open, so nothing may be put back now.
inline Result only_note(const Copy& copy)
{
    std::string where;
    if (!waiting(copy)) {
        return Result::Nothing;
    }
    if (!read_whole(copy.where, where) || without_line_end(where).empty()) {
        forget(copy); // where it belongs is not known, so nothing can be noted
        return Result::Dropped;
    }
    return wait_with_note(copy, std::filesystem::u8path(without_line_end(where)));
}

// Puts a player's own game settings back after they were changed for filming.
inline Result put_back(const Copy& copy)
{
    if (!waiting(copy)) {
        return Result::Nothing;
    }
    std::string kept;
    std::string where;
    if (!read_whole(copy.backup, kept)) {
        return only_note(copy); // held by another program just now
    }
    if (!read_whole(copy.where, where)) {
        forget(copy);
        return Result::Dropped;
    }
    where = without_line_end(where);
    if (kept.empty() || where.empty()) {
        forget(copy);
        return Result::Dropped;
    }
    const std::filesystem::path file = std::filesystem::u8path(where);
    std::error_code ec;
    const bool there = std::filesystem::exists(file, ec);
    std::string now;
    if (there && !read_whole(file, now)) {
        return wait_with_note(copy, file);
    }
    if (there && now == kept) {
        forget(copy);
        return Result::Same;
    }
    const std::string mark = there ? fingerprint(now) : std::string("no file");
    if (std::filesystem::exists(copy.tried, ec)) {
        std::string before;
        const bool noted = read_whole(copy.tried, before);
        before = without_line_end(before);
        if (!noted || before.empty() || (before != mark && before != stamp(file))) {
            forget(copy);
            return Result::NewerKept;
        }
    }
    if (replace_file(file, kept)) {
        forget(copy);
        return Result::PutBack;
    }
    return wait_with_note(copy, file);
}

} // namespace settings_put_back
} // namespace cs
