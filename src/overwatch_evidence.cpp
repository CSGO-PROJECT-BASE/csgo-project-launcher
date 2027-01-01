// Builds the game's Overwatch evidence file. See overwatch_evidence.hpp for
// the file layout and why each part is the way it is.

#include "csgo_project/overwatch_evidence.hpp"

#include "csgo_project/gzip_stream.hpp"

#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace cs {

namespace {

// ---------------------------------------------------------------------------
// ICE tables, from Matthew Kwan's public-domain reference code (the same
// tables are in Valve's ice.cpp). The S-boxes are built from these at first
// use, exactly as the reference does.
// ---------------------------------------------------------------------------

const int kIceSmod[4][4] = {{333, 313, 505, 369},
                            {379, 375, 319, 391},
                            {361, 445, 451, 397},
                            {397, 425, 395, 505}};

const int kIceSxor[4][4] = {{0x83, 0x85, 0x9b, 0xcd},
                            {0xcc, 0xa7, 0xad, 0x41},
                            {0x4b, 0x2e, 0xd4, 0x33},
                            {0xea, 0xcb, 0x2e, 0x04}};

const std::uint32_t kIcePbox[32] = {
    0x00000001, 0x00000080, 0x00000400, 0x00002000, 0x00080000, 0x00200000, 0x01000000, 0x40000000,
    0x00000008, 0x00000020, 0x00000100, 0x00004000, 0x00010000, 0x00800000, 0x04000000, 0x20000000,
    0x00000004, 0x00000010, 0x00000200, 0x00008000, 0x00020000, 0x00400000, 0x08000000, 0x10000000,
    0x00000002, 0x00000040, 0x00000800, 0x00001000, 0x00040000, 0x00100000, 0x02000000, 0x80000000};

const int kIceKeyrot[16] = {0, 1, 2, 3, 2, 1, 3, 0, 1, 3, 2, 0, 3, 1, 0, 2};

// Multiplication in the Galois field GF(2^8) with modulus m.
unsigned gf_mult(unsigned a, unsigned b, unsigned m)
{
    unsigned result = 0;
    while (b) {
        if (b & 1) result ^= a;
        a <<= 1;
        b >>= 1;
        if (a >= 256) a ^= m;
    }
    return result;
}

// x^7 in GF(2^8) with modulus m.
std::uint32_t gf_exp7(unsigned b, unsigned m)
{
    if (b == 0) return 0;
    unsigned x = gf_mult(b, b, m);
    x = gf_mult(b, x, m);
    x = gf_mult(x, x, m);
    return gf_mult(b, x, m);
}

std::uint32_t ice_perm32(std::uint32_t x)
{
    std::uint32_t result = 0;
    const std::uint32_t* pbox = kIcePbox;
    while (x) {
        if (x & 1) result |= *pbox;
        ++pbox;
        x >>= 1;
    }
    return result;
}

using IceSboxes = std::array<std::array<std::uint32_t, 1024>, 4>;

const IceSboxes& ice_sboxes()
{
    // Built once; C++ makes this thread safe.
    static const IceSboxes boxes = [] {
        IceSboxes s{};
        for (int i = 0; i < 1024; ++i) {
            const int col = (i >> 1) & 0xff;
            const int row = (i & 0x1) | ((i & 0x200) >> 8);
            s[0][i] = ice_perm32(gf_exp7(col ^ kIceSxor[0][row], kIceSmod[0][row]) << 24);
            s[1][i] = ice_perm32(gf_exp7(col ^ kIceSxor[1][row], kIceSmod[1][row]) << 16);
            s[2][i] = ice_perm32(gf_exp7(col ^ kIceSxor[2][row], kIceSmod[2][row]) << 8);
            s[3][i] = ice_perm32(gf_exp7(col ^ kIceSxor[3][row], kIceSmod[3][row]));
        }
        return s;
    }();
    return boxes;
}

// The ICE round function.
inline std::uint32_t ice_f(const IceSboxes& s, std::uint32_t p, const std::uint32_t* sk)
{
    const std::uint32_t tl = ((p >> 16) & 0x3ff) | (((p >> 14) | (p << 18)) & 0xffc00);
    const std::uint32_t tr = (p & 0x3ff) | ((p << 2) & 0xffc00);
    std::uint32_t al = sk[2] & (tl ^ tr);
    std::uint32_t ar = al ^ tr;
    al ^= tl;
    al ^= sk[0];
    ar ^= sk[1];
    return s[0][al >> 10] | s[1][al & 0x3ff] | s[2][ar >> 10] | s[3][ar & 0x3ff];
}

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

const char kMagicLetters[] = "OVRWTCH1";
constexpr std::size_t kMagicSize = 16;      // "OVRWTCH1" + 8 hex digits
constexpr std::size_t kGameReadsFirst = 0x80;  // the game reads exactly 128 bytes to check
constexpr std::size_t kMaxHeaderBody = 0x70;   // the game refuses L-4 above this
constexpr std::size_t kDemoHeaderSize = 0x430; // a .dem's own header, which the engine reads first
constexpr std::size_t kPiece = 256 * 1024;     // how much of the recording is handled at a time

void put_varint(std::vector<unsigned char>& out, std::uint64_t value)
{
    while (value >= 0x80) {
        out.push_back(static_cast<unsigned char>(value | 0x80));
        value >>= 7;
    }
    out.push_back(static_cast<unsigned char>(value));
}

bool get_varint(const unsigned char*& p, const unsigned char* end, std::uint64_t& value)
{
    value = 0;
    for (int shift = 0; shift < 70; shift += 7) {
        if (p >= end) return false;
        const unsigned char b = *p++;
        if (shift < 64) value |= static_cast<std::uint64_t>(b & 0x7f) << shift;
        if (!(b & 0x80)) return true;
    }
    return false;
}

// Reads the protobuf CClientHeaderOverwatchEvidence the way the game's
// protobuf library would for these two fields: unknown fields are skipped,
// and a missing field counts as 0.
bool parse_header_protobuf(const unsigned char* p, std::size_t size, std::uint32_t& accountId,
                           std::uint64_t& caseId)
{
    accountId = 0;
    caseId = 0;
    const unsigned char* end = p + size;
    while (p < end) {
        std::uint64_t tag = 0;
        if (!get_varint(p, end, tag) || (tag >> 3) == 0) return false;
        const unsigned wire = static_cast<unsigned>(tag & 7);
        std::uint64_t value = 0;
        if (wire == 0) {
            if (!get_varint(p, end, value)) return false;
            if ((tag >> 3) == 1) accountId = static_cast<std::uint32_t>(value);
            if ((tag >> 3) == 2) caseId = value;
        } else if (wire == 1 || wire == 5) {
            const std::size_t skip = wire == 1 ? 8 : 4;
            if (static_cast<std::size_t>(end - p) < skip) return false;
            p += skip;
        } else if (wire == 2) {
            if (!get_varint(p, end, value) || value > static_cast<std::uint64_t>(end - p)) return false;
            p += value;
        } else {
            return false;  // groups never appear in this message
        }
    }
    return true;
}

// Reads until `want` bytes are in or the input runs out, so each piece is
// full except the last.
class DemoSource {
public:
    bool open(const std::string& path, std::string& errorOut)
    {
        unsigned char first[2] = {0, 0};
        {
            std::ifstream probe(std::filesystem::path(path), std::ios::binary);
            if (!probe.is_open()) {
                errorOut = "could not open the recording " + path;
                return false;
            }
            probe.read(reinterpret_cast<char*>(first), 2);
            gzipped_ = looks_like_gzip(first, static_cast<std::size_t>(probe.gcount()));
        }
        if (gzipped_) return gzip_.open_file(path, errorOut);
        plain_.open(std::filesystem::path(path), std::ios::binary);
        if (!plain_.is_open()) {
            errorOut = "could not open the recording " + path;
            return false;
        }
        return true;
    }

    bool read_full(unsigned char* out, std::size_t want, std::size_t& got, std::string& errorOut)
    {
        got = 0;
        while (got < want) {
            std::size_t n = 0;
            if (gzipped_) {
                if (gzip_.finished()) break;
                if (!gzip_.read(out + got, want - got, n, errorOut)) return false;
            } else {
                plain_.read(reinterpret_cast<char*>(out + got), static_cast<std::streamsize>(want - got));
                n = static_cast<std::size_t>(plain_.gcount());
                if (n == 0) {
                    if (plain_.bad()) {
                        errorOut = "reading the recording failed";
                        return false;
                    }
                    break;
                }
            }
            got += n;
        }
        return true;
    }

    bool gzipped() const { return gzipped_; }

private:
    bool gzipped_ = false;
    std::ifstream plain_;
    GzipReader gzip_;
};

void remove_quietly(const std::string& path)
{
    std::error_code ec;
    std::filesystem::remove(std::filesystem::path(path), ec);
}

// Renames the finished .tmp over the real name. std::filesystem::rename
// replaces an existing file on Windows (MSVC uses MoveFileEx with replace)
// and on Linux, so an old evidence file is swapped out in one step.
bool finish_tmp(const std::string& tmpPath, const std::string& outPath, std::string& errorOut)
{
    std::error_code ec;
    std::filesystem::rename(std::filesystem::path(tmpPath), std::filesystem::path(outPath), ec);
    if (ec) {
        remove_quietly(tmpPath);
        errorOut = "could not move " + tmpPath + " to " + outPath + " (" + ec.message() + ")";
        return false;
    }
    return true;
}

IceKey make_case_cipher(std::uint32_t reviewerAccountId, std::uint64_t caseId)
{
    // Level 2 takes 16 key bytes: the 16 characters of the key text.
    IceKey ice(2);
    const std::string key = overwatch_evidence_key(reviewerAccountId, caseId);
    ice.set(reinterpret_cast<const unsigned char*>(key.data()));
    return ice;
}

}  // namespace

// ---------------------------------------------------------------------------
// IceKey
// ---------------------------------------------------------------------------

IceKey::IceKey(int level)
{
    if (level < 1) {
        size_ = 1;
        rounds_ = 8;
    } else {
        size_ = level;
        rounds_ = level * 16;
    }
    schedule_.assign(static_cast<std::size_t>(rounds_) * 3, 0);
}

void IceKey::set(const unsigned char* key)
{
    // Builds 8 rounds of subkeys from four 16-bit key words, rotating
    // through the words in the order keyrot gives.
    auto build = [this](std::uint16_t* kb, int n, const int* keyrot) {
        for (int i = 0; i < 8; ++i) {
            const int kr = keyrot[i];
            std::uint32_t* isk = &schedule_[static_cast<std::size_t>(n + i) * 3];
            isk[0] = isk[1] = isk[2] = 0;
            for (int j = 0; j < 15; ++j) {
                std::uint32_t& currSk = isk[j % 3];
                for (int k = 0; k < 4; ++k) {
                    std::uint16_t& currKb = kb[(kr + k) & 3];
                    const int bit = currKb & 1;
                    currSk = (currSk << 1) | static_cast<std::uint32_t>(bit);
                    currKb = static_cast<std::uint16_t>((currKb >> 1) | ((bit ^ 1) << 15));
                }
            }
        }
    };

    if (rounds_ == 8) {
        std::uint16_t kb[4];
        for (int i = 0; i < 4; ++i)
            kb[3 - i] = static_cast<std::uint16_t>((key[i * 2] << 8) | key[i * 2 + 1]);
        build(kb, 0, kIceKeyrot);
        return;
    }
    for (int i = 0; i < size_; ++i) {
        std::uint16_t kb[4];
        for (int j = 0; j < 4; ++j)
            kb[3 - j] = static_cast<std::uint16_t>((key[i * 8 + j * 2] << 8) | key[i * 8 + j * 2 + 1]);
        build(kb, i * 8, kIceKeyrot);
        build(kb, rounds_ - 8 - i * 8, &kIceKeyrot[8]);
    }
}

void IceKey::encrypt(const unsigned char in[8], unsigned char out[8]) const
{
    const IceSboxes& s = ice_sboxes();
    std::uint32_t l = (std::uint32_t(in[0]) << 24) | (std::uint32_t(in[1]) << 16) |
                      (std::uint32_t(in[2]) << 8) | in[3];
    std::uint32_t r = (std::uint32_t(in[4]) << 24) | (std::uint32_t(in[5]) << 16) |
                      (std::uint32_t(in[6]) << 8) | in[7];
    for (int i = 0; i < rounds_; i += 2) {
        l ^= ice_f(s, r, &schedule_[static_cast<std::size_t>(i) * 3]);
        r ^= ice_f(s, l, &schedule_[static_cast<std::size_t>(i + 1) * 3]);
    }
    for (int i = 0; i < 4; ++i) {
        out[3 - i] = static_cast<unsigned char>(r & 0xff);
        out[7 - i] = static_cast<unsigned char>(l & 0xff);
        r >>= 8;
        l >>= 8;
    }
}

void IceKey::decrypt(const unsigned char in[8], unsigned char out[8]) const
{
    const IceSboxes& s = ice_sboxes();
    std::uint32_t l = (std::uint32_t(in[0]) << 24) | (std::uint32_t(in[1]) << 16) |
                      (std::uint32_t(in[2]) << 8) | in[3];
    std::uint32_t r = (std::uint32_t(in[4]) << 24) | (std::uint32_t(in[5]) << 16) |
                      (std::uint32_t(in[6]) << 8) | in[7];
    for (int i = rounds_ - 1; i > 0; i -= 2) {
        l ^= ice_f(s, r, &schedule_[static_cast<std::size_t>(i) * 3]);
        r ^= ice_f(s, l, &schedule_[static_cast<std::size_t>(i - 1) * 3]);
    }
    for (int i = 0; i < 4; ++i) {
        out[3 - i] = static_cast<unsigned char>(r & 0xff);
        out[7 - i] = static_cast<unsigned char>(l & 0xff);
        r >>= 8;
        l >>= 8;
    }
}

// ---------------------------------------------------------------------------
// The evidence file
// ---------------------------------------------------------------------------

std::string overwatch_evidence_key(std::uint32_t reviewerAccountId, std::uint64_t caseId)
{
    // Straight from client.dll+0x649EF0. The two constants are the text
    // "16:2" and "9:51" read as little-endian numbers; they are just Valve's
    // salt. The account id is the low 32 bits of the reviewer's SteamID64.
    const std::uint64_t shifted = caseId >> 10;
    const std::uint32_t low = static_cast<std::uint32_t>(caseId & 0xFF) ^
                              static_cast<std::uint32_t>(shifted) ^ reviewerAccountId ^ 0x323a3631u;
    const std::uint32_t high = (reviewerAccountId * 2u) ^ static_cast<std::uint32_t>(shifted >> 32) ^
                               0x31353a39u;
    char text[17];
    std::snprintf(text, sizeof(text), "%08X%08X", static_cast<unsigned>(high), static_cast<unsigned>(low));
    return std::string(text, 16);
}

std::string overwatch_evidence_magic(std::uint32_t reviewerAccountId)
{
    // The game's format is "OVRWTCH1%08X": upper-case hex, padded to 8.
    char text[17];
    std::snprintf(text, sizeof(text), "%s%08X", kMagicLetters, static_cast<unsigned>(reviewerAccountId));
    return std::string(text, kMagicSize);
}

std::vector<unsigned char> overwatch_evidence_plain_header(std::uint32_t reviewerAccountId,
                                                          std::uint64_t caseId)
{
    // protobuf CClientHeaderOverwatchEvidence { uint32 accountid = 1;
    // uint64 caseid = 2; } - field numbers checked against the message
    // description stored inside client.dll.
    std::vector<unsigned char> body;
    body.push_back(0x08);  // field 1, varint
    put_varint(body, reviewerAccountId);
    body.push_back(0x10);  // field 2, varint
    put_varint(body, caseId);

    const std::uint32_t length = static_cast<std::uint32_t>(body.size() + 4);
    std::vector<unsigned char> header;
    header.push_back(static_cast<unsigned char>(length >> 24));
    header.push_back(static_cast<unsigned char>(length >> 16));
    header.push_back(static_cast<unsigned char>(length >> 8));
    header.push_back(static_cast<unsigned char>(length));
    header.insert(header.end(), body.begin(), body.end());
    while (header.size() % 8 != 0) header.push_back(0);
    return header;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::uint32_t overwatch_evidence_data_offset(std::uint32_t reviewerAccountId, std::uint64_t caseId)
{
    return static_cast<std::uint32_t>(kMagicSize +
                                      overwatch_evidence_plain_header(reviewerAccountId, caseId).size());
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool build_overwatch_evidence(const std::string& demoPath, const std::string& outPath,
                              std::uint32_t reviewerAccountId, std::uint64_t caseId,
                              std::string& errorOut)
{
    errorOut.clear();
    if (caseId == 0) {
        // The game treats case id 0 as "no case" and refuses straight away.
        errorOut = "the case id is 0, and the game refuses a case with id 0";
        return false;
    }
    if (reviewerAccountId == 0) {
        errorOut = "the reviewer's Steam account id is 0 (not signed in to Steam?)";
        return false;
    }

    DemoSource source;
    if (!source.open(demoPath, errorOut)) return false;

    const std::string tmpPath = outPath + ".tmp";
    std::ofstream out(std::filesystem::path(tmpPath), std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        errorOut = "could not create " + tmpPath;
        return false;
    }
    auto give_up = [&](const std::string& why) {
        out.close();
        remove_quietly(tmpPath);
        errorOut = why;
        return false;
    };

    const IceKey ice = make_case_cipher(reviewerAccountId, caseId);

    const std::string magic = overwatch_evidence_magic(reviewerAccountId);
    out.write(magic.data(), static_cast<std::streamsize>(magic.size()));

    std::vector<unsigned char> header = overwatch_evidence_plain_header(reviewerAccountId, caseId);
    for (std::size_t i = 0; i < header.size(); i += 8) ice.encrypt(&header[i], &header[i]);
    out.write(reinterpret_cast<const char*>(header.data()), static_cast<std::streamsize>(header.size()));

    // The recording, a piece at a time. Each piece is a whole number of
    // blocks except possibly the very last, because read_full only comes
    // back short at the end of the input. The data offset is a multiple of 8,
    // so these blocks line up with the 8-byte grid the game decrypts on.
    std::vector<unsigned char> buf(kPiece);
    std::uint64_t total = 0;
    bool first = true;
    for (;;) {
        std::size_t got = 0;
        std::string readError;
        if (!source.read_full(buf.data(), buf.size(), got, readError))
            return give_up("could not read the recording: " + readError);
        if (first) {
            first = false;
            if (got < 8 || std::memcmp(buf.data(), "HL2DEMO\0", 8) != 0) {
                return give_up(source.gzipped()
                                   ? "the unpacked file is not a CS:GO recording (no HL2DEMO at the start)"
                                   : "the file is not a CS:GO recording (no HL2DEMO at the start)");
            }
        }
        total += got;
        const std::size_t whole = got - got % 8;
        for (std::size_t i = 0; i < whole; i += 8) ice.encrypt(&buf[i], &buf[i]);
        // A last piece under 8 bytes is written as it is; the game's
        // decrypt (client.dll+0x64AD60) leaves such a tail untouched.
        out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(got));
        if (!out.good()) return give_up("could not write " + tmpPath + " (is the disk full?)");
        if (got < buf.size()) break;
    }
    if (total < kDemoHeaderSize)
        return give_up("the recording is too short to be a real one (under 1072 bytes)");

    out.flush();
    if (!out.good()) return give_up("could not write " + tmpPath + " (is the disk full?)");
    out.close();
    return finish_tmp(tmpPath, outPath, errorOut);
}

// Does the same checks the game does on the first 128 bytes of the file
// (client.dll+0x64AA40): the OVRWTCH1 letters, the header length limit, and that
// the case id and account id inside match the ones given.
bool check_overwatch_evidence_header(const unsigned char* data, std::size_t size,
                                     std::uint32_t reviewerAccountId, std::uint64_t caseId,
                                     OverwatchEvidenceHeader& headerOut, std::string& errorOut)
{
    headerOut = OverwatchEvidenceHeader();
    if (size < kGameReadsFirst) {
        errorOut = "the evidence file is shorter than the 128 bytes the game reads first";
        return false;
    }
    // Like the game, only the 8 letters are compared, not the hex after them.
    if (std::memcmp(data, kMagicLetters, 8) != 0) {
        errorOut = "the evidence file does not start with OVRWTCH1";
        return false;
    }
    // The game unlocks bytes 16 to 111 (12 blocks) into a zeroed 128-byte
    // buffer, then reads the header from that.
    const IceKey ice = make_case_cipher(reviewerAccountId, caseId);
    unsigned char plain[kGameReadsFirst] = {};
    for (std::size_t i = 0x10; i < 0x70; i += 8) ice.decrypt(data + i, plain + (i - 0x10));

    const std::uint32_t length = (std::uint32_t(plain[0]) << 24) | (std::uint32_t(plain[1]) << 16) |
                                 (std::uint32_t(plain[2]) << 8) | plain[3];
    const std::uint32_t body = length - 4;  // unsigned on purpose, as in the game
    if (body > kMaxHeaderBody) {
        errorOut = "the evidence header length is wrong (wrong key, account or case?)";
        return false;
    }
    std::uint32_t account = 0;
    std::uint64_t foundCase = 0;
    if (!parse_header_protobuf(plain + 4, body, account, foundCase)) {
        errorOut = "the evidence header is not readable (wrong key, account or case?)";
        return false;
    }
    if (foundCase != caseId) {
        errorOut = "the evidence file is for a different case";
        return false;
    }
    if (account != reviewerAccountId) {
        errorOut = "the evidence file is for a different Steam account";
        return false;
    }
    headerOut.accountId = account;
    headerOut.caseId = foundCase;
    headerOut.dataOffset = ((body + 0xB) & ~std::uint32_t(7)) + 0x10;
    return true;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool unlock_overwatch_evidence(const std::string& evidencePath, const std::string& outDemoPath,
                               std::uint32_t reviewerAccountId, std::uint64_t caseId,
                               std::string& errorOut)
{
    std::ifstream in(std::filesystem::path(evidencePath), std::ios::binary);
    if (!in.is_open()) {
        errorOut = "could not open " + evidencePath;
        return false;
    }
    unsigned char first[kGameReadsFirst];
    in.read(reinterpret_cast<char*>(first), sizeof(first));
    OverwatchEvidenceHeader header;
    if (!check_overwatch_evidence_header(first, static_cast<std::size_t>(in.gcount()), reviewerAccountId,
                                         caseId, header, errorOut))
        return false;

    in.clear();
    in.seekg(static_cast<std::streamoff>(header.dataOffset), std::ios::beg);
    if (!in.good()) {
        errorOut = "could not seek in " + evidencePath;
        return false;
    }

    const std::string tmpPath = outDemoPath + ".tmp";
    std::ofstream out(std::filesystem::path(tmpPath), std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        errorOut = "could not create " + tmpPath;
        return false;
    }
    const IceKey ice = make_case_cipher(reviewerAccountId, caseId);
    std::vector<unsigned char> buf(kPiece);
    for (;;) {
        std::size_t got = 0;
        while (got < buf.size()) {
            in.read(reinterpret_cast<char*>(buf.data() + got), static_cast<std::streamsize>(buf.size() - got));
            const std::size_t n = static_cast<std::size_t>(in.gcount());
            if (n == 0) break;
            got += n;
        }
        const std::size_t whole = got - got % 8;
        for (std::size_t i = 0; i < whole; i += 8) ice.decrypt(&buf[i], &buf[i]);
        out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(got));
        if (!out.good()) {
            out.close();
            remove_quietly(tmpPath);
            errorOut = "could not write " + tmpPath + " (is the disk full?)";
            return false;
        }
        if (got < buf.size()) break;
    }
    out.flush();
    const bool ok = out.good();
    out.close();
    if (!ok) {
        remove_quietly(tmpPath);
        errorOut = "could not write " + tmpPath;
        return false;
    }
    return finish_tmp(tmpPath, outDemoPath, errorOut);
}

}  // namespace cs
