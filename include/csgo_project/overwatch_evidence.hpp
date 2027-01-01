#pragma once

// Turns a GOTV recording into the game's own Overwatch evidence file
// (1 Nov 2026).
//
// The game's built-in Overwatch screen only plays csgo\myassignedcase.evidence,
// and only if that file is laid out and locked exactly the way Valve's servers
// used to send it. This writes that file from a plain recording (.dem) or a
// gzipped one (.dem.gz, as the match servers keep them), so the launcher can
// hand a case to a reviewer and the game plays it with no changes to the game.
//
// How the game checks the file was worked out from the 2023 client.dll and
// engine.dll, and the result was proved by running the game's own checking
// and unlocking code on files this writes (tools/overwatch_evidence_tests.cpp
// and the emulation script kept with the reverse engineering notes).
//
// The file, byte by byte:
//   0..7    the letters OVRWTCH1
//   8..15   the reviewer's Steam account id as 8 upper-case hex digits. The
//           game writes these but only compares the first 8 bytes, so they
//           are there to match Valve's files, not because the game needs them.
//   16..    the case header, locked with the case key (below): a 4-byte
//           big-endian length L, then L-4 bytes of a small protobuf message
//           (field 1 = reviewer account id, field 2 = case id), then zero
//           bytes up to a whole number of 8-byte blocks. The game refuses the
//           file unless both numbers match the case it was given and the
//           Steam account that is logged in.
//   data    the recording itself, starting at ((L-4 + 11) rounded down to a
//           multiple of 8) + 16, locked in 8-byte blocks. A last piece shorter
//           than 8 bytes is left as it is, because the game leaves it as it is.
//
// The lock is Valve's ICE cipher at level 2 (the public-domain IceKey from
// the Source SDK), and the key is 16 text characters made from the reviewer's
// account id and the case id; see overwatch_evidence_key.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace cs {

// Matthew Kwan's ICE block cipher (public domain), as Valve ships it.
// Level 0 is "thin ICE" (8 rounds, 8-byte key); level n >= 1 takes 8*n key
// bytes and does 16*n rounds. Blocks are always 8 bytes.
class IceKey {
public:
    explicit IceKey(int level);
    void set(const unsigned char* key);  // key_size() bytes
    void encrypt(const unsigned char in[8], unsigned char out[8]) const;
    void decrypt(const unsigned char in[8], unsigned char out[8]) const;
    int key_size() const { return size_ * 8; }
    static int block_size() { return 8; }

private:
    int size_;
    int rounds_;
    std::vector<std::uint32_t> schedule_;  // 3 words per round
};

// The 16-character case key the game builds for this reviewer and case (the
// game's function at client.dll+0x649EF0). It is the text that is fed to
// IceKey::set, and the game also wants the same text on its
// playoverwatchevidence command.
std::string overwatch_evidence_key(std::uint32_t reviewerAccountId, std::uint64_t caseId);

// The first 16 bytes of the file: "OVRWTCH1" and the account id in hex.
std::string overwatch_evidence_magic(std::uint32_t reviewerAccountId);

// The case header before it is locked: length, protobuf and zero padding.
std::vector<unsigned char> overwatch_evidence_plain_header(std::uint32_t reviewerAccountId,
                                                          std::uint64_t caseId);

// Where the locked recording starts in the file for this case.
std::uint32_t overwatch_evidence_data_offset(std::uint32_t reviewerAccountId, std::uint64_t caseId);

// Builds the evidence file. demoPath may be a plain .dem or a gzipped one
// (spotted from its first two bytes, 1F 8B). The recording is read and
// written a piece at a time, so a 400 MB recording does not need 400 MB of
// memory. The file is written to outPath + ".tmp" and only renamed over
// outPath once it is complete, so the game never sees half a file.
// Returns false with a plain reason in errorOut if anything is wrong.
bool build_overwatch_evidence(const std::string& demoPath, const std::string& outPath,
                              std::uint32_t reviewerAccountId, std::uint64_t caseId,
                              std::string& errorOut);

// What the game reads from the first 128 bytes of an evidence file.
struct OverwatchEvidenceHeader {
    std::uint32_t accountId = 0;   // from the locked protobuf
    std::uint64_t caseId = 0;      // from the locked protobuf
    std::uint32_t dataOffset = 0;  // where the locked recording starts
};

// Does the same checks the game does on the first 128 bytes of the file
// (client.dll+0x64AA40): the OVRWTCH1 letters, the header length limit, and
// that the case id and account id inside match the ones given.
bool check_overwatch_evidence_header(const unsigned char* data, std::size_t size,
                                     std::uint32_t reviewerAccountId, std::uint64_t caseId,
                                     OverwatchEvidenceHeader& headerOut, std::string& errorOut);

// Unlocks an evidence file back into a plain .dem (used by the tests, and to
// check by hand that a file is right). Reads and writes a piece at a time.
bool unlock_overwatch_evidence(const std::string& evidencePath, const std::string& outDemoPath,
                               std::uint32_t reviewerAccountId, std::uint64_t caseId,
                               std::string& errorOut);

}  // namespace cs
