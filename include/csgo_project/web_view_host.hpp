#pragma once

// ---------------------------------------------------------------------------
// WebViewHost - the second front end.
//
// Stage 3 of the React migration. This is a window and a channel, nothing
// more: it hosts a WebView2 control, maps the launcher's assets/ folder to a
// virtual https host, loads the built React bundle from assets/ui, and answers
// the handful of window/host messages the shell needs to be usable. It does
// NOT render the application, own any application state, or duplicate a single
// line of backend logic - it holds a reference to the same AppHost the GDI
// client uses, and Stage 4 puts the real commands on the bridge.
//
// The GDI client remains the default and is untouched. The web host is opt-in
// (`--ui web`) and degrades honestly:
//
//   * SDK missing at BUILD time (CS_HAVE_WEBVIEW2 undefined) - the whole
//     implementation compiles out to a stub that reports why. Same pattern as
//     the MariaDB stub: a machine without the dependency still builds a
//     working launcher.
//
//   * Runtime missing at RUN time (no Evergreen WebView2 on the machine) -
//     available() is false, run() refuses, and main.cpp falls back to GDI
//     rather than starting a window that can never paint.
//
// Everything the WebView loads is same-origin under the virtual host, so no
// remote code is ever fetched; see the CSP in ui/index.html.
// ---------------------------------------------------------------------------

#include <memory>
#include <string>

namespace cs {

// The Win32 class the launcher window is registered under.
//
// Public because it is the ONLY handle another part of the process has on "the
// launcher window is already open": the single-instance guard in main.cpp
// finds the running copy with FindWindowW against this name. Defined here
// rather than duplicated as a literal in both files, because two spellings of
// the same class name is a guard that silently stops finding anything.
inline constexpr wchar_t kWebHostWindowClassName[] = L"CsgoProjectWebHost";

class AppHost;

class WebViewHost {
public:
    // True when the control can actually be created on this machine: the SDK
    // was compiled in AND the Evergreen runtime is installed. Cheap enough to
    // call before deciding which front end to start.
    static bool available();

    // Human-readable reason available() is false; empty when it is true.
    // Surfaced to the user only when they explicitly asked for --ui web, so a
    // default launch never mentions a front end they did not request.
    static std::string unavailable_reason();

    explicit WebViewHost(AppHost& host);
    ~WebViewHost();

    WebViewHost(const WebViewHost&) = delete;
    WebViewHost& operator=(const WebViewHost&) = delete;

    // Creates the window, starts the control and runs the message loop until
    // the window closes. Returns false if the host could not be started at
    // all, in which case nothing was shown and the caller may fall back.
    /**
     * Runs the front end. False means it could not start.
     *
     * A failure here has ALREADY been reported to the user: this owns the
     * specific reason -- a missing bundle, an old runtime, a dead browser
     * process -- and a caller that adds its own generic message box on top
     * produces two dialogs saying different things about one failure. The
     * caller's job is to stop, not to explain.
     */
    bool run();

private:
    // WebView2.h and WRL stay out of this header: gui_app.cpp includes it and
    // does not need a COM toolchain pulled in behind it.
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace cs
