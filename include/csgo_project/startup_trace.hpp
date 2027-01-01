#pragma once

// ---------------------------------------------------------------------------
// Where startup time goes.
//
// Stage 9 of the migration is "measure", and startup is the number the whole
// exercise was justified by: the GDI client's problem was never one slow paint,
// it was that everything happened on one thread. Claiming that is fixed
// requires being able to say how long each part now takes.
//
// Marks are stamped by whoever knows about them and nobody else:
//
//   process   the first line of main(), before anything is constructed
//   window    the host window exists and has been shown
//   webview   the WebView2 environment and controller are ready
//   backend   the local phase of the inventory backend has finished
//   boot      the page's script started executing        (reported by the page)
//   render    the page has mounted and subscribed        (reported by the page)
//
// Everything up to `webview` is native and measured here. The last two are
// facts only the page knows, so they arrive on the ui/ready call it already
// makes rather than through a channel invented for them.
//
// Milliseconds from the process mark, not absolute times: the reader wants
// "the window took 240ms", never a clock reading.
// ---------------------------------------------------------------------------

#include "csgo_project/json.hpp"

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>

namespace cs {

class StartupTrace {
public:
    // Stamped when the trace is constructed, which is why it is constructed
    // early. A mark taken later than the thing it names is worse than no mark.
    StartupTrace() = default;

    void mark_window() { stamp(windowMs_); }
    void mark_webview() { stamp(webViewMs_); }
    void mark_backend() { stamp(backendMs_); }

    /**
     * The page's own two marks, taken from its performance timeline.
     *
     * Negative means "the page did not report it", which is different from
     * zero and has to stay different: a launcher whose page never became ready
     * must not read as one that became ready instantly.
     */
    void record_page_marks(long long bootMs, long long renderMs)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (bootMs >= 0) {
            pageBootMs_ = bootMs;
        }
        if (renderMs >= 0) {
            pageRenderMs_ = renderMs;
        }
    }

    json::Value to_json() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        json::Value result = json::Value::object();
        result.set("windowMs", windowMs_.load());
        result.set("webViewMs", webViewMs_.load());
        result.set("backendMs", backendMs_.load());
        result.set("pageBootMs", pageBootMs_);
        result.set("pageRenderMs", pageRenderMs_);
        return result;
    }

private:
    void stamp(std::atomic<long long>& slot) const
    {
        const auto elapsed = std::chrono::steady_clock::now() - startedAt_;
        long long expected = -1;
        // Only the FIRST stamp counts. Re-creating the WebView2 controller
        // after a crash would otherwise overwrite the startup number with a
        // recovery number, which is a different measurement entirely.
        slot.compare_exchange_strong(
            expected,
            std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count());
    }

    std::chrono::steady_clock::time_point startedAt_ = std::chrono::steady_clock::now();
    mutable std::mutex mutex_;
    mutable std::atomic<long long> windowMs_{-1};
    mutable std::atomic<long long> webViewMs_{-1};
    mutable std::atomic<long long> backendMs_{-1};
    long long pageBootMs_ = -1;
    long long pageRenderMs_ = -1;
};

}  // namespace cs
