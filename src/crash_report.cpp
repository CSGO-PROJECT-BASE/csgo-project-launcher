// Notices a crash, collects what is useful and keeps it for the numbers and
// tickets. What other files may use from here is listed in crash_report.hpp.

#include "csgo_project/crash_report.hpp"

#include "csgo_project/game_crash_file.hpp"
#include "csgo_project/gc_log_waiting.hpp"
#include "csgo_project/game_problem_rules.hpp"
#include "csgo_project/http_client.hpp"
#include "csgo_project/launcher_log.hpp"
#include "csgo_project/memory_breakdown_note.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <vector>
#include <cwctype>
#include <chrono>
#include <thread>

#include <tlhelp32.h>

namespace cs {
namespace {

// MiniDumpWriteDump, loaded by hand so the launcher does not have to link
// dbghelp.lib and still starts on a machine where dbghelp.dll is odd.
using MiniDumpWriteDumpFn = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, int, void*, void*, void*);

// 7 Oct 2026: packed to 4 bytes, as Windows declares the real one (dbghelp.h
// wraps its minidump structures in pshpack4.h). Without that the 64-bit
// launcher laid this out with the pointer 8 bytes in and 24 bytes long, where
// MiniDumpWriteDump reads it 4 bytes in and 16 long, so every crash dump was
// written from a garbage "where it crashed" pointer.
#pragma pack(push, 4)
struct DumpExceptionInfo {  // MINIDUMP_EXCEPTION_INFORMATION, declared here
    DWORD ThreadId;
    EXCEPTION_POINTERS* ExceptionPointers;
    BOOL ClientPointers;
};
#pragma pack(pop)
static_assert(sizeof(void*) != 8 || sizeof(DumpExceptionInfo) == 16,
              "DumpExceptionInfo must match MINIDUMP_EXCEPTION_INFORMATION");

std::string narrow_ascii(const std::wstring& text)
{
    std::string out;
    for (const wchar_t c : text) {
        out.push_back(c >= 32 && c < 127 ? static_cast<char>(c) : '_');
    }
    return out;
}

std::string clean(const std::string& text, std::size_t maxLength)
{
    std::string out;
    for (const char c : text) {
        if (out.size() >= maxLength) {
            break;
        }
        const unsigned char u = static_cast<unsigned char>(c);
        out.push_back((std::isalnum(u) || c == '.' || c == '_' || c == '-' || c == ' ' || c == ':') ? c : '_');
    }
    return out;
}

std::string json_text(const std::string& text)
{
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
        }
        out.push_back(c);
    }
    return out + "\"";
}

void keep_newest_dumps(const std::filesystem::path& folder, std::size_t keep)
{
    std::error_code error;
    std::vector<std::filesystem::path> dumps;
    for (const auto& entry : std::filesystem::directory_iterator(folder, error)) {
        if (entry.path().extension() == L".dmp") {
            dumps.push_back(entry.path());
        }
    }
    if (dumps.size() <= keep) {
        return;
    }
    std::sort(dumps.begin(), dumps.end());  // names carry the time, oldest first
    for (std::size_t i = 0; i + keep < dumps.size(); ++i) {
        std::filesystem::remove(dumps[i], error);
    }
}


// ---------------------------------------------------------------------------
// Game crash files written by Windows (15 Nov 2026). See crash_report.hpp.
// ---------------------------------------------------------------------------

struct GameDumpSummary {
    unsigned long code = 0;
    std::string module = "unknown";
    unsigned long long offset = 0;
    long long at = 0;
    bool faultKnown = false;                  // an access violation's kind and address
    unsigned long long faultKind = 0;         // 0 reading, 1 writing, 8 running code
    unsigned long long faultAddress = 0;
    unsigned long long outOfMemoryBytes = 0;  // tier0's "OUT OF MEMORY! attempted allocation size: N"
    bool memoryKnown = false;                 // in use and free are known
    bool gapKnown = false;                    // the biggest free gap is known too (needs the region list)
    unsigned inUseMb = 0;                     // set aside or in use: counts against the game's 4 GB
    unsigned freeMb = 0;                      // free address space in all
    unsigned biggestFreeMb = 0;               // the biggest single free gap
    // THE CRASH RECORD (22 Dec 2026, the crash analyst's list). Text only.
    std::vector<std::string> chain;           // first 24 stack values that point into a file
    bool threadKnown = false;                 // the crashing thread was found in the thread list
    bool mainThread = false;                  // ... and it is the first one (the game's main thread)
    unsigned long long exceptionAddress = 0;  // where it stopped
    std::vector<game_problem::Module> modules;
    std::uint32_t moduleStamp = 0;            // the crashing file's build stamp
    std::uint32_t moduleVersionHigh = 0;      // ... and its version
    std::uint32_t moduleVersionLow = 0;
};

// The build stamp of a loaded file, by name, or 0.
std::uint32_t module_stamp(const GameDumpSummary& s, const char* name)
{
    for (const game_problem::Module& m : s.modules) {
        if (_stricmp(m.name.c_str(), name) == 0) {
            return m.stamp;
        }
    }
    return 0;
}

// The crashing thread's stack, read from the thread list (stream 3), and
// turned into a call chain. The exception stream says which thread and where
// its registers are; the stack pointer is read from them (32-bit CONTEXT,
// 716 bytes, Esp at 0xC4; 64-bit CONTEXT, 1232 bytes, Rsp at 0x98).
void read_crashing_stack(std::ifstream& in, std::uint64_t fileSize, std::uint32_t threadsRva,
                         std::uint32_t threadsSize, std::uint32_t threadId, std::uint32_t contextSize,
                         std::uint32_t contextRva, GameDumpSummary& out);

bool read_at(std::ifstream& in, std::uint64_t fileSize, std::uint64_t at, void* out, std::size_t size)
{
    if (at > fileSize || size > fileSize - at) {
        return false;
    }
    in.clear();
    in.seekg(static_cast<std::streamoff>(at));
    in.read(static_cast<char*>(out), static_cast<std::streamsize>(size));
    return static_cast<std::size_t>(in.gcount()) == size;
}

template <typename T>
T get_le(const unsigned char* bytes)
{
    T value = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        value |= static_cast<T>(bytes[i]) << (8 * i);
    }
    return value;
}

// Where the game's address space had gone when it crashed: the dump's
// memory list (MINIDUMP_MEMORY_INFO_LIST: header size, entry size and
// count, then one MINIDUMP_MEMORY_INFO per region, 48 bytes: base at +0,
// size at +24, state at +32). Windows' crash files of the game have it.
// The game is a 32-bit program, so every region is under 4 GB.
void read_memory_list(std::ifstream& in, std::uint64_t fileSize, std::uint32_t rva, std::uint32_t size,
                      GameDumpSummary& out)
{
    if (rva == 0 || size < 16) {
        return;
    }
    unsigned char header[16] = {};
    if (!read_at(in, fileSize, rva, header, sizeof(header))) {
        return;
    }
    const std::uint32_t headerSize = get_le<std::uint32_t>(header);
    const std::uint32_t entrySize = get_le<std::uint32_t>(header + 4);
    const std::uint64_t count = std::min<std::uint64_t>(get_le<std::uint64_t>(header + 8), 200000);
    if (headerSize < 16 || entrySize < 40 || entrySize > 256 || count == 0) {
        return;
    }
    std::vector<unsigned char> entries(static_cast<std::size_t>(count * entrySize));
    if (!read_at(in, fileSize, static_cast<std::uint64_t>(rva) + headerSize, entries.data(), entries.size())) {
        return;
    }
    std::uint64_t used = 0, freeBytes = 0, biggest = 0;
    for (std::uint64_t i = 0; i < count; ++i) {
        const unsigned char* entry = entries.data() + i * entrySize;
        const std::uint64_t base = get_le<std::uint64_t>(entry);
        const std::uint64_t regionSize = get_le<std::uint64_t>(entry + 24);
        const std::uint32_t state = get_le<std::uint32_t>(entry + 32);
        if (base >= 0x100000000ull) {
            continue;
        }
        if (state == 0x10000u) {  // MEM_FREE
            freeBytes += regionSize;
            biggest = (std::max)(biggest, regionSize);
        } else if (state == 0x1000u || state == 0x2000u) {  // MEM_COMMIT, MEM_RESERVE
            used += regionSize;
        }
    }
    if (used + freeBytes < (1ull << 30)) {
        return;  // not a whole list: say nothing rather than something wrong
    }
    out.memoryKnown = true;
    out.gapKnown = true;
    out.inUseMb = static_cast<unsigned>(used >> 20);
    out.freeMb = static_cast<unsigned>(freeBytes >> 20);
    out.biggestFreeMb = static_cast<unsigned>(biggest >> 20);
}

// When the file has no region list: the process's own counters
// (MINIDUMP_PROCESS_VM_COUNTERS_2, revision 2 and up: VirtualSize at +80,
// valid when flag 0x2 is set; checked against a dump of the game on
// 6 Dec 2026). That is all of the address space in use, so free is what is
// left of the game's 4 GB; the biggest gap stays unknown.
void read_vm_counters(std::ifstream& in, std::uint64_t fileSize, std::uint32_t rva, std::uint32_t size,
                      GameDumpSummary& out)
{
    if (rva == 0 || size < 88) {
        return;
    }
    unsigned char counters[88] = {};
    if (!read_at(in, fileSize, rva, counters, sizeof(counters))) {
        return;
    }
    const std::uint16_t revision = get_le<std::uint16_t>(counters);
    const std::uint16_t flags = get_le<std::uint16_t>(counters + 2);
    const std::uint64_t virtualSize = get_le<std::uint64_t>(counters + 80);
    if (revision < 2 || (flags & 0x2) == 0 || virtualSize == 0 || virtualSize > (4ull << 30)) {
        return;
    }
    out.memoryKnown = true;
    out.inUseMb = static_cast<unsigned>(virtualSize >> 20);
    out.freeMb = out.inUseMb < 4096 ? 4096 - out.inUseMb : 0;
}

// tier0.dll's memory allocator writes "***** OUT OF MEMORY! attempted
// allocation size: N ****" into a buffer on its own stack and then ends the
// game (tier0.dll + 0x29314, Windows code 0xC0000409). The message only goes
// to a debugger, never to a log, but the stack is in every Windows crash
// file, so the text is still there (found by hand in every out of memory
// crash file so far). The search wants digits after the text, so tier0's
// own copy of the format ("%u") in a bigger crash file is skipped. 0 when
// it is not there: the game stopped for some other reason.
unsigned long long find_out_of_memory_size(std::ifstream& in, std::uint64_t fileSize)
{
    static const char kNeedle[] = "OUT OF MEMORY! attempted allocation size: ";
    const std::size_t needleLength = sizeof(kNeedle) - 1;
    const std::size_t chunk = 4u << 20;
    const std::size_t overlap = needleLength + 24;
    const std::uint64_t limit = std::min<std::uint64_t>(fileSize, 1ull << 30);
    std::vector<char> buffer(chunk + overlap);
    std::uint64_t at = 0;
    while (at < limit) {
        const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(chunk + overlap, limit - at));
        if (!read_at(in, fileSize, at, buffer.data(), want)) {
            return 0;
        }
        const char* begin = buffer.data();
        const char* end = begin + want;
        for (const char* hit = std::search(begin, end, kNeedle, kNeedle + needleLength); hit != end;
             hit = std::search(hit + 1, end, kNeedle, kNeedle + needleLength)) {
            unsigned long long value = 0;
            int digits = 0;
            for (const char* c = hit + needleLength; c < end && digits < 12 && *c >= '0' && *c <= '9'; ++c, ++digits) {
                value = value * 10 + static_cast<unsigned long long>(*c - '0');
            }
            if (digits > 0 && value > 0) {
                return value;
            }
        }
        if (want < chunk + overlap) {
            break;
        }
        at += chunk;
    }
    return 0;
}

// Finds which piece of code crashed, from the crash file.
void read_crashing_stack(std::ifstream& in, std::uint64_t fileSize, std::uint32_t threadsRva,
                         std::uint32_t threadsSize, std::uint32_t threadId, std::uint32_t contextSize,
                         std::uint32_t contextRva, GameDumpSummary& out)
{
    if (threadsRva == 0 || threadsSize < 4) {
        return;
    }
    unsigned char countBytes[4] = {};
    if (!read_at(in, fileSize, threadsRva, countBytes, sizeof(countBytes))) {
        return;
    }
    const std::uint32_t count = std::min<std::uint32_t>(get_le<std::uint32_t>(countBytes), 4096);
    for (std::uint32_t i = 0; i < count; ++i) {
        unsigned char thread[48] = {};  // MINIDUMP_THREAD
        if (!read_at(in, fileSize, static_cast<std::uint64_t>(threadsRva) + 4 + 48ull * i, thread, sizeof(thread))) {
            return;
        }
        if (get_le<std::uint32_t>(thread) != threadId) {
            continue;
        }
        out.threadKnown = true;
        out.mainThread = i == 0;
        const std::uint64_t stackStart = get_le<std::uint64_t>(thread + 24);
        const std::uint32_t stackSize = get_le<std::uint32_t>(thread + 32);
        const std::uint32_t stackRva = get_le<std::uint32_t>(thread + 36);
        if (contextRva == 0) {
            contextRva = get_le<std::uint32_t>(thread + 44);
            contextSize = get_le<std::uint32_t>(thread + 40);
        }
        unsigned pointerSize = 0;
        std::uint64_t stackPointer = 0;
        if (contextSize >= 0x2CC && contextSize < 0x4D0) {
            unsigned char esp[4] = {};
            if (read_at(in, fileSize, static_cast<std::uint64_t>(contextRva) + 0xC4, esp, sizeof(esp))) {
                stackPointer = get_le<std::uint32_t>(esp);
                pointerSize = 4;
            }
        } else if (contextSize >= 0x4D0) {
            unsigned char rsp[8] = {};
            if (read_at(in, fileSize, static_cast<std::uint64_t>(contextRva) + 0x98, rsp, sizeof(rsp))) {
                stackPointer = get_le<std::uint64_t>(rsp);
                pointerSize = 8;
            }
        }
        if (pointerSize == 0 || stackSize == 0 || stackRva == 0) {
            return;
        }
        // From the stack pointer when it is inside the saved stack, else
        // from the start of what was saved. At most 256 KB.
        std::uint64_t skip = 0;
        if (stackPointer >= stackStart && stackPointer - stackStart < stackSize) {
            skip = stackPointer - stackStart;
        }
        const std::uint64_t take = std::min<std::uint64_t>(stackSize - skip, 256 * 1024);
        std::vector<unsigned char> stack(static_cast<std::size_t>(take));
        if (take == 0 || !read_at(in, fileSize, static_cast<std::uint64_t>(stackRva) + skip, stack.data(),
                                  stack.size())) {
            return;
        }
        out.chain = game_problem::call_chain(out.modules, stack.data(), stack.size(), pointerSize, 24);
        return;
    }
}

// Reads the parts of a Windows minidump that say where it crashed: the
// exception stream (type 6) and the module list (type 4). The layouts are
// Windows' MINIDUMP_HEADER, MINIDUMP_DIRECTORY, MINIDUMP_EXCEPTION_STREAM and
// MINIDUMP_MODULE (108 bytes each, packed to 4), read byte by byte so the
// launcher's own structure packing cannot get in the way.
bool summarise_game_dump(const std::filesystem::path& path, GameDumpSummary& out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    in.seekg(0, std::ios::end);
    const std::uint64_t fileSize = static_cast<std::uint64_t>(in.tellg());

    unsigned char header[32] = {};
    if (!read_at(in, fileSize, 0, header, sizeof(header)) || get_le<std::uint32_t>(header) != 0x504D444Du) {
        return false;  // not "MDMP"
    }
    const std::uint32_t streams = get_le<std::uint32_t>(header + 8);
    const std::uint32_t directory = get_le<std::uint32_t>(header + 12);
    out.at = static_cast<long long>(get_le<std::uint32_t>(header + 20));
    if (streams == 0 || streams > 1000) {
        return false;
    }

    std::uint32_t exceptionRva = 0, exceptionSize = 0, modulesRva = 0, modulesSize = 0;
    std::uint32_t memoryListRva = 0, memoryListSize = 0, vmCountersRva = 0, vmCountersSize = 0;
    std::uint32_t threadsRva = 0, threadsSize = 0;
    for (std::uint32_t i = 0; i < streams; ++i) {
        unsigned char entry[12] = {};
        if (!read_at(in, fileSize, static_cast<std::uint64_t>(directory) + 12ull * i, entry, sizeof(entry))) {
            return false;
        }
        const std::uint32_t type = get_le<std::uint32_t>(entry);
        if (type == 6) {
            exceptionSize = get_le<std::uint32_t>(entry + 4);
            exceptionRva = get_le<std::uint32_t>(entry + 8);
        } else if (type == 4) {
            modulesSize = get_le<std::uint32_t>(entry + 4);
            modulesRva = get_le<std::uint32_t>(entry + 8);
        } else if (type == 3) {  // ThreadListStream
            threadsSize = get_le<std::uint32_t>(entry + 4);
            threadsRva = get_le<std::uint32_t>(entry + 8);
        } else if (type == 16) {  // MemoryInfoListStream
            memoryListSize = get_le<std::uint32_t>(entry + 4);
            memoryListRva = get_le<std::uint32_t>(entry + 8);
        } else if (type == 22) {  // ProcessVmCountersStream
            vmCountersSize = get_le<std::uint32_t>(entry + 4);
            vmCountersRva = get_le<std::uint32_t>(entry + 8);
        }
    }
    if (exceptionRva == 0 || exceptionSize < 32) {
        return false;  // no "where it crashed" in this file
    }
    unsigned char exception[32] = {};
    if (!read_at(in, fileSize, exceptionRva, exception, sizeof(exception))) {
        return false;
    }
    out.code = get_le<std::uint32_t>(exception + 8);
    const std::uint64_t address = get_le<std::uint64_t>(exception + 24);
    out.offset = address;  // replaced below by the place inside the part of the game it is in
    out.exceptionAddress = address;
    const std::uint32_t crashingThread = get_le<std::uint32_t>(exception);
    std::uint32_t contextSize = 0, contextRva = 0;
    if (exceptionSize >= 168) {
        unsigned char context[8] = {};
        if (read_at(in, fileSize, static_cast<std::uint64_t>(exceptionRva) + 160, context, sizeof(context))) {
            contextSize = get_le<std::uint32_t>(context);
            contextRva = get_le<std::uint32_t>(context + 4);
        }
    }

    // An access violation also says whether it was reading, writing or
    // running code, and at which address: the first two of the exception's
    // parameters (MINIDUMP_EXCEPTION: NumberParameters at +32, the
    // parameters from +40, 8 bytes each).
    if (out.code == 0xC0000005ul && exceptionSize >= 56) {
        unsigned char more[56] = {};
        if (read_at(in, fileSize, exceptionRva, more, sizeof(more)) && get_le<std::uint32_t>(more + 32) >= 2) {
            out.faultKnown = true;
            out.faultKind = get_le<std::uint64_t>(more + 40);
            out.faultAddress = get_le<std::uint64_t>(more + 48);
        }
    }

    read_memory_list(in, fileSize, memoryListRva, memoryListSize, out);
    if (!out.memoryKnown) {
        read_vm_counters(in, fileSize, vmCountersRva, vmCountersSize, out);
    }
    out.outOfMemoryBytes = find_out_of_memory_size(in, fileSize);

    if (modulesRva != 0 && modulesSize >= 4) {
        unsigned char countBytes[4] = {};
        if (read_at(in, fileSize, modulesRva, countBytes, sizeof(countBytes))) {
            const std::uint32_t count = std::min<std::uint32_t>(get_le<std::uint32_t>(countBytes), 4096);
            for (std::uint32_t i = 0; i < count; ++i) {
                unsigned char module[108] = {};
                if (!read_at(in, fileSize, static_cast<std::uint64_t>(modulesRva) + 4 + 108ull * i, module,
                             sizeof(module))) {
                    break;
                }
                const std::uint64_t base = get_le<std::uint64_t>(module);
                const std::uint32_t size = get_le<std::uint32_t>(module + 8);
                // Every file's name is read now (22 Dec 2026): the call chain
                // and the build stamps need them all, not only the crashing one.
                game_problem::Module entry;
                entry.base = base;
                entry.size = size;
                entry.stamp = get_le<std::uint32_t>(module + 16);
                if (get_le<std::uint32_t>(module + 24) == 0xFEEF04BDu) {  // VS_FIXEDFILEINFO is there
                    entry.versionHigh = get_le<std::uint32_t>(module + 32);
                    entry.versionLow = get_le<std::uint32_t>(module + 36);
                }
                const std::uint32_t nameRva = get_le<std::uint32_t>(module + 20);
                unsigned char lengthBytes[4] = {};
                if (read_at(in, fileSize, nameRva, lengthBytes, sizeof(lengthBytes))) {
                    const std::uint32_t length = std::min<std::uint32_t>(get_le<std::uint32_t>(lengthBytes), 1024);
                    std::vector<unsigned char> raw(length);
                    if (length > 0 && read_at(in, fileSize, static_cast<std::uint64_t>(nameRva) + 4, raw.data(),
                                              raw.size())) {
                        std::wstring name;
                        for (std::size_t j = 0; j + 1 < raw.size(); j += 2) {
                            name.push_back(static_cast<wchar_t>(raw[j] | (raw[j + 1] << 8)));
                        }
                        // The file name only: a full path would carry the user's name.
                        const std::size_t slash = name.find_last_of(L"\\/");
                        entry.name = narrow_ascii(slash == std::wstring::npos ? name : name.substr(slash + 1));
                    }
                }
                if (entry.name.empty()) {
                    entry.name = "unknown";
                }
                if (address >= base && address - base < size) {
                    out.offset = address - base;
                    out.module = entry.name;
                    out.moduleStamp = entry.stamp;
                    out.moduleVersionHigh = entry.versionHigh;
                    out.moduleVersionLow = entry.versionLow;
                }
                out.modules.push_back(std::move(entry));
            }
        }
    }
    read_crashing_stack(in, fileSize, threadsRva, threadsSize, crashingThread, contextSize, contextRva, out);
    return true;
}

// Says in words what a crash was.
std::string dump_crash_reason(const GameDumpSummary& s)
{
    char place[96];
    std::snprintf(place, sizeof(place), "%s + 0x%llX", clean(s.module, 40).c_str(), s.offset);
    if (s.outOfMemoryBytes > 0) {
        if (!s.memoryKnown) {
            return "Out of memory";
        }
        // Under 300 MB free is where the GC says "low on memory".
        if (s.freeMb < 300) {
            return "Out of memory: the game's 4 GB was full";
        }
        if (!s.gapKnown) {
            return "Out of memory with free memory left";
        }
        // No free gap as big as the ask: scattered. A gap that big but still
        // refused: Windows itself had no memory to give (the PC's RAM and
        // page file full).
        return s.biggestFreeMb * 1048576ull < s.outOfMemoryBytes + 1048576ull
                   ? "Out of memory: free memory only in small pieces"
                   : "Out of memory with a big gap free (PC RAM full?)";
    }
    if (s.code == 0xC0000409ul) {
        return std::string("Stopped itself in ") + place + " (not out of memory)";
    }
    if (s.code == 0xC0000005ul) {
        if (s.faultKnown && s.faultKind == 8) {
            return "Access violation: ran code at a bad address";
        }
        if (s.module == "unknown") {
            return "Access violation outside the game's files";
        }
        const char* what = !s.faultKnown ? ""
                           : s.faultAddress < 0x10000ull ? " (empty pointer)"
                           : s.faultKind == 1             ? " (writing)"
                                                          : " (reading)";
        return std::string("Access violation in ") + place + what;
    }
    char code[16];
    std::snprintf(code, sizeof(code), "0x%08lX", s.code);
    return std::string("Windows code ") + code + " in " + place;
}

// The same, with the figures, for the GAME CRASH log and the launcher log.
std::string dump_crash_detail(const GameDumpSummary& s)
{
    std::string out;
    char text[200];
    if (s.outOfMemoryBytes > 0) {
        std::snprintf(text, sizeof(text), "out of memory: the game asked for %.1f MB in one piece and got nothing",
                      static_cast<double>(s.outOfMemoryBytes) / (1024.0 * 1024.0));
        out = text;
    }
    if (s.faultKnown) {
        const char* what = s.faultKind == 8 ? "running code at" : s.faultKind == 1 ? "writing to" : "reading from";
        std::snprintf(text, sizeof(text), "%s address 0x%08llX", what, s.faultAddress);
        out += (out.empty() ? "" : "; ") + std::string(text);
    }
    if (s.memoryKnown) {
        if (s.gapKnown) {
            std::snprintf(text, sizeof(text), "%u MB in use, %u MB free, biggest free gap %u MB", s.inUseMb, s.freeMb,
                          s.biggestFreeMb);
        } else {
            std::snprintf(text, sizeof(text), "%u MB in use, %u MB free", s.inUseMb, s.freeMb);
        }
        out += (out.empty() ? "" : "; ") + std::string(text);
    }
    return out;
}

// Printable letters only, never a quote or a backslash, at most maxLength.
std::string printable(const std::string& text, std::size_t maxLength)
{
    std::string out;
    for (const char c : text) {
        if (out.size() >= maxLength) {
            break;
        }
        const unsigned char u = static_cast<unsigned char>(c);
        out.push_back((u >= 32 && u < 127 && c != '"' && c != '\\') ? c : '_');
    }
    return out;
}

// THE CRASH RECORD (22 Dec 2026). The crash analyst's list, as text: the call
// chain, whether it was the main thread, the fault address and kind, the build
// stamps of csgc.dll, steamclient.dll and tier0_s.dll, seconds since the last
// match result, the map, and the GC's last "memory:" line. Labelled parts,
// for the GAME CRASH log (one line each) and the host (joined with "; ").
std::vector<std::pair<std::string, std::string>> dump_crash_record_parts(const GameDumpSummary* s,
                                                                         const GameExitDetails* exit,
                                                                         const std::string& memoryLine)
{
    std::vector<std::pair<std::string, std::string>> parts;
    char text[96];
    if (s != nullptr) {
        if (!s->chain.empty()) {
            std::string chain;
            for (const std::string& value : s->chain) {
                chain += (chain.empty() ? "" : ", ") + value;
            }
            parts.emplace_back("chain", chain);
        }
        if (s->threadKnown) {
            parts.emplace_back("thread", s->mainThread ? "main" : "other");
        }
        if (s->faultKnown) {
            const char* what = s->faultKind == 8 ? "running code at" : s->faultKind == 1 ? "writing" : "reading";
            std::snprintf(text, sizeof(text), "%s 0x%08llX", what, s->faultAddress);
        } else {
            std::snprintf(text, sizeof(text), "stopped at 0x%08llX", s->exceptionAddress);
        }
        parts.emplace_back("fault", text);
        std::string builds;
        for (const char* name : {"csgc.dll", "steamclient.dll", "tier0_s.dll"}) {
            const std::uint32_t stamp = module_stamp(*s, name);
            if (stamp != 0) {
                std::snprintf(text, sizeof(text), "%s %08X", name, static_cast<unsigned>(stamp));
                builds += (builds.empty() ? "" : ", ") + std::string(text);
            }
        }
        if (!builds.empty()) {
            parts.emplace_back("builds", builds);
        }
    }
    if (exit != nullptr) {
        if (exit->matchEndedAt > 0 && exit->exitedAt >= exit->matchEndedAt) {
            parts.emplace_back("since match result", std::to_string(exit->exitedAt - exit->matchEndedAt) + " s");
        }
        if (!exit->lastMap.empty()) {
            parts.emplace_back("map", exit->lastMap);
        }
    }
    if (!memoryLine.empty()) {
        parts.emplace_back("memory", memoryLine);
    }
    for (auto& part : parts) {
        part.second = printable(part.second, 700);
    }
    return parts;
}

std::string dump_crash_record(const std::vector<std::pair<std::string, std::string>>& parts)
{
    std::string out;
    for (const auto& part : parts) {
        out += (out.empty() ? "" : "; ") + part.first + ": " + part.second;
    }
    return printable(out, 1500);
}

// "Access violation (0xC0000005)" for the crash window and the ticket.
std::string code_in_words(unsigned long code)
{
    const char* name = "Windows error";
    switch (code) {
        case 0xC0000005ul: name = "Access violation"; break;
        case 0xC00000FDul: name = "Stack overflow"; break;
        case 0xC0000374ul: name = "Heap corruption"; break;
        case 0xC0000409ul: name = "Fast fail"; break;
        case 0xC000001Dul: name = "Illegal instruction"; break;
        case 0xC0000094ul: name = "Divide by zero"; break;
        case 0xC0000017ul: name = "Out of memory"; break;
        case 0xC0000420ul: name = "Assertion failure"; break;
        case 0xE06D7363ul: name = "C++ exception"; break;
        case 0xC0000142ul: name = "DLL start-up failed"; break;
        case 0x80000003ul: name = "Breakpoint"; break;
        default: break;
    }
    char text[64];
    std::snprintf(text, sizeof(text), "%s (0x%08lX)", name, code);
    return text;
}

std::wstring lower_wide(std::wstring text)
{
    for (wchar_t& c : text) {
        c = static_cast<wchar_t>(std::towlower(c));
    }
    return text;
}

// "<file name>|<last changed>", so a new crash that reuses an old file name
// (Windows names them by process number) still counts as new.
std::string dump_key(const std::filesystem::path& path, std::error_code& error)
{
    const auto changed = std::filesystem::last_write_time(path, error);
    return narrow_ascii(path.filename().wstring()) + "|" +
           std::to_string(static_cast<long long>(changed.time_since_epoch().count()));
}
}  // namespace

std::wstring crash_report_folder()
{
    wchar_t buffer[MAX_PATH] = {};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, MAX_PATH);
    std::filesystem::path base = (length > 0 && length < MAX_PATH) ? std::filesystem::path(buffer)
                                                                  : std::filesystem::temp_directory_path();
    return (base / L"CsgoProject" / L"crashes").wstring();
}

// From a crash handler. `info` may be null (std::terminate, CRT abort).
void crash_report_note(const std::string& kind, EXCEPTION_POINTERS* info)
{
    try {
        const std::filesystem::path folder = crash_report_folder();
        std::error_code error;
        std::filesystem::create_directories(folder, error);

        std::string moduleName = "unknown";
        unsigned long long offset = 0;
        unsigned long code = 0;
        if (info != nullptr && info->ExceptionRecord != nullptr) {
            code = info->ExceptionRecord->ExceptionCode;
            const void* address = info->ExceptionRecord->ExceptionAddress;
            HMODULE module = nullptr;
            if (address != nullptr &&
                GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCWSTR>(address), &module) &&
                module != nullptr) {
                wchar_t path[MAX_PATH] = {};
                GetModuleFileNameW(module, path, MAX_PATH);
                // The file name only: a full path would carry the user's name.
                moduleName = narrow_ascii(std::filesystem::path(path).filename().wstring());
                offset = reinterpret_cast<unsigned long long>(address) - reinterpret_cast<unsigned long long>(module);
            }
        }

        const long long now = static_cast<long long>(std::time(nullptr));
        {
            std::ofstream out(folder / L"pending_crash.txt", std::ios::trunc);
            out << now << '\t' << clean(kind, 48) << '\t' << clean(moduleName, 64) << '\t' << offset << '\t' << code
                << '\n';
        }

        // The minidump: threads, stacks and the faulting instruction, without
        // the whole of memory (MiniDumpNormal), so it stays small.
        HMODULE dbghelp = LoadLibraryW(L"dbghelp.dll");
        if (dbghelp != nullptr) {
            const auto write = reinterpret_cast<MiniDumpWriteDumpFn>(GetProcAddress(dbghelp, "MiniDumpWriteDump"));
            if (write != nullptr) {
                const std::filesystem::path dumpPath = folder / (L"crash-" + std::to_wstring(now) + L".dmp");
                HANDLE file = CreateFileW(dumpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                          FILE_ATTRIBUTE_NORMAL, nullptr);
                if (file != INVALID_HANDLE_VALUE) {
                    DumpExceptionInfo exception{GetCurrentThreadId(), info, FALSE};
                    write(GetCurrentProcess(), GetCurrentProcessId(), file, 0 /* MiniDumpNormal */,
                          info != nullptr ? &exception : nullptr, nullptr, nullptr);
                    CloseHandle(file);
                }
            }
        }
        keep_newest_dumps(folder, 5);
    } catch (...) {
        // A crash handler must never crash.
    }
}

// From a background thread once the host address is known.
void crash_report_send_pending(const std::string& hostBaseUrl, const std::string& version,
                               const std::string& installId)
{
    try {
        if (hostBaseUrl.empty()) {
            return;
        }
        std::string base = hostBaseUrl;
        while (!base.empty() && base.back() == '/') {
            base.pop_back();
        }
        const std::string cleanVersion = clean(version, 16);

        // One start of the launcher. Crashes are counted per 100 of these.
        std::string sessionBody = "{\"version\":" + json_text(cleanVersion);
        if (installId.size() == 32) {
            sessionBody += ",\"installId\":" + json_text(clean(installId, 32));
        }
        sessionBody += "}";
        http_post_url(base + "/v1/stats/session", sessionBody, 5000, "Content-Type: application/json\r\n");

        const std::filesystem::path pending = std::filesystem::path(crash_report_folder()) / L"pending_crash.txt";
        std::ifstream in(pending);
        std::string line;
        if (!in || !std::getline(in, line)) {
            return;
        }
        in.close();
        std::vector<std::string> parts;
        std::stringstream split(line);
        std::string part;
        while (std::getline(split, part, '\t')) {
            parts.push_back(part);
        }
        if (parts.size() < 5) {
            std::error_code error;
            std::filesystem::remove(pending, error);
            return;
        }
        const std::string body = "{\"version\":" + json_text(cleanVersion) +
                                 ",\"at\":" + std::to_string(std::strtoll(parts[0].c_str(), nullptr, 10)) +
                                 ",\"kind\":" + json_text(clean(parts[1], 48)) +
                                 ",\"module\":" + json_text(clean(parts[2], 64)) +
                                 ",\"offset\":" + std::to_string(std::strtoull(parts[3].c_str(), nullptr, 10)) +
                                 ",\"code\":" + std::to_string(std::strtoul(parts[4].c_str(), nullptr, 10)) + "}";
        const HttpResponse response =
            http_post_url(base + "/v1/stats/crash", body, 5000, "Content-Type: application/json\r\n");
        if (response.success && response.statusCode == 200) {
            std::error_code error;
            std::filesystem::remove(pending, error);
        }
    } catch (...) {
    }
}

std::wstring game_crash_log_folder()
{
    return (LauncherLog::directory() / L"game crashes").wstring();
}

namespace {

// The Windows error codes a crashed game ends with, in plain words.
std::string describe_exit_code(unsigned long code)
{
    switch (code) {
        case 0xC0000005ul: return "access violation (the game used memory it should not)";
        case 0xC00000FDul: return "stack overflow (the game ran out of room for its own calls)";
        case 0xC0000374ul: return "heap corruption (the game's memory got damaged)";
        case 0xC0000409ul: return "fast fail (the game stopped itself because something was badly wrong)";
        case 0xC000001Dul: return "illegal instruction";
        case 0xC0000094ul: return "divide by zero";
        case 0xC0000017ul: return "out of memory";
        case 0xC0000420ul: return "assertion failure";
        case 0xE06D7363ul: return "C++ exception nobody caught";
        case 0xC000013Aul: return "closed with Ctrl+C or by Windows";
        case 0xC0000142ul: return "a part of the game could not start (DLL start-up failed)";
        default: return "Windows error";
    }
}

std::string hex32(unsigned long value)
{
    char text[16];
    std::snprintf(text, sizeof(text), "0x%08lX", value);
    return text;
}

// "2026-11-15 19-36-02" in the PC's own time (Windows file names cannot
// have colons).
std::string file_time_text(long long unixSeconds)
{
    const std::time_t t = static_cast<std::time_t>(unixSeconds);
    std::tm local{};
    localtime_s(&local, &t);
    char text[32];
    std::strftime(text, sizeof(text), "%Y-%m-%d %H-%M-%S", &local);
    return text;
}

std::string readable_time_text(long long unixSeconds)
{
    const std::time_t t = static_cast<std::time_t>(unixSeconds);
    std::tm local{};
    localtime_s(&local, &t);
    char text[40];
    std::strftime(text, sizeof(text), "%d/%m/%Y %H:%M:%S", &local);
    return text;
}

std::string duration_text(long long seconds)
{
    if (seconds < 0) {
        seconds = 0;
    }
    const long long hours = seconds / 3600, minutes = (seconds % 3600) / 60, rest = seconds % 60;
    std::string out;
    if (hours > 0) {
        out += std::to_string(hours) + " h ";
    }
    if (hours > 0 || minutes > 0) {
        out += std::to_string(minutes) + " min ";
    }
    return out + std::to_string(rest) + " s";
}

// The last `lines` lines of gc_log.txt in the game folder.
std::string gc_log_tail(const std::wstring& gameFolder, std::size_t lines)
{
    if (gameFolder.empty()) {
        return std::string();
    }
    std::ifstream in(std::filesystem::path(gameFolder) / L"gc_log.txt", std::ios::binary);
    if (!in) {
        return std::string();
    }
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    const std::streamoff take = std::min<std::streamoff>(size, 64 * 1024);
    std::string text(static_cast<std::size_t>(take), '\0');
    in.seekg(size - take);
    in.read(&text[0], take);
    text += cs::gc_log_waiting::read_text(gameFolder);  // lines the game had not written yet (gc_log_waiting.hpp)
    std::vector<std::string> all;
    std::stringstream split(text);
    std::string line;
    while (std::getline(split, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        all.push_back(line);
    }
    if (take < size && !all.empty()) {
        all.erase(all.begin());  // the first one is cut in half
    }
    std::string out;
    for (std::size_t i = all.size() > lines ? all.size() - lines : 0; i < all.size(); ++i) {
        out += all[i] + "\r\n";
    }
    return out;
}

// A free "GAME CRASH <time>" name in the folder (" (2)" and so on when two
// crashes land in the same second).
std::filesystem::path free_crash_name(const std::filesystem::path& folder, long long unixSeconds)
{
    const std::string base = "GAME CRASH " + file_time_text(unixSeconds);
    std::error_code error;
    for (int n = 1; n < 100; ++n) {
        const std::string name = n == 1 ? base : base + " (" + std::to_string(n) + ")";
        const std::filesystem::path candidate = folder / std::filesystem::u8path(name);
        if (!std::filesystem::exists(std::filesystem::path(candidate).concat(L".txt"), error)) {
            return candidate;
        }
    }
    return folder / std::filesystem::u8path(base);
}

// 22 Dec 2026: `justWritten` is never removed, even when an older crash
// (one Windows kept while the launcher was closed) sorts below 20 newer
// logs; it is the oldest one left over that goes instead.
void keep_newest_crash_logs(const std::filesystem::path& folder, std::size_t keep,
                            const std::filesystem::path& justWritten)
{
    std::error_code error;
    std::vector<std::filesystem::path> logs;
    for (const auto& entry : std::filesystem::directory_iterator(folder, error)) {
        const std::wstring name = entry.path().filename().wstring();
        if (name.rfind(L"GAME CRASH ", 0) == 0 && entry.path().extension() == L".txt") {
            logs.push_back(entry.path());
        }
    }
    if (logs.size() <= keep) {
        return;
    }
    std::sort(logs.begin(), logs.end());  // the names carry the date and time, oldest first
    std::size_t over = logs.size() - keep;
    for (std::size_t i = 0; i < logs.size() && over > 0; ++i) {
        if (logs[i].filename() == justWritten.filename()) {
            continue;
        }
        std::filesystem::remove(logs[i], error);
        std::filesystem::remove(std::filesystem::path(logs[i]).replace_extension(L".dmp"), error);
        --over;
    }
}

// Writes one GAME CRASH log (and the copy of the crash file, when there is
// one). `fromGame` says the crash file is the game's own one in the game
// folder rather than Windows' (22 Dec 2026). Returns the log's file name for
// the launcher log.
std::string write_game_crash_log(const std::string& version, long long crashedAt, const GameExitDetails* exit,
                                 const GameDumpSummary* summary, const std::filesystem::path* windowsFile,
                                 bool fromGame = false, const std::string& memoryLine = std::string(),
                                 std::filesystem::path* logOut = nullptr, std::filesystem::path* dumpOut = nullptr)
{
    const std::filesystem::path folder = game_crash_log_folder();
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    const std::filesystem::path name = free_crash_name(folder, crashedAt);
    const std::filesystem::path logPath = std::filesystem::path(name).concat(L".txt");

    // A crash file over the size limit is not copied (game_crash_file.hpp):
    // twenty whole-memory files would be gigabytes in the launcher folder.
    bool copied = false;
    bool tooBig = false;
    if (windowsFile != nullptr) {
        std::error_code sizeError;
        const std::uintmax_t bytes = std::filesystem::file_size(*windowsFile, sizeError);
        tooBig = !sizeError && bytes > game_crash_file::kMaxCopyBytes;
        if (!tooBig) {
            std::error_code copyError;
            copied = std::filesystem::copy_file(*windowsFile, std::filesystem::path(name).concat(L".dmp"),
                                                std::filesystem::copy_options::overwrite_existing, copyError);
        }
    }

    std::ofstream out(logPath, std::ios::binary | std::ios::trunc);
    out << "CS:GO PROJECT - GAME CRASH\r\n";
    out << "=============================\r\n\r\n";
    out << "When:              " << readable_time_text(crashedAt) << " (time on this PC)\r\n";
    out << "Launcher version:  " << clean(version, 16) << "\r\n";
    if (exit != nullptr) {
        out << "Game ran for:      " << duration_text(exit->ranSeconds) << "\r\n";
        out << "In a match:        " << (exit->inMatch ? "yes" : "no") << " (matchmaking state: "
            << (exit->phase.empty() ? std::string("none") : clean(exit->phase, 32)) << ")\r\n";
        out << "Exit code:         " << hex32(exit->exitCode) << " - " << describe_exit_code(exit->exitCode) << "\r\n";
    }
    if (exit != nullptr && !exit->engineError.empty()) {
        out << "The game said:     " << exit->engineError << "\r\n";
    }
    if (exit != nullptr && !exit->memoryBreakdown.empty()) {
        out << "Memory just before: " << exit->memoryBreakdown << "\r\n";
    }
    if (summary != nullptr) {
        char offset[32];
        std::snprintf(offset, sizeof(offset), "0x%llX", summary->offset);
        out << "Crashed in:        " << clean(summary->module, 64) << " at " << offset << "\r\n";
        out << "Windows error:     " << hex32(summary->code) << " - " << describe_exit_code(summary->code) << "\r\n";
        out << "Why:               " << dump_crash_reason(*summary) << "\r\n";
        const std::string detail = dump_crash_detail(*summary);
        if (!detail.empty()) {
            out << "Details:           " << detail << "\r\n";
        }
        // 22 Dec 2026: a crash inside a graphics driver says which, and how old.
        const std::string maker = game_problem::graphics_driver_maker(summary->module);
        if (!maker.empty()) {
            const std::string version =
                game_problem::driver_version_text(maker, summary->moduleVersionHigh, summary->moduleVersionLow);
            out << "Graphics driver:   " << maker << (version.empty() ? std::string() : " " + version);
            if (game_problem::plausible_build_date(summary->moduleStamp, static_cast<long long>(std::time(nullptr)))) {
                const std::time_t t = static_cast<std::time_t>(summary->moduleStamp);
                std::tm utc{};
                gmtime_s(&utc, &t);
                char date[16];
                std::strftime(date, sizeof(date), "%Y-%m-%d", &utc);
                out << ", built " << date;
            }
            out << ". The crash was inside the graphics driver: updating it from the maker's website\r\n"
                   "                   is the usual fix.\r\n";
        }
    }
    // The crash record (22 Dec 2026), the same text the host gets.
    {
        const auto parts = dump_crash_record_parts(summary, exit, memoryLine);
        if (!parts.empty()) {
            out << "\r\nCrash record (for the CS:GO Project team):\r\n";
            for (const auto& part : parts) {
                std::string label = part.first + ":";
                label.resize((std::max<std::size_t>)(label.size() + 1, 20), ' ');
                out << "  " << label << part.second << "\r\n";
            }
        }
    }
    out << "\r\n";
    if (windowsFile != nullptr) {
        out << (fromGame ? "The game's crash file: " : "Windows' crash file: ")
            << (copied ? narrow_ascii(std::filesystem::path(name).filename().wstring()) + ".dmp, next to this file"
                       : std::string(tooBig ? "too big to copy here" : "could not be copied"))
            << " (the original is " << narrow_ascii(windowsFile->filename().wstring())
            << (fromGame ? " in the game folder).\r\n" : " in %LOCALAPPDATA%\\CrashDumps).\r\n");
        out << (copied ? "Send this file and the .dmp file to the CS:GO Project team.\r\n"
                       : "Send this file and the original crash file to the CS:GO Project team.\r\n");
        out << (copied ? "The .dmp file holds the names of some files and folders on this PC, which can include\r\n"
                         "your Windows user name.\r\n"
                       : "The crash file holds the names of some files and folders on this PC, which can include\r\n"
                         "your Windows user name.\r\n");
    } else {
        out << "Windows did not save a crash file for this one. Newer installers turn\r\n"
               "that on, so updating with the installer means the next crash has one.\r\n"
               "Send this file to the CS:GO Project team.\r\n";
    }
    if (exit != nullptr) {
        const std::string tail = gc_log_tail(exit->gameFolder, 60);
        if (!tail.empty()) {
            out << "\r\nLast lines of gc_log.txt (the game folder):\r\n";
            out << "-------------------------------------------\r\n";
            out << tail;
        }
    }
    out.close();
    keep_newest_crash_logs(folder, 20, logPath);
    if (logOut != nullptr) {
        *logOut = logPath;
    }
    if (dumpOut != nullptr) {
        *dumpOut = copied ? std::filesystem::path(name).concat(L".dmp")
                          : windowsFile != nullptr ? *windowsFile : std::filesystem::path();
    }
    return narrow_ascii(logPath.filename().wstring());
}

}  // namespace

// The game's own fatal error message for a game that ended at `exitedAt` (unix
// seconds), or empty (19 Nov 2026).
std::string game_engine_error_note(const std::wstring& gameFolder, long long exitedAt)
{
    try {
        if (gameFolder.empty()) {
            return std::string();
        }
        std::ifstream in(std::filesystem::path(gameFolder) / L"cs_engine_error.txt", std::ios::binary);
        if (!in) {
            return std::string();
        }
        // Pairs of lines: the time, then the message. The last pair written
        // in the three minutes before the game ended is the one.
        std::string found;
        std::string timeLine;
        std::string message;
        int pairs = 0;
        while (pairs < 8 && std::getline(in, timeLine) && std::getline(in, message)) {
            ++pairs;
            char* end = nullptr;
            const long long writtenAt = std::strtoll(timeLine.c_str(), &end, 10);
            if (end == timeLine.c_str() || writtenAt <= 0) {
                continue;
            }
            if (writtenAt <= exitedAt + 30 && exitedAt - writtenAt <= 180) {
                found = message;
            }
        }
        while (!found.empty() && (found.back() == '\r' || found.back() == ' ')) {
            found.pop_back();
        }
        // Plain printable characters only, and nothing that could break the
        // line it is sent in.
        std::string out;
        for (const char c : found) {
            if (out.size() >= 400) {
                break;
            }
            const unsigned char u = static_cast<unsigned char>(c);
            out.push_back((u >= 32 && u < 127 && c != '"' && c != '\\') ? c : '_');
        }
        return out;
    } catch (...) {
        return std::string();
    }
}

// The GC's last "memory: breakdown: ..." line in gc_log.txt from the three
// minutes before a game that ended at `exitedAt` (unix seconds), or empty (20
// Dec 2026).
std::string game_memory_breakdown(const std::wstring& gameFolder, long long exitedAt)
{
    try {
        if (gameFolder.empty()) {
            return std::string();
        }
        std::ifstream in(std::filesystem::path(gameFolder) / L"gc_log.txt", std::ios::binary);
        if (!in) {
            return std::string();
        }
        // The end of the log only. A game started again straight away writes
        // about 80 KB of its own first, so more than gc_log_tail reads.
        in.seekg(0, std::ios::end);
        const std::streamoff size = in.tellg();
        if (size <= 0) {
            return std::string();
        }
        const std::streamoff take = std::min<std::streamoff>(size, 512 * 1024);
        std::string text(static_cast<std::size_t>(take), '\0');
        in.seekg(size - take);
        in.read(&text[0], take);
        text.resize(static_cast<std::size_t>(std::max<std::streamsize>(0, in.gcount())));
        text += cs::gc_log_waiting::read_text(gameFolder);  // lines the game had not written yet (gc_log_waiting.hpp)
        return memory_breakdown_from_log(text, exitedAt);
    } catch (...) {
        return std::string();
    }
}

// The last "memory:" line the GC wrote to gc_log.txt while the game that ended
// at `exitedAt` ran for `ranSeconds` (without the time and "memory: "), or
// empty. At most 400 letters. Never throws.
std::string game_last_memory_line(const std::wstring& gameFolder, long long exitedAt, long long ranSeconds)
{
    try {
        if (gameFolder.empty() || exitedAt <= 0) {
            return std::string();
        }
        std::ifstream in(std::filesystem::path(gameFolder) / L"gc_log.txt", std::ios::binary);
        if (!in) {
            return std::string();
        }
        in.seekg(0, std::ios::end);
        const std::streamoff size = in.tellg();
        if (size <= 0) {
            return std::string();
        }
        const std::streamoff take = std::min<std::streamoff>(size, 512 * 1024);
        std::string text(static_cast<std::size_t>(take), '\0');
        in.seekg(size - take);
        in.read(&text[0], take);
        text.resize(static_cast<std::size_t>(std::max<std::streamsize>(0, in.gcount())));
        text += cs::gc_log_waiting::read_text(gameFolder);  // lines the game had not written yet (gc_log_waiting.hpp)
        // "[2026-12-22 18:34:09] memory: 3132 MB of ..." in the PC's own time.
        // Only a line written while that game ran counts.
        const long long from = exitedAt - (ranSeconds > 0 ? ranSeconds : 0) - 5;
        std::string found;
        std::stringstream lines(text);
        std::string line;
        while (std::getline(lines, line)) {
            static const char kMark[] = "] memory: ";
            const std::size_t mark = line.find(kMark);
            if (line.size() < 22 || line[0] != '[' || mark != 20) {
                continue;
            }
            std::tm local{};
            if (std::sscanf(line.c_str(), "[%4d-%2d-%2d %2d:%2d:%2d]", &local.tm_year, &local.tm_mon, &local.tm_mday,
                            &local.tm_hour, &local.tm_min, &local.tm_sec) != 6) {
                continue;
            }
            local.tm_year -= 1900;
            local.tm_mon -= 1;
            local.tm_isdst = -1;
            const long long at = static_cast<long long>(std::mktime(&local));
            if (at < from || at > exitedAt + 30) {
                continue;
            }
            found = line.substr(mark + sizeof(kMark) - 1);
        }
        while (!found.empty() && (found.back() == '\r' || found.back() == ' ')) {
            found.pop_back();
        }
        return printable(found, 400);
    } catch (...) {
        return std::string();
    }
}

// The one lock for the game's crash files: the start-up check, a game that
// has just crashed and the 7-day clean-up take turns (22 Dec 2026).
static std::mutex& crash_files_busy()
{
    static std::mutex busy;
    return busy;
}

// The game's own crash file ("CS:GO Project_<date>_<time>_..._crash.mdmp" in the
// game folder) written while the game that ended at `exitedAt` (unix seconds)
// ran for `ranSeconds`, or empty (22 Dec 2026).
std::wstring game_own_crash_file(const std::wstring& gameFolder, long long exitedAt, long long ranSeconds)
{
    try {
        if (gameFolder.empty() || exitedAt <= 0) {
            return std::wstring();
        }
        const long long sinceExit = static_cast<long long>(std::time(nullptr)) - exitedAt;
        const auto now = std::filesystem::file_time_type::clock::now();
        std::vector<game_crash_file::Candidate> candidates;
        std::vector<std::filesystem::path> paths;
        std::error_code error;
        // The game folder itself only, not the folders under it.
        for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::path(gameFolder), error)) {
            const std::wstring name = entry.path().filename().wstring();
            if (!game_crash_file::is_crash_file_name(name)) {
                continue;
            }
            std::error_code fileError;
            if (!entry.is_regular_file(fileError) || fileError) {
                continue;
            }
            const auto changed = std::filesystem::last_write_time(entry.path(), fileError);
            if (fileError) {
                continue;
            }
            const std::uintmax_t bytes = std::filesystem::file_size(entry.path(), fileError);
            if (fileError) {
                continue;
            }
            game_crash_file::Candidate c;
            c.name = name;
            c.bytes = bytes;
            c.ageSeconds = std::chrono::duration_cast<std::chrono::seconds>(now - changed).count();
            candidates.push_back(c);
            paths.push_back(entry.path());
        }
        const int at = game_crash_file::pick(candidates, sinceExit, ranSeconds);
        return at < 0 ? std::wstring() : paths[static_cast<std::size_t>(at)].wstring();
    } catch (...) {
        return std::wstring();
    }
}

std::string game_crash_reports_send(const std::string& hostBaseUrl, const std::string& version,
                                    const GameExitDetails* exit, GameCrashForPage* pageOut)
{
    // One at a time: the start-up check and a just-crashed game can overlap.
    std::lock_guard<std::mutex> lock(crash_files_busy());
    std::string reasonForThisExit;
    try {
        const std::filesystem::path sentFile = std::filesystem::path(crash_report_folder()) / L"game_dumps_sent.txt";

        std::vector<std::string> sentOrder;
        std::set<std::string> sent;
        {
            std::ifstream in(sentFile);
            std::string line;
            while (std::getline(in, line)) {
                if (!line.empty() && sent.insert(line).second) {
                    sentOrder.push_back(line);
                }
            }
        }

        // Windows' crash files of the game from the last 14 days, oldest first.
        std::error_code error;
        std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> found;
        wchar_t buffer[MAX_PATH] = {};
        const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, MAX_PATH);
        if (length > 0 && length < MAX_PATH) {
            const std::filesystem::path dumps = std::filesystem::path(buffer) / L"CrashDumps";
            const auto now = std::filesystem::file_time_type::clock::now();
            for (const auto& entry : std::filesystem::directory_iterator(dumps, error)) {
                const std::wstring name = lower_wide(entry.path().filename().wstring());
                if (name.rfind(L"CSGO Project.exe.", 0) != 0 || entry.path().extension() != L".dmp") {
                    continue;
                }
                std::error_code timeError;
                const auto changed = std::filesystem::last_write_time(entry.path(), timeError);
                if (timeError) {
                    continue;
                }
                const auto age = now - changed;
                // Younger than 10 seconds: Windows may still be writing it.
                if (age < std::chrono::seconds(10) || age > std::chrono::hours(24 * 14)) {
                    continue;
                }
                found.emplace_back(changed, entry.path());
            }
        }
        std::sort(found.begin(), found.end());

        std::string base = hostBaseUrl;
        while (!base.empty() && base.back() == '/') {
            base.pop_back();
        }
        const std::string cleanVersion = clean(version, 16);
        bool changedList = false;
        bool hostDown = base.empty();
        bool exitUsed = false;
        int handled = 0;
        // The GC's last memory line of the game that has just ended (22 Dec 2026).
        const std::string memoryLine =
            exit != nullptr ? game_last_memory_line(exit->gameFolder, exit->exitedAt, exit->ranSeconds) : std::string();
        // One crash file: the GAME CRASH log, the launcher log and the one
        // line to the host. Handled once, written once: a host that was not
        // answering only costs the dashboard that one line, never a second
        // log or a second count.
        const auto handle = [&](const std::filesystem::path& file, const std::string& key, bool isThisExit,
                                bool fromGame, const GameDumpSummary& summary, bool readable) {
            const long long crashedAt = summary.at > 0 ? summary.at
                                        : isThisExit && exit->exitedAt > 0
                                            ? exit->exitedAt
                                            : static_cast<long long>(std::time(nullptr));
            if (isThisExit && readable) {
                reasonForThisExit = dump_crash_reason(summary);
            }
            std::filesystem::path logPath, dumpPath;
            const std::string logName = write_game_crash_log(cleanVersion, crashedAt, isThisExit ? exit : nullptr,
                                                             readable ? &summary : nullptr, &file, fromGame,
                                                             isThisExit ? memoryLine : std::string(), &logPath,
                                                             &dumpPath);
            if (isThisExit && pageOut != nullptr) {
                pageOut->filled = true;
                pageOut->crashedAt = crashedAt;
                pageOut->inMatch = exit->inMatch;
                pageOut->logPath = logPath.wstring();
                pageOut->dumpPath = dumpPath.wstring();
                if (!dumpPath.empty()) {
                    std::error_code sizeError;
                    const std::uintmax_t size = std::filesystem::file_size(dumpPath, sizeError);
                    pageOut->dumpSize = sizeError ? 0 : static_cast<unsigned long long>(size);
                }
                if (readable) {
                    char where[96];
                    std::snprintf(where, sizeof(where), "%s + 0x%llX", clean(summary.module, 64).c_str(),
                                  summary.offset);
                    pageOut->place = where;
                    pageOut->code = code_in_words(summary.code);
                    pageOut->reason = dump_crash_reason(summary);
                    pageOut->signature = game_problem::crash_signature(summary.module, summary.offset);
                    pageOut->driverMaker = game_problem::graphics_driver_maker(summary.module);
                    if (!pageOut->driverMaker.empty()) {
                        pageOut->driverVersion = game_problem::driver_version_text(
                            pageOut->driverMaker, summary.moduleVersionHigh, summary.moduleVersionLow);
                        if (game_problem::plausible_build_date(summary.moduleStamp,
                                                               static_cast<long long>(std::time(nullptr)))) {
                            pageOut->driverBuiltAt = summary.moduleStamp;
                        }
                    }
                } else {
                    pageOut->code = code_in_words(exit->exitCode);
                    pageOut->signature = "exit " + hex32(exit->exitCode);
                }
            }
            if (readable) {
                char where[96];
                std::snprintf(where, sizeof(where), " + 0x%llX, Windows code 0x%08lX", summary.offset, summary.code);
                const std::string detail = dump_crash_detail(summary);
                log_info("crash", "The game crashed in " + clean(summary.module, 64) + where + ". " +
                                      dump_crash_reason(summary) + (detail.empty() ? std::string() : " (" + detail + ")") +
                                      (fromGame ? ". From the game's own crash file" : "") +
                                      ". Written to logs\\game crashes\\" + logName);
                if (!hostDown) {
                    // 22 Dec 2026: "detail" is the crash record, text only.
                    const std::string record = dump_crash_record(
                        dump_crash_record_parts(&summary, isThisExit ? exit : nullptr,
                                                isThisExit ? memoryLine : std::string()));
                    const std::string body = "{\"version\":" + json_text(cleanVersion) +
                                             ",\"at\":" + std::to_string(crashedAt) +
                                             ",\"kind\":\"game\"" +
                                             ",\"module\":" + json_text(clean(summary.module, 64)) +
                                             ",\"offset\":" + std::to_string(summary.offset) +
                                             ",\"code\":" + std::to_string(summary.code) +
                                             ",\"detail\":" + json_text(record) + "}";
                    const HttpResponse response =
                        http_post_url(base + "/v1/stats/crash", body, 5000, "Content-Type: application/json\r\n");
                    hostDown = !response.success || response.statusCode != 200;
                }
            } else {
                log_info("crash", std::string(fromGame ? "The game's own crash file" : "A Windows crash file of the game") +
                                      " could not be read: " + narrow_ascii(file.filename().wstring()) +
                                      ". Written to logs\\game crashes\\" + logName);
            }
            sent.insert(key);
            sentOrder.push_back(key);
            changedList = true;
        };

        for (const auto& item : found) {
            if (handled >= 5) {
                break;  // the rest next time
            }
            std::error_code keyError;
            const std::string key = dump_key(item.second, keyError);
            if (keyError || sent.count(key) != 0) {
                continue;
            }
            // The game that has just ended is this crash file when the two
            // times are within two minutes of each other.
            GameDumpSummary summary;
            const bool readable = summarise_game_dump(item.second, summary);
            const long long fileAt = summary.at > 0 ? summary.at : static_cast<long long>(std::time(nullptr));
            const bool isThisExit = exit != nullptr && !exitUsed && std::llabs(fileAt - exit->exitedAt) <= 120;
            exitUsed = exitUsed || isThisExit;
            handle(item.second, key, isThisExit, false, summary, readable);
            ++handled;
        }

        // THE GAME'S OWN CRASH FILE (22 Dec 2026). When Windows kept nothing
        // for the game that has just ended, the game may have caught the
        // crash itself and written "CS:GO Project_..._crash.mdmp" in its
        // folder. Only a file written while that game ran counts, never an
        // older one, and it is remembered in the same list (with "game|" in
        // front) so it is never sent twice.
        if (exit != nullptr && !exitUsed) {
            const std::wstring own = game_own_crash_file(exit->gameFolder, exit->exitedAt, exit->ranSeconds);
            if (!own.empty()) {
                const std::filesystem::path file(own);
                std::error_code keyError;
                const std::string key = "game|" + dump_key(file, keyError);
                if (!keyError) {
                    exitUsed = true;  // a file already handled is not written up again either
                    if (sent.count(key) == 0) {
                        GameDumpSummary summary;
                        const bool readable = summarise_game_dump(file, summary);
                        handle(file, key, true, true, summary, readable);
                    }
                }
            }
        }

        // The game crashed but left no crash file at all (the installer has
        // not turned Windows' one on yet on this PC): the log is still written.
        if (exit != nullptr && !exitUsed) {
            const long long crashedAt = exit->exitedAt > 0 ? exit->exitedAt : static_cast<long long>(std::time(nullptr));
            std::filesystem::path logPath;
            const std::string logName =
                write_game_crash_log(cleanVersion, crashedAt, exit, nullptr, nullptr, false, memoryLine, &logPath);
            if (pageOut != nullptr) {
                pageOut->filled = true;
                pageOut->crashedAt = crashedAt;
                pageOut->inMatch = exit->inMatch;
                pageOut->logPath = logPath.wstring();
                pageOut->code = code_in_words(exit->exitCode);
                pageOut->signature = "exit " + hex32(exit->exitCode);
            }
            log_info("crash", "The game crashed (exit code " + hex32(exit->exitCode) +
                                  ") with no crash file. Written to logs\\game crashes\\" + logName);
        }

        if (changedList) {
            std::filesystem::create_directories(sentFile.parent_path(), error);
            std::ofstream out(sentFile, std::ios::trunc);
            const std::size_t start = sentOrder.size() > 40 ? sentOrder.size() - 40 : 0;
            for (std::size_t i = start; i < sentOrder.size(); ++i) {
                out << sentOrder[i] << '\n';
            }
        }
    } catch (...) {
    }
    return reasonForThisExit;
}

// Removes old crash files from the game folder.
OldCrashFilesCleared game_old_crash_files_clear(const std::wstring& gameFolder, bool gameRunning)
{
    OldCrashFilesCleared result;
    if (gameRunning || gameFolder.empty()) {
        return result;
    }
    try {
        const auto now = std::filesystem::file_time_type::clock::now();
        std::error_code error;
        // The game folder itself only, never the folders under it.
        for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::path(gameFolder), error)) {
            const std::wstring name = entry.path().filename().wstring();
            if (!game_crash_file::is_crash_file_name(name)) {
                continue;
            }
            // A plain file only: not a folder, and not a link to a file
            // somewhere else.
            std::error_code fileError;
            const std::filesystem::file_status status = entry.symlink_status(fileError);
            const bool plainFile = !fileError && std::filesystem::is_regular_file(status);
            const auto changed = std::filesystem::last_write_time(entry.path(), fileError);
            if (fileError) {
                continue;
            }
            const long long ageSeconds = std::chrono::duration_cast<std::chrono::seconds>(now - changed).count();
            if (!game_crash_file::remove_when_old(name, plainFile, ageSeconds, false)) {
                continue;
            }
            const std::uintmax_t bytes = std::filesystem::file_size(entry.path(), fileError);
            if (fileError) {
                continue;
            }
            // Windows refuses a file that is still open, so a file the game
            // is writing stays.
            if (std::filesystem::remove(entry.path(), fileError) && !fileError) {
                ++result.removed;
                result.bytes += bytes;
            } else {
                ++result.failed;
            }
        }
    } catch (...) {
    }
    return result;
}

// Is a game running: any CSGO Project.exe (or the old csgo_runtime.exe)
// anywhere, or any program started from `gameFolder`? True when it cannot tell.
// Never throws.
bool game_running_now(const std::wstring& gameFolder)
{
    try {
        const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot == INVALID_HANDLE_VALUE) {
            return true;  // cannot tell, so treat it as running
        }
        std::wstring folder = lower_wide(std::filesystem::path(gameFolder).lexically_normal().wstring());
        while (folder.size() > 3 && (folder.back() == L'\\' || folder.back() == L'/')) {
            folder.pop_back();
        }
        const DWORD self = GetCurrentProcessId();
        bool running = false;
        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        for (BOOL more = Process32FirstW(snapshot, &entry); more && !running;
             more = Process32NextW(snapshot, &entry)) {
            if (entry.th32ProcessID == self || entry.th32ProcessID == 0) {
                continue;
            }
            const std::wstring exe = lower_wide(entry.szExeFile);
            // By name first: a game running as administrator cannot be asked
            // where it was started from, but its name still shows.
            if (exe == L"CSGO Project.exe" || exe == L"csgo_runtime.exe") {
                running = true;
                break;
            }
            if (folder.empty()) {
                continue;
            }
            const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
            if (process == nullptr) {
                continue;
            }
            wchar_t image[MAX_PATH * 2] = {};
            DWORD length = static_cast<DWORD>(sizeof(image) / sizeof(image[0]));
            if (QueryFullProcessImageNameW(process, 0, image, &length) != 0) {
                const std::wstring parent =
                    lower_wide(std::filesystem::path(std::wstring(image, length)).parent_path().lexically_normal().wstring());
                running = parent == folder;
            }
            CloseHandle(process);
        }
        CloseHandle(snapshot);
        return running;
    } catch (...) {
        return true;
    }
}

std::string game_old_crash_files_note(const OldCrashFilesCleared& cleared)
{
    if (cleared.removed <= 0 && cleared.failed <= 0) {
        return std::string();
    }
    char size[32];
    std::snprintf(size, sizeof(size), "%.1f MB", static_cast<double>(cleared.bytes) / (1024.0 * 1024.0));
    return "Old game crash files: removed " + std::to_string(cleared.removed) +
           " older than 7 days from the game folder (" + size + ")" +
           (cleared.failed > 0 ? ", " + std::to_string(cleared.failed) + " could not be removed" : std::string()) + ".";
}

// For the launcher start, from a background thread, after
// game_crash_reports_send: checks for a running game, clears the old crash files
// and writes the count and total size to the launcher log.
void game_old_crash_files_tidy(const std::wstring& gameFolder)
{
    try {
        if (gameFolder.empty()) {
            return;
        }
        std::lock_guard<std::mutex> lock(crash_files_busy());
        if (game_running_now(gameFolder)) {
            log_info("crash", "Old game crash files: a game is running, so none were looked at this time.");
            return;
        }
        const std::string note = game_old_crash_files_note(game_old_crash_files_clear(gameFolder, false));
        if (!note.empty()) {
            log_info("crash", note);
        }
    } catch (...) {
    }
}


}  // namespace cs
