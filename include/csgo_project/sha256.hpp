#pragma once

// SHA-256 and HMAC-SHA-256 through Windows CNG (bcrypt.dll). One implementation
// for everything that hashes a file, signs a link or compares a secret.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace cs {
namespace hashing {

// A SHA-256 digest. Fixed size, so it can live in a struct, be compared with
// == and be written to a binary file without a length prefix.
using Digest = std::array<std::uint8_t, 32>;

// All zeroes. What a digest field holds when nothing has been hashed into it,
// and never a value a real hash produces in practice.
Digest empty_digest();

// Lowercase hex, 64 characters. For logs, reports and the allow-list, which
// are read by people.
std::string to_hex(const Digest& digest);

// Parses 64 hex characters, either case. Returns false on any other length or
// a non-hex character -- this parses attacker-controlled text and must not be
// generous about it.
bool from_hex(const std::string& text, Digest& out);

// One-shot hash of a byte range. `data` may be null only when `size` is zero.
Digest sha256(const void* data, std::size_t size);
Digest sha256(const std::vector<std::uint8_t>& data);
Digest sha256(const std::string& data);

/**
 * Hashes a file's entire contents, streaming in 64 KiB blocks.
 *
 * Streaming rather than reading the file in, because the files can be large.
 * Opened with full sharing, so a file another program has open still hashes.
 *
 * Returns false if the file could not be opened or read, leaving `out`
 * untouched. A caller that treats failure as a mismatch is doing the right
 * thing; a caller that treats it as a pass is not.
 */
bool sha256_file(const std::filesystem::path& path, Digest& out);

/**
 * Incremental SHA-256, for callers that hash things which are not one buffer
 * and not one file -- a module's executable sections skipped over its
 * relocated parts, or a record assembled field by field.
 *
 * Move-only. A copied hash state would be two callers finishing the same
 * digest, which is never what anybody means.
 */
class Sha256Stream {
public:
    Sha256Stream();
    ~Sha256Stream();

    Sha256Stream(const Sha256Stream&) = delete;
    Sha256Stream& operator=(const Sha256Stream&) = delete;
    Sha256Stream(Sha256Stream&& other) noexcept;
    Sha256Stream& operator=(Sha256Stream&& other) noexcept;

    // False if CNG refused to start the hash. Every update() and finish() on a
    // stream in that state is a no-op returning failure, so a caller may check
    // once at the end rather than after every field.
    bool valid() const { return handle_ != nullptr; }

    bool update(const void* data, std::size_t size);
    bool update(const std::string& data);
    // Length-prefixed. Use this, not update(), when hashing a sequence of
    // variable-length fields: without a length the concatenation of ("ab","c")
    // and ("a","bc") is the same digest, and that is a real forgery.
    bool update_field(const std::string& data);
    bool update_u64(std::uint64_t value);

    // Finishes and returns the digest. The stream is spent afterwards.
    bool finish(Digest& out);

private:
    void destroy();

    void* handle_ = nullptr;
    std::vector<std::uint8_t> object_;
};

/**
 * HMAC-SHA-256 over `data` with `key`. False when it could not be computed.
 *
 * RETURNS A STATUS, AND EVERY CALLER MUST CHECK IT. An earlier version of this
 * returned the digest directly and filled it with zeroes when CNG failed. That
 * is a fail-OPEN: a verifier computes an all-zero expected value, and an
 * attacker who sends 32 zero bytes as the MAC is accepted. It is not a
 * theoretical failure either -- the provider can fail to open on a
 * FIPS-misconfigured machine.
 *
 * So there is no overload that returns a bare Digest. Making the failure
 * impossible to ignore is the only reliable fix; a comment asking people to
 * check is not.
 *
 * Any key length is accepted; CNG does the usual block-size normalisation.
 */
bool hmac_sha256(const std::vector<std::uint8_t>& key, const void* data, std::size_t size,
                 Digest& out);
bool hmac_sha256(const std::vector<std::uint8_t>& key, const std::string& data, Digest& out);

/**
 * Computes the HMAC and compares it against `expected`, in constant time.
 *
 * The function every verifier should call. It returns false both when the MAC
 * does not match AND when it could not be computed, which are different
 * reasons to reject and the same decision -- and bundling them here means a
 * caller cannot accidentally treat "could not compute" as a pass.
 */
bool hmac_matches(const std::vector<std::uint8_t>& key, const void* data, std::size_t size,
                  const Digest& expected);

/**
 * Compares two digests in time that does not depend on where they first
 * differ.
 *
 */
bool digests_equal(const Digest& a, const Digest& b);

/**
 * `count` bytes from the system CSPRNG (BCryptGenRandom).
 *
 * Returns an empty vector on failure, which every caller must treat as fatal:
 * a launch token or a nonce that silently came back as zeroes is worse than
 * no launch at all.
 */
std::vector<std::uint8_t> random_bytes(std::size_t count);

// Lowercase hex of an arbitrary byte range, for tokens and nonces in logs.
std::string to_hex(const std::vector<std::uint8_t>& bytes);
bool from_hex(const std::string& text, std::vector<std::uint8_t>& out);

}  // namespace hashing
}  // namespace cs
