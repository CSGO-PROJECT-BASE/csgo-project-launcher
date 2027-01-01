// ---------------------------------------------------------------------------
// Starting the game at the normal user level. See
// include/csgo_project/game_level.hpp for why, and for what deliberately
// stays the same.
// ---------------------------------------------------------------------------

#include "csgo_project/game_level.hpp"

#include <sddl.h>

#include <cstdint>

namespace cs {
namespace game_level {
namespace {

// The well-known integrity level SIDs, as text. S-1-16-8192 is "medium",
// which is what every program a player starts normally runs at.
constexpr const wchar_t* kNormalLevelSid = L"S-1-16-8192";

// Rights for the signed-in user on the game's process and first thread: ask
// what it is, and wait for it to finish. Nothing that touches memory, threads
// or input. An access list spells them as numbers, so here they are by name:
//   process  0x101000 = PROCESS_QUERY_LIMITED_INFORMATION (0x1000) + SYNCHRONIZE
//   thread   0x100800 = THREAD_QUERY_LIMITED_INFORMATION (0x0800) + SYNCHRONIZE
constexpr const wchar_t* kUserProcessRights = L"0x101000";
constexpr const wchar_t* kUserThreadRights = L"0x100800";

std::string error_text(const char* what, DWORD error)
{
    return std::string(what) + " (Windows error " + std::to_string(error) + ")";
}

// The integrity RID of a token: 0x1000 low, 0x2000 medium, 0x3000 high,
// 0x4000 system. 0 when it cannot be read.
DWORD integrity_rid(HANDLE token)
{
    DWORD needed = 0;
    GetTokenInformation(token, TokenIntegrityLevel, nullptr, 0, &needed);
    if (needed == 0) {
        return 0;
    }
    std::vector<std::uint8_t> buffer(needed);
    if (!GetTokenInformation(token, TokenIntegrityLevel, buffer.data(), needed, &needed)) {
        return 0;
    }
    const auto* label = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(buffer.data());
    if (label->Label.Sid == nullptr || !IsValidSid(label->Label.Sid)) {
        return 0;
    }
    const UCHAR count = *GetSidSubAuthorityCount(label->Label.Sid);
    if (count == 0) {
        return 0;
    }
    return *GetSidSubAuthority(label->Label.Sid, static_cast<DWORD>(count - 1));
}

// The signed-in user's SID as text, for the access lists.
bool user_sid_text(HANDLE token, std::wstring& out)
{
    out.clear();
    DWORD needed = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
    if (needed == 0) {
        return false;
    }
    std::vector<std::uint8_t> buffer(needed);
    if (!GetTokenInformation(token, TokenUser, buffer.data(), needed, &needed)) {
        return false;
    }
    LPWSTR text = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<const TOKEN_USER*>(buffer.data())->User.Sid,
                                &text)
        || text == nullptr) {
        return false;
    }
    out = text;
    LocalFree(text);
    return true;
}

// D:P              protected: nothing inherited
// (A;;GA;;;SY)     SYSTEM, everything
// (A;;GA;;;BA)     Administrators, everything (the launcher, and programs the
//                  player has chosen to run as admin)
// (A;;<rights>;;;<user>)  the player, only the rights above
PSECURITY_DESCRIPTOR build_descriptor(const std::wstring& userSid, const wchar_t* userRights)
{
    std::wstring sddl = L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;";
    sddl += userRights;
    sddl += L";;;" + userSid + L")";

    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                              &descriptor, nullptr)) {
        return nullptr;
    }
    return descriptor;
}

}  // namespace

NormalLevelStart::~NormalLevelStart()
{
    if (token_ != nullptr) {
        CloseHandle(token_);
    }
    if (processDescriptor_ != nullptr) {
        LocalFree(processDescriptor_);
    }
    if (threadDescriptor_ != nullptr) {
        LocalFree(threadDescriptor_);
    }
}

// Finds a way to start the game without administrator rights when the launcher
// has them.
bool NormalLevelStart::prepare(std::string& reason)
{
    reason.clear();
    notes_.clear();

    // The rights the restricted copy needs to have, because CreateRestrictedToken
    // gives the copy the same rights as the handle it was made from.
    // CreateProcessAsUserW needs query, duplicate and assign; the level needs
    // the "adjust" right.
    HANDLE self = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(),
                          TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY
                              | TOKEN_ADJUST_DEFAULT,
                          &self)) {
        reason = error_text("the launcher's own sign-in could not be opened", GetLastError());
        return false;
    }

    const DWORD selfLevel = integrity_rid(self);
    if (selfLevel == 0) {
        CloseHandle(self);
        reason = "the launcher's own level could not be read";
        return false;
    }
    if (selfLevel < SECURITY_MANDATORY_HIGH_RID) {
        // Not running as admin (UAC switched off in a way that refuses it, or
        // an unusual setup). The game is already at the level this is for.
        CloseHandle(self);
        reason = "the launcher is not running as admin, so the game already starts at the "
                 "normal level";
        return false;
    }

    std::wstring userSid;
    if (!user_sid_text(self, userSid)) {
        CloseHandle(self);
        reason = "the signed-in user could not be read";
        return false;
    }

    processDescriptor_ = build_descriptor(userSid, kUserProcessRights);
    threadDescriptor_ = build_descriptor(userSid, kUserThreadRights);
    if (processDescriptor_ == nullptr || threadDescriptor_ == nullptr) {
        CloseHandle(self);
        reason = "the game's access list could not be built";
        return false;
    }

    // A restricted copy with nothing restricted. "Restricted" matters only
    // because Windows lets any process start a child with a restricted copy
    // of its OWN sign-in; any other sign-in needs a right admins do not have.
    if (!CreateRestrictedToken(self, 0, 0, nullptr, 0, nullptr, 0, nullptr, &token_)) {
        const DWORD error = GetLastError();
        CloseHandle(self);
        token_ = nullptr;
        reason = error_text("a copy of the launcher's sign-in could not be made", error);
        return false;
    }
    CloseHandle(self);

    // The level. This is the whole fix.
    PSID normalLevel = nullptr;
    if (!ConvertStringSidToSidW(kNormalLevelSid, &normalLevel) || normalLevel == nullptr) {
        reason = error_text("the normal level could not be named", GetLastError());
        CloseHandle(token_);
        token_ = nullptr;
        return false;
    }
    TOKEN_MANDATORY_LABEL label{};
    label.Label.Attributes = SE_GROUP_INTEGRITY;
    label.Label.Sid = normalLevel;
    const BOOL levelSet = SetTokenInformation(
        token_, TokenIntegrityLevel, &label,
        static_cast<DWORD>(sizeof(label) + GetLengthSid(normalLevel)));
    const DWORD levelError = levelSet ? 0 : GetLastError();
    LocalFree(normalLevel);
    if (!levelSet) {
        reason = error_text("the game's level could not be set to normal", levelError);
        CloseHandle(token_);
        token_ = nullptr;
        return false;
    }
    if (integrity_rid(token_) != SECURITY_MANDATORY_MEDIUM_RID) {
        reason = "Windows did not keep the normal level on the game's sign-in";
        CloseHandle(token_);
        token_ = nullptr;
        return false;
    }

    return true;
}

// CreateProcessAsUserW with what prepare() built. The arguments are the ones the
// old CreateProcessW call took, minus the security attributes, which this
// supplies. Same return value and GetLastError() behaviour.
BOOL NormalLevelStart::create(LPWSTR commandLine, DWORD creationFlags, LPCWSTR workingDirectory,
                              STARTUPINFOW* startupInfo, PROCESS_INFORMATION* info)
{
    if (token_ == nullptr || processDescriptor_ == nullptr || threadDescriptor_ == nullptr) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }

    SECURITY_ATTRIBUTES processAttributes{};
    processAttributes.nLength = sizeof(processAttributes);
    processAttributes.lpSecurityDescriptor = processDescriptor_;
    processAttributes.bInheritHandle = FALSE;

    SECURITY_ATTRIBUTES threadAttributes{};
    threadAttributes.nLength = sizeof(threadAttributes);
    threadAttributes.lpSecurityDescriptor = threadDescriptor_;
    threadAttributes.bInheritHandle = FALSE;

    return CreateProcessAsUserW(token_, nullptr, commandLine, &processAttributes,
                                &threadAttributes, FALSE, creationFlags, nullptr,
                                workingDirectory, startupInfo, info);
}

// The integrity level of a running process, in words for the log: "low",
// "normal", "high" (admin), "system", or "unknown".
std::string level_of(HANDLE process)
{
    HANDLE token = nullptr;
    if (process == nullptr || !OpenProcessToken(process, TOKEN_QUERY, &token)) {
        return "unknown";
    }
    const DWORD rid = integrity_rid(token);
    CloseHandle(token);
    if (rid == 0) {
        return "unknown";
    }
    if (rid >= SECURITY_MANDATORY_SYSTEM_RID) {
        return "system";
    }
    if (rid >= SECURITY_MANDATORY_HIGH_RID) {
        return "high (admin)";
    }
    if (rid >= SECURITY_MANDATORY_MEDIUM_RID) {
        return "normal";
    }
    return "low";
}

}  // namespace game_level
}  // namespace cs
