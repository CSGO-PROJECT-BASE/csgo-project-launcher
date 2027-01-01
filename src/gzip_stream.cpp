// A small streaming gzip reader. See gzip_stream.hpp for what it is for.
//
// The DEFLATE format is RFC 1951 and the gzip wrapper is RFC 1952. The checks
// on Huffman tables follow what zlib accepts and refuses, so a file gzip made
// unpacks here, and a file zlib would call damaged is refused here too.

#include "csgo_project/gzip_stream.hpp"

#include <array>
#include <cstring>
#include <filesystem>
#include <system_error>

namespace cs {

namespace {

constexpr std::size_t kInputPiece = 64 * 1024;
constexpr std::uint32_t kWindowSize = 32 * 1024;  // DEFLATE never looks further back
constexpr std::uint32_t kWindowMask = kWindowSize - 1;

// Gzip header flag bits (RFC 1952). The top three bits are reserved and a
// file that sets them is not one we understand.
constexpr unsigned kFlagHeaderCrc = 0x02;
constexpr unsigned kFlagExtra = 0x04;
constexpr unsigned kFlagName = 0x08;
constexpr unsigned kFlagComment = 0x10;
constexpr unsigned kFlagReserved = 0xE0;

// Length and distance tables from RFC 1951, section 3.2.5.
const std::uint16_t kLengthBase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,
                                       15, 17, 19, 23, 27, 31, 35, 43, 51,  59,
                                       67, 83, 99, 115, 131, 163, 195, 227, 258};
const std::uint8_t kLengthExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                       2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
const std::uint16_t kDistBase[30] = {1,    2,    3,    4,    5,    7,     9,     13,    17,  25,
                                     33,   49,   65,   97,   129,  193,   257,   385,   513, 769,
                                     1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
const std::uint8_t kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                     6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

// The order the code length code lengths are stored in (RFC 1951, 3.2.7).
const std::uint8_t kCodeLengthOrder[19] = {16, 17, 18, 0, 8,  7, 9,  6, 10, 5,
                                           11, 4,  12, 3, 13, 2, 14, 1, 15};

const char* const kCutShort =
    "the .gz file ends too early (it was cut short or not fully downloaded)";

const std::array<std::uint32_t, 256>& crc_table()
{
    static const std::array<std::uint32_t, 256> table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    return table;
}

// Builds a code table from a list of code lengths. Returns how much of the
// code space is left unused: 0 means a complete code, more than 0 an
// incomplete one, and below 0 means the lengths ask for more codes than can
// exist (over-subscribed), which is always an error. `longest` gets the
// longest length used (0 if no symbol has a code).
int build_huffman(GzipReader::Huffman& h, const unsigned char* lengths, int n, int& longest)
{
    std::memset(h.count, 0, sizeof(h.count));
    for (int i = 0; i < n; ++i) h.count[lengths[i]]++;
    h.count[0] = 0;

    longest = 0;
    int left = 1;
    for (int len = 1; len <= 15; ++len) {
        left <<= 1;
        left -= h.count[len];
        if (left < 0) return left;
        if (h.count[len]) longest = len;
    }

    std::uint16_t offsets[16];
    offsets[1] = 0;
    for (int len = 1; len < 15; ++len) offsets[len + 1] = static_cast<std::uint16_t>(offsets[len] + h.count[len]);
    for (int i = 0; i < n; ++i)
        if (lengths[i]) h.symbol[offsets[lengths[i]]++] = static_cast<std::uint16_t>(i);

    // The fast table. Codes are sent highest bit first but the bit reader
    // gives the oldest bit lowest, so each code is reversed before it is used
    // as an index, then repeated for every value of the bits after it.
    std::memset(h.fast, 0, sizeof(h.fast));
    unsigned code = 0;
    int index = 0;
    for (int len = 1; len <= 10; ++len) {
        for (int k = 0; k < h.count[len]; ++k) {
            unsigned reversed = 0;
            for (int b = 0; b < len; ++b) reversed |= ((code >> b) & 1u) << (len - 1 - b);
            const std::uint32_t entry = h.symbol[index] | (static_cast<std::uint32_t>(len) << 16);
            for (unsigned j = reversed; j < (1u << 10); j += (1u << len)) h.fast[j] = entry;
            ++index;
            ++code;
        }
        code <<= 1;
    }
    return left;
}

}  // namespace

bool looks_like_gzip(const unsigned char* data, std::size_t size)
{
    return size >= 2 && data[0] == 0x1F && data[1] == 0x8B;
}

std::uint32_t gzip_crc32(std::uint32_t crc, const unsigned char* data, std::size_t size)
{
    const auto& table = crc_table();
    crc = ~crc;
    for (std::size_t i = 0; i < size; ++i) crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

GzipReader::GzipReader()
    : inBuf_(kInputPiece), dynLit_(new Huffman), dynDist_(new Huffman), fixedLit_(new Huffman),
      fixedDist_(new Huffman), lenCodes_(new Huffman), window_(kWindowSize)
{
    // The fixed codes from RFC 1951, section 3.2.6. Literal/length symbols
    // 286 and 287 and distance symbols 30 and 31 can be read but are not
    // allowed, which the decoder checks when it meets them.
    unsigned char lengths[288];
    for (int i = 0; i < 144; ++i) lengths[i] = 8;
    for (int i = 144; i < 256; ++i) lengths[i] = 9;
    for (int i = 256; i < 280; ++i) lengths[i] = 7;
    for (int i = 280; i < 288; ++i) lengths[i] = 8;
    int longest = 0;
    build_huffman(*fixedLit_, lengths, 288, longest);
    for (int i = 0; i < 30; ++i) lengths[i] = 5;
    build_huffman(*fixedDist_, lengths, 30, longest);
}

GzipReader::~GzipReader() = default;

// Closes the source and starts afresh.
void GzipReader::reset_source()
{
    if (file_.is_open()) file_.close();
    fromFile_ = false;
    mem_ = nullptr;
    memSize_ = 0;
    memPos_ = 0;
    inData_ = inBuf_.data();
    inPos_ = inEnd_ = 0;
    inEof_ = false;
    bitBuf_ = 0;
    bitCount_ = 0;
    state_ = State::MemberStart;
    lastBlock_ = false;
    storedLeft_ = copyLeft_ = copyDist_ = 0;
    lit_ = dist_ = nullptr;
    windowPos_ = 0;
    memberOut_ = totalOut_ = 0;
    membersDone_ = 0;
    crc_ = 0;
    error_.clear();
}

// Opens a .gz file on disk. Nothing is read beyond the first piece yet.
bool GzipReader::open_file(const std::string& path, std::string& errorOut)
{
    reset_source();
    file_.open(std::filesystem::path(path), std::ios::binary);
    if (!file_.is_open()) {
        state_ = State::Failed;
        error_ = "could not open " + path;
        errorOut = error_;
        return false;
    }
    fromFile_ = true;
    return true;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
void GzipReader::open_memory(const unsigned char* data, std::size_t size)
{
    reset_source();
    mem_ = data;
    memSize_ = size;
}

bool GzipReader::fail(const std::string& why, std::string& errorOut)
{
    if (state_ != State::Failed) {
        state_ = State::Failed;
        error_ = why;
    }
    errorOut = error_;
    return false;
}

// Reads the next piece of the packed file.
bool GzipReader::fill_input()
{
    if (inEof_) return false;
    if (fromFile_) {
        file_.read(reinterpret_cast<char*>(inBuf_.data()), static_cast<std::streamsize>(inBuf_.size()));
        const std::streamsize n = file_.gcount();
        if (n <= 0) {
            inEof_ = true;
            return false;
        }
        inData_ = inBuf_.data();
        inPos_ = 0;
        inEnd_ = static_cast<std::size_t>(n);
        return true;
    }
    if (mem_ == nullptr || memPos_ >= memSize_) {
        inEof_ = true;
        return false;
    }
    // Memory input is used in place; there is nothing to copy.
    inData_ = mem_;
    inPos_ = memPos_;
    inEnd_ = memSize_;
    memPos_ = memSize_;
    return true;
}

void GzipReader::refill()
{
    while (bitCount_ <= 56) {
        if (inPos_ == inEnd_ && !fill_input()) return;
        bitBuf_ |= static_cast<std::uint64_t>(inData_[inPos_++]) << bitCount_;
        bitCount_ += 8;
    }
}

bool GzipReader::need_bits(int n)
{
    if (bitCount_ < n) refill();
    return bitCount_ >= n;
}

std::uint32_t GzipReader::take_bits(int n)
{
    // Callers check need_bits(n) first; n is never above 32.
    const std::uint32_t value = static_cast<std::uint32_t>(bitBuf_ & ((std::uint64_t(1) << n) - 1));
    bitBuf_ >>= n;
    bitCount_ -= n;
    return value;
}

bool GzipReader::read_byte(unsigned& value)
{
    if (!need_bits(8)) return false;
    value = take_bits(8);
    return true;
}

// Reads the next packed letter.
bool GzipReader::decode(const Huffman& h, int& symbol)
{
    refill();
    if (bitCount_ >= 10) {
        const std::uint32_t entry = h.fast[bitBuf_ & 0x3FF];
        const int len = static_cast<int>(entry >> 16);
        if (len != 0) {
            take_bits(len);
            symbol = static_cast<int>(entry & 0xFFFF);
            return true;
        }
    }
    // Slow path: codes over 10 bits, the very end of the file, or a bit
    // pattern that is not a code at all. Walk the code one bit at a time
    // (the method from zlib's puff.c).
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; ++len) {
        if (len > bitCount_) {
            error_ = kCutShort;
            return false;
        }
        code |= static_cast<int>((bitBuf_ >> (len - 1)) & 1);
        const int count = h.count[len];
        if (code - count < first) {
            take_bits(len);
            symbol = h.symbol[index + (code - first)];
            return true;
        }
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    error_ = "the .gz file is damaged (a bit pattern that is not a valid code)";
    return false;
}

bool GzipReader::read_member_header(std::string& errorOut)
{
    // Every byte of the header goes into a CRC so the optional header
    // checksum (FHCRC) can be checked.
    std::uint32_t headerCrc = 0;
    unsigned char byte = 0;
    auto next = [&](unsigned& v) -> bool {
        if (!read_byte(v)) return false;
        byte = static_cast<unsigned char>(v);
        headerCrc = gzip_crc32(headerCrc, &byte, 1);
        return true;
    };

    unsigned id1 = 0, id2 = 0, method = 0, flags = 0, skip = 0;
    if (!next(id1) || !next(id2)) return fail(kCutShort, errorOut);
    if (id1 != 0x1F || id2 != 0x8B) {
        return fail(membersDone_ == 0
                        ? "not a gzip file (it does not start with 1F 8B)"
                        : "there is extra data after the end of the gzip file",
                    errorOut);
    }
    if (!next(method) || !next(flags)) return fail(kCutShort, errorOut);
    if (method != 8) return fail("the .gz file uses a packing method other than DEFLATE", errorOut);
    if (flags & kFlagReserved) return fail("the .gz header has unknown flags set", errorOut);
    for (int i = 0; i < 6; ++i)  // modification time, extra flags, system
        if (!next(skip)) return fail(kCutShort, errorOut);

    if (flags & kFlagExtra) {
        unsigned lo = 0, hi = 0;
        if (!next(lo) || !next(hi)) return fail(kCutShort, errorOut);
        for (unsigned left = lo | (hi << 8); left > 0; --left)
            if (!next(skip)) return fail(kCutShort, errorOut);
    }
    // The stored file name and comment end with a zero byte. They can be any
    // length, so they are skipped a byte at a time rather than stored.
    for (unsigned flag : {kFlagName, kFlagComment}) {
        if (!(flags & flag)) continue;
        unsigned c = 1;
        while (c != 0)
            if (!next(c)) return fail(kCutShort, errorOut);
    }
    if (flags & kFlagHeaderCrc) {
        const std::uint32_t expected = headerCrc & 0xFFFF;
        unsigned lo = 0, hi = 0;
        if (!read_byte(lo) || !read_byte(hi)) return fail(kCutShort, errorOut);
        if ((lo | (hi << 8)) != expected) return fail("the .gz header checksum is wrong", errorOut);
    }
    return true;
}

// Reads the tables a packed block starts with.
bool GzipReader::read_dynamic_tables(std::string& errorOut)
{
    if (!need_bits(14)) return fail(kCutShort, errorOut);
    const int litCount = static_cast<int>(take_bits(5)) + 257;
    const int distCount = static_cast<int>(take_bits(5)) + 1;
    const int lenCount = static_cast<int>(take_bits(4)) + 4;
    if (litCount > 286 || distCount > 30)
        return fail("the .gz file is damaged (too many codes in a block table)", errorOut);

    unsigned char lengths[320] = {};
    for (int i = 0; i < lenCount; ++i) {
        if (!need_bits(3)) return fail(kCutShort, errorOut);
        lengths[kCodeLengthOrder[i]] = static_cast<unsigned char>(take_bits(3));
    }
    int longest = 0;
    if (build_huffman(*lenCodes_, lengths, 19, longest) != 0)
        return fail("the .gz file is damaged (bad code length table)", errorOut);

    const int total = litCount + distCount;
    std::memset(lengths, 0, sizeof(lengths));
    int i = 0;
    while (i < total) {
        int symbol = 0;
        if (!decode(*lenCodes_, symbol)) return fail(error_, errorOut);
        if (symbol < 16) {
            lengths[i++] = static_cast<unsigned char>(symbol);
            continue;
        }
        int repeat = 0;
        unsigned char value = 0;
        if (symbol == 16) {
            if (i == 0) return fail("the .gz file is damaged (repeat with nothing before it)", errorOut);
            if (!need_bits(2)) return fail(kCutShort, errorOut);
            value = lengths[i - 1];
            repeat = 3 + static_cast<int>(take_bits(2));
        } else if (symbol == 17) {
            if (!need_bits(3)) return fail(kCutShort, errorOut);
            repeat = 3 + static_cast<int>(take_bits(3));
        } else {
            if (!need_bits(7)) return fail(kCutShort, errorOut);
            repeat = 11 + static_cast<int>(take_bits(7));
        }
        if (i + repeat > total)
            return fail("the .gz file is damaged (code lengths run past the table)", errorOut);
        while (repeat-- > 0) lengths[i++] = value;
    }
    if (lengths[256] == 0)
        return fail("the .gz file is damaged (a block with no end marker)", errorOut);

    // zlib allows an incomplete code only when it is a single one-bit code,
    // and allows a block with no distance codes at all (it just may not use
    // any). Anything else incomplete, or over-subscribed, is damage.
    int left = build_huffman(*dynLit_, lengths, litCount, longest);
    if (left < 0 || (left > 0 && longest != 1))
        return fail("the .gz file is damaged (bad literal code table)", errorOut);
    left = build_huffman(*dynDist_, lengths + litCount, distCount, longest);
    if (left < 0 || (left > 0 && longest > 1))
        return fail("the .gz file is damaged (bad distance code table)", errorOut);
    lit_ = dynLit_.get();
    dist_ = dynDist_.get();
    return true;
}

// Unpacks up to `capacity` bytes into `out`. `got` is how many were written.
// Returns false if the file is damaged or cut short, with the reason in
// errorOut.
bool GzipReader::read(unsigned char* out, std::size_t capacity, std::size_t& got,
                      std::string& errorOut)
{
    got = 0;
    if (state_ == State::Failed) {
        errorOut = error_.empty() ? std::string("the gzip reader was not opened") : error_;
        return false;
    }

    // The CRC is worked out over each run of output in one go rather than
    // byte by byte, which is quicker. crcFrom marks where the run started.
    std::size_t crcFrom = 0;
    auto flush_crc = [&] {
        crc_ = gzip_crc32(crc_, out + crcFrom, got - crcFrom);
        crcFrom = got;
    };
    auto put = [&](unsigned char b) {
        out[got++] = b;
        window_[windowPos_ & kWindowMask] = b;
        ++windowPos_;
        ++memberOut_;
        ++totalOut_;
    };

    while (got < capacity && state_ != State::Done) {
        switch (state_) {
        case State::MemberStart:
            if (!read_member_header(errorOut)) return false;
            memberOut_ = 0;
            windowPos_ = 0;
            crc_ = 0;
            crcFrom = got;
            lastBlock_ = false;
            state_ = State::BlockHeader;
            break;

        case State::BlockHeader: {
            if (!need_bits(3)) return fail(kCutShort, errorOut);
            lastBlock_ = take_bits(1) != 0;
            const std::uint32_t type = take_bits(2);
            if (type == 0) {
                take_bits(bitCount_ & 7);  // stored blocks start on a byte boundary
                if (!need_bits(32)) return fail(kCutShort, errorOut);
                const std::uint32_t len = take_bits(16);
                const std::uint32_t notLen = take_bits(16);
                if ((len ^ 0xFFFF) != notLen)
                    return fail("the .gz file is damaged (stored block length check failed)", errorOut);
                storedLeft_ = len;
                state_ = State::Stored;
            } else if (type == 1) {
                lit_ = fixedLit_.get();
                dist_ = fixedDist_.get();
                state_ = State::Codes;
            } else if (type == 2) {
                if (!read_dynamic_tables(errorOut)) return false;
                state_ = State::Codes;
            } else {
                return fail("the .gz file is damaged (unknown block type)", errorOut);
            }
            break;
        }

        case State::Stored:
            while (storedLeft_ > 0 && got < capacity) {
                unsigned b = 0;
                if (!read_byte(b)) return fail(kCutShort, errorOut);
                put(static_cast<unsigned char>(b));
                --storedLeft_;
            }
            if (storedLeft_ == 0) state_ = lastBlock_ ? State::Trailer : State::BlockHeader;
            break;

        case State::Codes:
            while (got < capacity) {
                if (copyLeft_ > 0) {
                    // Finish a repeat, possibly one left over from the last read.
                    while (copyLeft_ > 0 && got < capacity) {
                        put(window_[(windowPos_ - copyDist_) & kWindowMask]);
                        --copyLeft_;
                    }
                    continue;
                }
                int symbol = 0;
                if (!decode(*lit_, symbol)) return fail(error_, errorOut);
                if (symbol < 256) {
                    put(static_cast<unsigned char>(symbol));
                    continue;
                }
                if (symbol == 256) {
                    state_ = lastBlock_ ? State::Trailer : State::BlockHeader;
                    break;
                }
                symbol -= 257;
                if (symbol >= 29)
                    return fail("the .gz file is damaged (invalid length code)", errorOut);
                if (!need_bits(kLengthExtra[symbol])) return fail(kCutShort, errorOut);
                const std::uint32_t length = kLengthBase[symbol] + take_bits(kLengthExtra[symbol]);
                int distSymbol = 0;
                if (!decode(*dist_, distSymbol)) return fail(error_, errorOut);
                if (distSymbol >= 30)
                    return fail("the .gz file is damaged (invalid distance code)", errorOut);
                if (!need_bits(kDistExtra[distSymbol])) return fail(kCutShort, errorOut);
                const std::uint32_t distance = kDistBase[distSymbol] + take_bits(kDistExtra[distSymbol]);
                if (distance > memberOut_)
                    return fail("the .gz file is damaged (a repeat reaches back before the start)", errorOut);
                copyLeft_ = length;
                copyDist_ = distance;
            }
            break;

        case State::Trailer: {
            flush_crc();
            take_bits(bitCount_ & 7);  // the trailer starts on a byte boundary
            unsigned b[8];
            for (unsigned& v : b)
                if (!read_byte(v)) return fail(kCutShort, errorOut);
            const std::uint32_t storedCrc = b[0] | (b[1] << 8) | (b[2] << 16) | (std::uint32_t(b[3]) << 24);
            const std::uint32_t storedSize = b[4] | (b[5] << 8) | (b[6] << 16) | (std::uint32_t(b[7]) << 24);
            if (storedCrc != crc_)
                return fail("the .gz file is damaged (the CRC32 check at the end does not match)", errorOut);
            if (storedSize != static_cast<std::uint32_t>(memberOut_))
                return fail("the .gz file is damaged (the length check at the end does not match)", errorOut);
            ++membersDone_;
            state_ = State::AfterMember;
            break;
        }

        case State::AfterMember:
            // gzip treats several gzip files joined together as one; any
            // other bytes after the end are refused.
            refill();
            state_ = bitCount_ == 0 ? State::Done : State::MemberStart;
            break;

        case State::Done:
        case State::Failed:
            break;
        }
    }

    // A file that is exactly used up while state is MemberStart/AfterMember
    // is handled on the next read. Anything still in the middle of a member
    // gets its output counted into the CRC now.
    if (state_ == State::BlockHeader || state_ == State::Stored || state_ == State::Codes) flush_crc();

    return true;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool gunzip_file(const std::string& gzPath, const std::string& outPath, std::string& errorOut)
{
    GzipReader reader;
    if (!reader.open_file(gzPath, errorOut)) return false;
    const std::string tmpPath = outPath + ".tmp";
    {
        std::ofstream out(std::filesystem::path(tmpPath), std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            errorOut = "could not create " + tmpPath;
            return false;
        }
        std::vector<unsigned char> buf(256 * 1024);
        while (!reader.finished()) {
            std::size_t got = 0;
            if (!reader.read(buf.data(), buf.size(), got, errorOut)) {
                out.close();
                std::error_code ec;
                std::filesystem::remove(std::filesystem::path(tmpPath), ec);
                return false;
            }
            out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(got));
        }
        out.flush();
        if (!out.good()) {
            out.close();
            std::error_code ec;
            std::filesystem::remove(std::filesystem::path(tmpPath), ec);
            errorOut = "could not write " + tmpPath + " (is the disk full?)";
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(std::filesystem::path(tmpPath), std::filesystem::path(outPath), ec);
    if (ec) {
        std::filesystem::remove(std::filesystem::path(tmpPath), ec);
        errorOut = "could not rename " + tmpPath + " to " + outPath;
        return false;
    }
    return true;
}

}  // namespace cs
