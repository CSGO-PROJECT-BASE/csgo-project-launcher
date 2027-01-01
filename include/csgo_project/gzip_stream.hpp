#pragma once

// A small gzip reader that unpacks a .gz file a piece at a time (1 Nov 2026).
//
// The match recordings are kept as <recording>.dem.gz (made by plain gzip on
// the Linux servers), and the launcher has no zlib. Recordings unpack to
// 100-400 MB, so this never holds the whole thing in memory: it keeps one
// 64 KB piece of the packed file, the 32 KB of history that DEFLATE needs to
// copy repeated runs from, and the caller's own output buffer. That is all.
//
// What it handles, and why each part is there:
//   - the gzip header, including the optional extra field, stored file name,
//     comment and header checksum, because gzip and other tools may write any
//     of them;
//   - all three DEFLATE block kinds (stored, fixed Huffman and dynamic
//     Huffman), because gzip picks whichever is smallest for each block;
//   - the CRC32 and length check at the end, so a damaged or cut-short
//     download is refused instead of being handed on as a broken recording.
//     The length is the real length modulo 2^32, as gzip writes it;
//   - several gzip files joined end to end (gzip treats that as one file).
//
// Anything malformed stops the read with a plain message. It never reads or
// writes outside its own buffers, whatever the input bytes are.

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace cs {

// True if the first two bytes are the gzip magic, 1F 8B.
bool looks_like_gzip(const unsigned char* data, std::size_t size);

// CRC32 as gzip uses it (the same as zlib's crc32). Start with crc = 0.
std::uint32_t gzip_crc32(std::uint32_t crc, const unsigned char* data, std::size_t size);

class GzipReader {
public:
    GzipReader();
    ~GzipReader();
    GzipReader(const GzipReader&) = delete;
    GzipReader& operator=(const GzipReader&) = delete;

    // Opens a .gz file on disk. Nothing is read beyond the first piece yet.
    bool open_file(const std::string& path, std::string& errorOut);

    // Reads from memory instead (used by the tests). The memory must stay
    // alive until the reader is finished with it.
    void open_memory(const unsigned char* data, std::size_t size);

    // Unpacks up to `capacity` bytes into `out`. `got` is how many were
    // written. Returns false if the file is damaged or cut short, with the
    // reason in errorOut. When everything has been unpacked and the checks at
    // the end have passed, finished() becomes true and later reads give 0.
    bool read(unsigned char* out, std::size_t capacity, std::size_t& got,
              std::string& errorOut);

    bool finished() const { return state_ == State::Done; }

    // Total unpacked bytes handed out so far (not cut to 32 bits).
    std::uint64_t total_out() const { return totalOut_; }

    // A Huffman code table. Public only so the .cpp helper functions can
    // build it; callers have no use for it.
    struct Huffman {
        // Fast table: the next 10 bits (in stream order) give the symbol in
        // the low 16 bits and the code length above them. A length of 0 means
        // the code is longer than 10 bits, or not a valid code.
        std::uint32_t fast[1 << 10];
        // The slow but complete form: how many codes of each length, and the
        // symbols in code order.
        std::uint16_t count[16];
        std::uint16_t symbol[320];
    };

private:
    enum class State { MemberStart, BlockHeader, Stored, Codes, Trailer, AfterMember, Done, Failed };

    bool fail(const std::string& why, std::string& errorOut);
    void refill();
    bool need_bits(int n);
    std::uint32_t take_bits(int n);
    bool decode(const Huffman& h, int& symbol);
    bool read_member_header(std::string& errorOut);
    bool read_dynamic_tables(std::string& errorOut);
    bool read_byte(unsigned& value);
    bool fill_input();
    void reset_source();

    // Where the packed bytes come from.
    std::ifstream file_;
    bool fromFile_ = false;
    const unsigned char* mem_ = nullptr;
    std::size_t memSize_ = 0;
    std::size_t memPos_ = 0;
    std::vector<unsigned char> inBuf_;   // 64 KB piece of the packed file
    const unsigned char* inData_ = nullptr;  // inBuf_, or the memory given
    std::size_t inPos_ = 0;
    std::size_t inEnd_ = 0;
    bool inEof_ = false;

    // Bits not used yet, oldest in the lowest bit (DEFLATE packs that way).
    std::uint64_t bitBuf_ = 0;
    int bitCount_ = 0;

    State state_ = State::Failed;
    bool lastBlock_ = false;
    std::uint32_t storedLeft_ = 0;
    std::uint32_t copyLeft_ = 0;   // a repeat that did not fit in the last read
    std::uint32_t copyDist_ = 0;
    // Code tables: the current block's own (dynamic) ones, the fixed ones
    // DEFLATE defines, and the small table used to read dynamic tables.
    std::unique_ptr<Huffman> dynLit_, dynDist_, fixedLit_, fixedDist_, lenCodes_;
    const Huffman* lit_ = nullptr;   // literal and length codes for this block
    const Huffman* dist_ = nullptr;  // distance codes for this block

    std::vector<unsigned char> window_;  // the last 32 KB unpacked
    std::uint32_t windowPos_ = 0;
    std::uint64_t memberOut_ = 0;      // bytes unpacked in this gzip member
    std::uint64_t totalOut_ = 0;
    unsigned membersDone_ = 0;         // gzip members fully read and checked
    std::uint32_t crc_ = 0;
    std::string error_;
};

// Unpacks a whole .gz file to another file (used by the tests and handy for
// checking a recording by hand). Writes outPath + ".tmp" and renames it.
bool gunzip_file(const std::string& gzPath, const std::string& outPath, std::string& errorOut);

}  // namespace cs
