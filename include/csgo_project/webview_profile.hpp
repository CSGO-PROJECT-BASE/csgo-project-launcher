#pragma once

// Where WebView2 is allowed to keep its user data, and why it is never the
// install folder.
//
// This lived inline in web_view_host.cpp, which made it invisible: the one
// piece of logic that decides whether the launcher opens at all was buried a
// third of the way down a 120 KB file, next to window painting and message
// routing. It is its own concern, so it is its own file -- and it has no
// WebView2 dependency at all, so it still compiles in builds made without the
// WebView2 SDK and can be exercised by a test tool.
//
// The bug it exists to fix
// ------------------------
// A player who installed to C:\Program Files (x86)\CSGO Project got two
// dialogs and no launcher:
//
//     Microsoft Edge can't read and write to its data directory:
//     C:\Program Files (x86)\CSGO Project\webview2_data\EBWebView
//
//     The WebView2 control could not be created.
//
// This is NOT a question of whether the launcher can write there. The manifest
// asks for requireAdministrator, so it always can, and it does -- the state
// file and the session logs sit beside the exe in Program Files without
// complaint. WebView2 is different because WebView2 is not one process. Its
// browser process spawns sandboxed children on a RESTRICTED token, and a
// folder that inherits Program Files' ACL -- Users: read and execute, no
// low-integrity label -- grants those children nothing at all. The runtime
// checks, refuses, and dies before the first frame.
//
// It was invisible to everyone running the portable copy, which is most of the
// people who test it: a folder under Documents inherits the user's own ACL and
// works perfectly. It failed for exactly the players who installed properly.

#include <filesystem>
#include <string>
#include <vector>

namespace cs {

// One location that was considered, and what happened to it. Kept so the
// caller can log the whole ladder: a player who has to send a log should not
// have to guess which folder the runtime was actually handed.
struct WebViewProfileAttempt {
    std::filesystem::path path;
    std::string what;      // human label, e.g. "in %LOCALAPPDATA%"
    std::string refusal;   // empty when this one was accepted
};

struct WebViewProfileLocation {
    // Empty when every candidate was refused.
    std::filesystem::path chosen;
    std::vector<WebViewProfileAttempt> attempts;
};

// True when the path sits under Program Files, Program Files (x86), the 64-bit
// program files on a WOW64 process, or the Windows directory. A path prefix is
// a blunt test and it is the right one here: the question is not "which exact
// folder is this" but "did an installer put us somewhere Windows protects".
bool inside_system_protected_root(const std::filesystem::path& path);

// Creates a directory and PROVES it can be written to, rather than assuming.
// Existing is not the same as writable, and writable is the thing that
// actually matters -- so it writes a probe file and deletes it again.
// On failure, `whyNot` is filled with something a player could paste into a
// support thread.
bool directory_is_usable(const std::filesystem::path& directory, std::string& whyNot);

// %LOCALAPPDATA%, falling back to SHGetFolderPathW when the environment
// variable is missing (a service, a scheduled task, a shell started oddly).
std::filesystem::path local_app_data_directory();

// Picks the profile directory without logging or touching global state, so it
// can be tested. See resolve_webview_user_data_directory for the ladder.
WebViewProfileLocation find_webview_profile_directory();

// find_webview_profile_directory, plus a line in the session log for every
// candidate. Returns the wide string CreateCoreWebView2EnvironmentWithOptions
// wants, or an empty string when nothing was usable.
//
// The ladder, in order:
//   1. %CS_WEBVIEW2_USER_DATA%, when set. An escape hatch for odd machines and
//      for support: one environment variable moves the profile anywhere.
//   2. %LOCALAPPDATA%\CSGO Project\webview2_data -- where Chromium keeps
//      its own user data, and the answer for every install, portable or not.
//      One code path, so it cannot break differently on different machines.
//   3. The temp folder. A last resort: it is thrown away by disk cleanup and
//      costs the player a re-login, which is a great deal better than a
//      launcher that will not open.
//
// Beside the exe is deliberately NOT on this ladder any more. It is the
// location that produced the bug above, and keeping it as a "try it first"
// step means the failing case is the one that almost nobody testing the
// launcher ever runs.
std::wstring resolve_webview_user_data_directory();

// Best-effort removal of profiles left in the install folder by older builds
// (and by manifests that shipped a developer's own EBWebView tree).
//
// Deliberately narrow: it only deletes when the exe is under a system
// protected root, because that is exactly the case where the folder can never
// have worked and can only be confusing. A portable copy's old profile is left
// alone -- deleting it would cost a re-login for no benefit.
//
// Returns the number of directories removed. Never throws; failures are the
// normal case (a locked file, a running sibling process) and are not errors.
std::size_t purge_legacy_webview_profiles();

}  // namespace cs
