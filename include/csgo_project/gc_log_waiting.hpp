#pragma once
// ---------------------------------------------------------------------------
// The game's last log lines that were not in gc_log.txt yet (25 Dec 2026).
//
// From build 5 of csgc.dll the game can write gc_log.txt from a thread of its
// own (config.txt switch log_own_thread). Lines go into a small waiting file
// first, gc_log_waiting.bin beside gc_log.txt, and the thread moves them into
// the log within a few ms. If the game dies in between they are still in the
// waiting file; the game adds them to the log at its next start, but a crash
// report is written before that. So the crash report reads them here.
//
// The file (GC\log_writer_thread.h, Recover reads it the same way):
//   262,160 bytes, numbers 32-bit little-endian unsigned:
//   0 mark 0x31474C43 ("CLG1"), 4 room 262144, 8 added, 12 written,
//   16: 262,144 bytes of text, a ring. Waiting = added - written (wraps at
//   2^32). Character i is at 16 + (i % 262144), from written up to added.
//   Line ends are "\n" there; the log has "\r\n".
//
// READ ONLY: never deleted, changed or renamed here; the game does that at
// its next start and needs what is in it. No file, or a file that is not
// right: nothing, quietly, exactly as before.
// ---------------------------------------------------------------------------

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

namespace cs {
namespace gc_log_waiting {

inline constexpr std::uint32_t kMark = 0x31474C43u;
inline constexpr std::uint32_t kRoom = 262144u;
inline constexpr std::size_t kFileSize = 16 + kRoom;
inline constexpr const wchar_t* kFileName = L"gc_log_waiting.bin";

inline std::uint32_t read_u32(const std::string& bytes, std::size_t at)
{
    return static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at])) |
           static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at + 1])) << 8 |
           static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at + 2])) << 16 |
           static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at + 3])) << 24;
}

/**
 * The waiting text in a whole file's bytes, with "\r\n" line ends as in
 * gc_log.txt. Empty when nothing waits or the file is not right.
 */
inline std::string text_from(const std::string& bytes)
{
    if (bytes.size() != kFileSize || read_u32(bytes, 0) != kMark || read_u32(bytes, 4) != kRoom) {
        return std::string();
    }
    const std::uint32_t added = read_u32(bytes, 8);
    const std::uint32_t written = read_u32(bytes, 12);
    const std::uint32_t waiting = added - written;  // unsigned: right across the wrap at 2^32
    if (waiting == 0 || waiting > kRoom) {
        return std::string();
    }
    std::string out;
    out.reserve(waiting + waiting / 32);
    for (std::uint32_t i = written; i != added; ++i) {
        const char c = bytes[16 + (i % kRoom)];
        if (c == '\n') {
            out += "\r\n";
        } else {
            out += c;
        }
    }
    return out;
}

/**
 * The waiting text from the game folder's file. Call it after the game's
 * process has ended: the game holds the file open with no sharing while it
 * lives, so an open that fails is tried again a few times over about a
 * second, then given up.
 */
inline std::string read_text(const std::filesystem::path& gameFolder)
{
    if (gameFolder.empty()) {
        return std::string();
    }
    const std::filesystem::path file = gameFolder / kFileName;
    std::error_code error;
    if (!std::filesystem::exists(file, error)) {
        return std::string();
    }
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (attempt > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
        std::ifstream in(file, std::ios::binary);
        if (!in) {
            continue;
        }
        std::string bytes;
        bytes.resize(kFileSize + 1);
        in.read(&bytes[0], static_cast<std::streamsize>(bytes.size()));
        bytes.resize(static_cast<std::size_t>(in.gcount()));
        return text_from(bytes);
    }
    return std::string();
}

}  // namespace gc_log_waiting
}  // namespace cs
