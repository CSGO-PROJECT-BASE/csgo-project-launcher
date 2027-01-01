// ---------------------------------------------------------------------------
// SHA-256 and HMAC-SHA-256 over CNG.
//
// Two algorithm providers are opened on first use and never closed: one plain
// SHA-256 and one opened with the HMAC flag, because CNG treats those as
// different providers. They are function-local statics, so C++ guarantees the
// initialisation is thread-safe and happens once -- which matters, because
// several threads hash at once.
// ---------------------------------------------------------------------------

#include "csgo_project/sha256.hpp"

#include <bcrypt.h>

#include <cstdio>
#include <cstring>
#include <utility>

namespace cs {
namespace hashing {
namespace {

// bcrypt.h defines this only when <ntstatus.h> has been included, and pulling
// that in drags the whole DDK header set behind it.
constexpr NTSTATUS kStatusSuccess = 0;

bool succeeded(NTSTATUS status)
{
    return status >= 0;
}

struct Provider {
    BCRYPT_ALG_HANDLE handle = nullptr;
    ULONG objectLength = 0;
    ULONG hashLength = 0;
    bool ready = false;
};

// `hmac` picks between the two providers CNG wants for the same algorithm.
Provider open_provider(bool hmac)
{
    Provider provider;
    const ULONG flags = hmac ? BCRYPT_ALG_HANDLE_HMAC_FLAG : 0;
    if (!succeeded(BCryptOpenAlgorithmProvider(&provider.handle, BCRYPT_SHA256_ALGORITHM,
                                               nullptr, flags))) {
        return provider;
    }

    ULONG written = 0;
    if (!succeeded(BCryptGetProperty(provider.handle, BCRYPT_OBJECT_LENGTH,
                                     reinterpret_cast<PUCHAR>(&provider.objectLength),
                                     sizeof(provider.objectLength), &written, 0))) {
        return provider;
    }
    if (!succeeded(BCryptGetProperty(provider.handle, BCRYPT_HASH_LENGTH,
                                     reinterpret_cast<PUCHAR>(&provider.hashLength),
                                     sizeof(provider.hashLength), &written, 0))) {
        return provider;
    }

    // A SHA-256 provider that reports anything other than 32 bytes is a
    // machine this code should not pretend to understand.
    provider.ready = provider.hashLength == 32;
    return provider;
}

const Provider& sha256_provider()
{
    static const Provider provider = open_provider(false);
    return provider;
}

const Provider& hmac_provider()
{
    static const Provider provider = open_provider(true);
    return provider;
}

// One-shot hash or HMAC. `key` empty means a plain hash.
bool compute(const Provider& provider,
             const std::uint8_t* key,
             std::size_t keySize,
             const void* data,
             std::size_t size,
             Digest& out)
{
    if (!provider.ready) {
        return false;
    }

    std::vector<std::uint8_t> object(provider.objectLength);
    BCRYPT_HASH_HANDLE hash = nullptr;
    NTSTATUS status = BCryptCreateHash(provider.handle, &hash, object.data(),
                                       provider.objectLength,
                                       const_cast<PUCHAR>(key),
                                       static_cast<ULONG>(keySize), 0);
    if (!succeeded(status)) {
        return false;
    }

    bool ok = true;
    // BCryptHashData takes a ULONG, so a buffer larger than 4 GiB has to go in
    // more than one call. Nothing here is that large today; the loop means
    // nothing here has to stay that way.
    const std::uint8_t* cursor = static_cast<const std::uint8_t*>(data);
    std::size_t remaining = size;
    while (remaining > 0) {
        const ULONG chunk = remaining > 0x40000000u ? 0x40000000u : static_cast<ULONG>(remaining);
        if (!succeeded(BCryptHashData(hash, const_cast<PUCHAR>(cursor), chunk, 0))) {
            ok = false;
            break;
        }
        cursor += chunk;
        remaining -= chunk;
    }

    if (ok) {
        ok = succeeded(BCryptFinishHash(hash, out.data(),
                                        static_cast<ULONG>(out.size()), 0));
    }
    BCryptDestroyHash(hash);
    if (!ok) {
        out = empty_digest();
    }
    return ok;
}

int hex_value(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

std::string hex_encode(const std::uint8_t* bytes, std::size_t count)
{
    static const char* const kDigits = "0123456789abcdef";
    std::string text;
    text.resize(count * 2);
    for (std::size_t i = 0; i < count; ++i) {
        text[i * 2] = kDigits[bytes[i] >> 4];
        text[i * 2 + 1] = kDigits[bytes[i] & 0x0f];
    }
    return text;
}

bool hex_decode(const std::string& text, std::uint8_t* out, std::size_t count)
{
    if (text.size() != count * 2) {
        return false;
    }
    for (std::size_t i = 0; i < count; ++i) {
        const int high = hex_value(text[i * 2]);
        const int low = hex_value(text[i * 2 + 1]);
        if (high < 0 || low < 0) {
            return false;
        }
        out[i] = static_cast<std::uint8_t>((high << 4) | low);
    }
    return true;
}

}  // namespace

Digest empty_digest()
{
    Digest digest{};
    digest.fill(0);
    return digest;
}

std::string to_hex(const Digest& digest)
{
    return hex_encode(digest.data(), digest.size());
}

bool from_hex(const std::string& text, Digest& out)
{
    return hex_decode(text, out.data(), out.size());
}

std::string to_hex(const std::vector<std::uint8_t>& bytes)
{
    return hex_encode(bytes.data(), bytes.size());
}

bool from_hex(const std::string& text, std::vector<std::uint8_t>& out)
{
    if (text.size() % 2 != 0) {
        return false;
    }
    out.assign(text.size() / 2, 0);
    return hex_decode(text, out.data(), out.size());
}

Digest sha256(const void* data, std::size_t size)
{
    Digest digest = empty_digest();
    compute(sha256_provider(), nullptr, 0, data, size, digest);
    return digest;
}

Digest sha256(const std::vector<std::uint8_t>& data)
{
    return sha256(data.data(), data.size());
}

Digest sha256(const std::string& data)
{
    return sha256(data.data(), data.size());
}

bool hmac_sha256(const std::vector<std::uint8_t>& key, const void* data, std::size_t size,
                 Digest& out)
{
    out = empty_digest();
    // An empty key is refused rather than normalised into one. Every caller
    // here has a 32-byte key from the coordinator or from the channel
    // handshake; an empty one means the key was never set, and MACing with it
    // would produce a value that looks perfectly valid.
    if (key.empty()) {
        return false;
    }
    return compute(hmac_provider(), key.data(), key.size(), data, size, out);
}

bool hmac_sha256(const std::vector<std::uint8_t>& key, const std::string& data, Digest& out)
{
    return hmac_sha256(key, data.data(), data.size(), out);
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool hmac_matches(const std::vector<std::uint8_t>& key, const void* data, std::size_t size,
                  const Digest& expected)
{
    Digest actual{};
    if (!hmac_sha256(key, data, size, actual)) {
        // Could not compute it. That is a REJECTION, not a pass. See the
        // header: the version of this that returned zeroes on failure made
        // every zero MAC valid.
        return false;
    }
    return digests_equal(actual, expected);
}

bool digests_equal(const Digest& a, const Digest& b)
{
    // volatile so the accumulation is not optimised into an early exit.
    volatile std::uint8_t difference = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        difference = static_cast<std::uint8_t>(difference | (a[i] ^ b[i]));
    }
    return difference == 0;
}

// `count` bytes from the system CSPRNG (BCryptGenRandom).
std::vector<std::uint8_t> random_bytes(std::size_t count)
{
    std::vector<std::uint8_t> bytes(count, 0);
    if (count == 0) {
        return bytes;
    }
    const NTSTATUS status = BCryptGenRandom(nullptr, bytes.data(),
                                            static_cast<ULONG>(bytes.size()),
                                            BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (!succeeded(status)) {
        // Deliberately empty rather than a buffer of zeroes: a caller that
        // forgets to check gets something that visibly fails rather than a
        // predictable token.
        return std::vector<std::uint8_t>();
    }
    return bytes;
}

bool sha256_file(const std::filesystem::path& path, Digest& out)
{
    // Full sharing, including DELETE: the files hashed here are DLLs the game
    // has mapped, and a share mode that excluded a writer would fail on
    // exactly the files that matter most.
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
                                    nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }

    Sha256Stream stream;
    bool ok = stream.valid();
    std::vector<std::uint8_t> buffer(64 * 1024);
    while (ok) {
        DWORD read = 0;
        if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) {
            ok = false;
            break;
        }
        if (read == 0) {
            break;
        }
        ok = stream.update(buffer.data(), read);
    }
    CloseHandle(file);

    if (!ok) {
        return false;
    }
    return stream.finish(out);
}

// --- Sha256Stream ----------------------------------------------------------

Sha256Stream::Sha256Stream()
{
    const Provider& provider = sha256_provider();
    if (!provider.ready) {
        return;
    }
    object_.assign(provider.objectLength, 0);
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (!succeeded(BCryptCreateHash(provider.handle, &hash, object_.data(),
                                    provider.objectLength, nullptr, 0, 0))) {
        object_.clear();
        return;
    }
    handle_ = hash;
}

Sha256Stream::~Sha256Stream()
{
    destroy();
}

Sha256Stream::Sha256Stream(Sha256Stream&& other) noexcept
    : handle_(other.handle_), object_(std::move(other.object_))
{
    other.handle_ = nullptr;
}

Sha256Stream& Sha256Stream::operator=(Sha256Stream&& other) noexcept
{
    if (this != &other) {
        destroy();
        handle_ = other.handle_;
        object_ = std::move(other.object_);
        other.handle_ = nullptr;
    }
    return *this;
}

void Sha256Stream::destroy()
{
    if (handle_ != nullptr) {
        BCryptDestroyHash(handle_);
        handle_ = nullptr;
    }
    object_.clear();
}

// Adds bytes to the fingerprint.
bool Sha256Stream::update(const void* data, std::size_t size)
{
    if (handle_ == nullptr) {
        return false;
    }
    if (size == 0) {
        return true;
    }
    const std::uint8_t* cursor = static_cast<const std::uint8_t*>(data);
    std::size_t remaining = size;
    while (remaining > 0) {
        const ULONG chunk = remaining > 0x40000000u ? 0x40000000u : static_cast<ULONG>(remaining);
        if (!succeeded(BCryptHashData(handle_, const_cast<PUCHAR>(cursor), chunk, 0))) {
            return false;
        }
        cursor += chunk;
        remaining -= chunk;
    }
    return true;
}

bool Sha256Stream::update(const std::string& data)
{
    return update(data.data(), data.size());
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool Sha256Stream::update_field(const std::string& data)
{
    return update_u64(static_cast<std::uint64_t>(data.size())) && update(data);
}

bool Sha256Stream::update_u64(std::uint64_t value)
{
    // Little-endian by hand rather than hashing the object's bytes, so a
    // report hashed on one machine and checked on another agrees regardless
    // of what the compiler did with the struct.
    std::uint8_t bytes[8];
    for (int i = 0; i < 8; ++i) {
        bytes[i] = static_cast<std::uint8_t>((value >> (i * 8)) & 0xff);
    }
    return update(bytes, sizeof(bytes));
}

bool Sha256Stream::finish(Digest& out)
{
    if (handle_ == nullptr) {
        return false;
    }
    const bool ok = succeeded(BCryptFinishHash(handle_, out.data(),
                                               static_cast<ULONG>(out.size()), 0));
    destroy();
    if (!ok) {
        out = empty_digest();
    }
    return ok;
}

}  // namespace hashing
}  // namespace cs
