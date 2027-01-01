#pragma once

// ---------------------------------------------------------------------------
// The launcher's sounds.
//
// Extracted from GraphicalClient so the WebView2 front end can play them too.
// It could not before, which meant the web client was silent -- no click, no
// message, no match-found -- and the Settings sound panel had nothing to test.
//
// One clip here is not fire-and-forget: the ready-check countdown has to be
// STOPPED (see stop()) the instant everybody accepts, because it and the
// match-found fanfare must never overlap.
//
// MCI (winmm, already linked) plays mp3 without adding a dependency. Each clip
// is opened ONCE under its own alias and replayed with "play <alias> from 0",
// so a rapid click restarts the sound instead of queueing copies or paying the
// open cost on every press. A missing or unplayable file is logged once and
// then silently skipped -- no sound must ever be able to break the launcher.
//
// ONE INSTANCE PER PROCESS. MCI aliases are process-global strings, so a second
// SoundPlayer would open clips under aliases the first one already holds and
// the two would close each other's. Nothing enforces it, because nothing needs
// to: one front end runs per process, chosen by --ui.
//
// Header-only, and in src/ rather than include/, because it is a front-end
// service rather than part of the application core. mci_volume_from_percent is
// extracted verbatim by tools/run_launch_options_tests.sh, which is why the
// clamp here is a local helper rather than gui_app's clamp_int -- the test
// compiles this function on its own.
//
// ONE THREAD OWNS MCI (28 Sep 2026). An MCI device answers only the thread
// that opened it. The clips used to be opened on the window thread and then
// played from the matchmaking poll thread too, and every one of those plays
// failed ("The specified device is not open or is not recognized by MCI" in
// the launcher logs of 26 and 27 Sep): the accept countdown, the match-found
// sting and the queue warning the poll starts were silent unless the page
// happened to play them as well. Every MCI command -- open, play, stop,
// volume, close -- now runs on one sound thread of its own, in the order it
// was asked for. play() and stop() only queue the command and return at once,
// so no caller (the window thread included) waits on the audio driver any
// more, and two threads can never be inside MCI together.
// ---------------------------------------------------------------------------

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
// WIN32_LEAN_AND_MEAN excludes mmsystem, and mciSendStringW lives there. The
// launcher links winmm already.
#include <mmsystem.h>
#if defined(_WIN32)
// CoInitializeEx for the sound thread (see worker_main).
#include <objbase.h>
#endif

#include "csgo_project/client_state.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace cs {

enum class SoundId { Click = 0, MatchFound, AcceptCountdown, Message, Notification, QueueWarning, Count };

// Volume is stored as a percentage so the slider and the config file both
// read naturally; MCI's own scale is 0-1000, so the mapping is x10. 35% is
// where the fixed volume used to sit, which is what an existing install
// keeps until the player moves the slider.
inline constexpr int kDefaultSoundVolumePercent = 35;

// How many sound output devices Windows reports. Zero means every clip will
// fail quietly (see above), so the accept countdown is silent: Settings says
// so in a plain line, and the state report records it for support. The
// window flash and the Windows notification do not depend on it.
inline int sound_output_device_count()
{
    return static_cast<int>(waveOutGetNumDevs());
}

inline int clamp_percent(int value, int low, int high)
{
    return value < low ? low : (value > high ? high : value);
}

inline int mci_volume_from_percent(int percent)
{
    return clamp_percent(percent, 0, 100) * 10;
}

class SoundPlayer {
public:
    SoundPlayer() = default;
    ~SoundPlayer() { shutdown(); }

    SoundPlayer(const SoundPlayer&) = delete;
    SoundPlayer& operator=(const SoundPlayer&) = delete;

    // Opens every clip and applies `volumePercent`. Safe to call with the
    // assets folder missing; every clip is simply skipped.
    void initialise(int volumePercent, bool enabled)
    {
        volumePercent_.store(clamp_percent(volumePercent, 0, 100), std::memory_order_relaxed);
        enabled_.store(enabled, std::memory_order_relaxed);

        // The opening happens on the sound thread, so the window thread that
        // calls this is not held up while MCI loads six mp3 files.
        if (!start_worker()) {
            debug_log("the sound thread could not be started; the launcher's sounds are off for this session");
            return;
        }
        post([this]() { open_clips(); });
    }

private:
    // On the sound thread only.
    void open_clips()
    {
        // NO OUTPUT DEVICE, NO CLIPS (sweep, 27 Sep 2026). The 6 Sep crash was
        // a PC with no working audio device: MCI failed politely and then the
        // DirectSound path underneath it faulted inside DSOUND.DLL. With no
        // clip open, play() returns before MCI is ever asked. Settings already
        // tells the player there is no sound device (sound_output_device_count).
        if (sound_output_device_count() <= 0) {
            debug_log("no sound output device; the launcher's sounds are off for this session");
            return;
        }

        std::filesystem::path assetDir = module_directory() / "assets";
        if (!path_exists(assetDir)) {
            assetDir = module_directory() / ".." / "assets";
        }
        const struct { SoundId id; const wchar_t* file; const wchar_t* alias; } clips[] = {
            { SoundId::Click,        L"click.mp3",        L"cs_snd_click" },
            { SoundId::MatchFound,   L"match found.mp3",  L"cs_snd_match" },
            // The ready-check clip. Its length (~20s) is what readySeconds_
            // defaults to on the coordinator, so one playback covers exactly
            // one prompt and nothing has to loop it.
            { SoundId::AcceptCountdown, L"accept timer countdown.mp3", L"cs_snd_accept" },
            { SoundId::Message,      L"message.mp3",      L"cs_snd_message" },
            { SoundId::Notification, L"notification.mp3", L"cs_snd_notify" },
            // The 10-minute "are you still searching?" prompt.
            { SoundId::QueueWarning, L"queue warning.mp3", L"cs_snd_queuewarn" },
        };
        for (const auto& clip : clips) {
            const std::filesystem::path path = assetDir / clip.file;
            if (!path_exists(path)) {
                debug_log("sound not found: " + path_to_utf8(path));
                continue;
            }
            // Quoted path: the filenames contain spaces ("match found.mp3").
            const std::wstring open = L"open \"" + path.wstring() + L"\" type mpegvideo alias " + clip.alias;
            const MCIERROR result = mciSendStringW(open.c_str(), nullptr, 0, nullptr);
            if (result != 0) {
                wchar_t reason[256] = {};
                mciGetErrorStringW(result, reason, 255);
                debug_log("sound failed to open " + path_to_utf8(path) + ": " + wide_to_utf8(reason));
                continue;
            }
            aliases_[static_cast<std::size_t>(clip.id)] = clip.alias;
        }
        apply_volume();
    }

public:
    // Queues the clip on the sound thread and returns at once. Safe from any
    // thread: the matchmaking poll, the window thread, a bridge worker.
    void play(SoundId id) const
    {
        if (!enabled() || volume_percent() <= 0) {
            return;
        }
        post([this, id]() { play_now(id); });
    }

private:
    // On the sound thread only.
    void play_now(SoundId id) const
    {
        const std::wstring& alias = aliases_[static_cast<std::size_t>(id)];
        if (alias.empty()) {
            // The queue warning must never be silent (5 Oct 2026): it is the
            // one clip only the launcher itself starts, so when its file is
            // missing or would not open, the player was dropped from the
            // queue without hearing anything. The notification clip stands in.
            if (id == SoundId::QueueWarning) {
                debug_log("queue warning clip is not open (file missing or unplayable); playing the notification sound instead");
                play_now(SoundId::Notification);
            }
            return;
        }
        // Re-assert the level on THIS alias immediately before playing.
        //
        // This is what makes the volume slider audible, and it is here rather
        // than only in set_volume_percent() because "setaudio ... volume to"
        // is not reliably sticky on the mpegvideo device: it can be rejected
        // outright, and it is silently reset when a clip is re-cued. The
        // symptom was the reported one -- the slider moved, the readout
        // changed, the config file was written, and every clip still played at
        // whatever level MCI happened to be holding.
        //
        // The cost is one mciSendStringW per playback, which is a string
        // command on an already-open device: nothing next to decoding the mp3
        // that follows it.
        // One start per event for the three match alerts. Since the sound
        // thread (28 Sep 2026) the launcher itself plays the accept countdown,
        // the match-found sting and the queue warning, and the page still asks
        // for the same clip a few milliseconds later. "from 0" would restart
        // it, which is heard as a stutter on the most important sound the
        // launcher makes. A second request for the same alert inside
        // kAlertRepeatGapMs is the same event and is let play on. stop_now()
        // clears the mark, so a new ready check straight after a declined one
        // still sounds. Clicks and chat sounds are unaffected.
        const std::size_t index = static_cast<std::size_t>(id);
        const bool isAlert = id == SoundId::MatchFound || id == SoundId::AcceptCountdown ||
                             id == SoundId::QueueWarning;
        const auto now = std::chrono::steady_clock::now();
        if (isAlert && lastAlertStart_[index] != std::chrono::steady_clock::time_point{} &&
            now - lastAlertStart_[index] < std::chrono::milliseconds(kAlertRepeatGapMs)) {
            return;
        }

        apply_volume_to(alias);

        // "from 0" rewinds, so repeated triggers restart rather than no-op on
        // a clip that is still playing.
        const std::wstring command = L"play " + alias + L" from 0";
        const MCIERROR result = mciSendStringW(command.c_str(), nullptr, 0, nullptr);
        if (result != 0) {
            debug_log("sound play failed: " + mci_error_text(result));
            // Same rule as a clip that never opened: see the top of this function.
            if (id == SoundId::QueueWarning) {
                play_now(SoundId::Notification);
            }
        } else if (isAlert) {
            lastAlertStart_[index] = now;
        }
    }

public:
    /**
     * Plays a sound file by path (20 Oct 2026): the game's own UI sounds,
     * extracted from the player's install (see sound/play-game in
     * settings_commands.cpp). Each distinct `key` is opened once, on the sound
     * thread, under its own alias and replayed "from 0" like the built-in
     * clips; a file that will not open is logged once and then skipped, so a
     * missing or odd game file can never be heard as an error. Same gate as
     * play(): nothing plays while the launcher's sounds are off or at 0 %.
     */
    void play_file(const std::string& key, const std::filesystem::path& file) const
    {
        if (!enabled() || volume_percent() <= 0 || key.empty()) {
            return;
        }
        post([this, key, file]() { play_file_now(key, file); });
    }

private:
    // On the sound thread only.
    void play_file_now(const std::string& key, const std::filesystem::path& file) const
    {
        if (sound_output_device_count() <= 0) {
            return;  // the same no-device rule as open_clips()
        }
        auto found = gameAliases_.find(key);
        if (found == gameAliases_.end()) {
            std::wstring alias;
            if (path_exists(file)) {
                alias = L"cs_gs_" + std::to_wstring(gameAliases_.size());
                const std::wstring open = L"open \"" + file.wstring() + L"\" type mpegvideo alias " + alias;
                const MCIERROR result = mciSendStringW(open.c_str(), nullptr, 0, nullptr);
                if (result != 0) {
                    debug_log("game sound failed to open " + path_to_utf8(file) + ": " + mci_error_text(result));
                    alias.clear();
                }
            } else {
                debug_log("game sound not found: " + path_to_utf8(file));
            }
            // An empty alias is remembered too, so a bad file is reported once.
            found = gameAliases_.emplace(key, alias).first;
        }
        const std::wstring& alias = found->second;
        if (alias.empty()) {
            return;
        }
        apply_volume_to(alias);
        const std::wstring command = L"play " + alias + L" from 0";
        const MCIERROR result = mciSendStringW(command.c_str(), nullptr, 0, nullptr);
        if (result != 0) {
            debug_log("game sound play failed: " + mci_error_text(result));
        }
    }

public:
    /**
     * Stops a clip mid-playback and rewinds it.
     *
     * The ready-check countdown is why this exists. It runs for the whole
     * twenty seconds of the prompt, and the moment the last player accepts it
     * has to be silent -- so that "match found" lands on quiet rather than on
     * top of a clock that is still ticking. Those two must never be audible
     * together; that is the requirement, and this is the half of it that
     * cannot be expressed by play() alone.
     *
     * Deliberately NOT gated on enabled(): sounds muted while a clip is
     * already playing must still be able to stop it. Silencing something is
     * never the thing you want a mute switch to prevent.
     *
     * "seek to start" follows the stop because a stopped MCI clip keeps its
     * cursor. play() asks for "from 0" and every device honours it, but a
     * clip that is left parked at its end is one device quirk away from
     * replaying as a quarter-second of nothing.
     */
    void stop(SoundId id) const
    {
        post([this, id]() { stop_now(id); });
    }

private:
    // On the sound thread only.
    void stop_now(SoundId id) const
    {
        const std::wstring& alias = aliases_[static_cast<std::size_t>(id)];
        if (alias.empty()) {
            return;
        }
        lastAlertStart_[static_cast<std::size_t>(id)] = std::chrono::steady_clock::time_point{};
        const std::wstring stopCommand = L"stop " + alias;
        mciSendStringW(stopCommand.c_str(), nullptr, 0, nullptr);
        const std::wstring rewind = L"seek " + alias + L" to start";
        mciSendStringW(rewind.c_str(), nullptr, 0, nullptr);
    }

public:
    int volume_percent() const { return volumePercent_.load(std::memory_order_relaxed); }
    bool enabled() const { return enabled_.load(std::memory_order_relaxed); }

    /**
     * Sets the level, and reports whether MCI actually took it.
     *
     * The return value used to mean "the number changed", which let a caller
     * skip redundant MCI traffic during a drag. That was the wrong question to
     * answer: the number changing is not the thing anybody wants to know, and
     * the thing they do want -- did the audio level move -- was thrown away.
     * It now means "the device accepted this level", so settings/sound can
     * tell the player the truth when it did not.
     *
     * An unchanged value still short-circuits, but reports success rather than
     * failure: asking for the level that is already set is not an error.
     */
    bool set_volume_percent(int percent)
    {
        const int clamped = clamp_percent(percent, 0, 100);
        if (clamped == volume_percent()) {
            return true;
        }
        volumePercent_.store(clamped, std::memory_order_relaxed);
        if (!workerRunning_.load()) {
            return true;  // no clip is open, so nothing can refuse the level
        }
        // Waits for the sound thread's answer -- this is called from a bridge
        // worker, never from the sound thread itself -- but not for ever: a
        // driver that has hung is reported as having refused, which it did.
        const auto answer = std::make_shared<std::promise<bool>>();
        std::future<bool> applied = answer->get_future();
        if (!post([this, answer]() { answer->set_value(apply_volume()); })) {
            return true;
        }
        if (applied.wait_for(std::chrono::seconds(5)) != std::future_status::ready) {
            return false;
        }
        try {
            return applied.get();
        } catch (...) {
            return false;  // the thread was shut down before it got to it
        }
    }

    void set_enabled(bool enabled) { enabled_.store(enabled, std::memory_order_relaxed); }

    // Closes every clip ON THE SOUND THREAD (an MCI device belongs to the
    // thread that opened it) and then ends that thread. The destructor calls
    // this; calling it twice is harmless.
    void shutdown()
    {
        if (!worker_.joinable()) {
            return;
        }
        post([this]() { close_clips(); });
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            stopRequested_ = true;
        }
        workerRunning_.store(false);
        wake_worker();
        worker_.join();
    }

private:
    static std::string mci_error_text(MCIERROR error)
    {
        wchar_t reason[256] = {};
        mciGetErrorStringW(error, reason, 255);
        return wide_to_utf8(reason);
    }

    /**
     * Sets the current level on ONE alias.
     *
     * Returns false if MCI refused. The return value is the point: the
     * previous version of this code called mciSendStringW and discarded the
     * MCIERROR, so a device that does not accept `setaudio volume` -- which
     * mpegvideo, depending on the machine's codec, may not -- failed on every
     * clip, every time, and said nothing. volume_percent() kept returning the
     * number the player chose, the bridge echoed it back, Settings displayed
     * it, and the audio never changed. A discarded error is how a setting
     * becomes decorative.
     */
    bool apply_volume_to(const std::wstring& alias) const
    {
        if (alias.empty()) {
            return true;
        }
        const std::wstring level = std::to_wstring(mci_volume_from_percent(volume_percent()));
        const std::wstring command = L"setaudio " + alias + L" volume to " + level;
        const MCIERROR result = mciSendStringW(command.c_str(), nullptr, 0, nullptr);
        if (result != 0) {
            debug_log("sound volume rejected for alias: " + mci_error_text(result));
            return false;
        }
        return true;
    }

    // Applied to every open clip, once after the clips are opened and again
    // whenever the volume changes. play() re-applies per clip on top of this;
    // see the comment there for why once is not enough.
    bool apply_volume() const
    {
        bool allApplied = true;
        for (const std::wstring& alias : aliases_) {
            if (!apply_volume_to(alias)) {
                allApplied = false;
            }
        }
        return allApplied;
    }

    // On the sound thread only.
    void close_clips()
    {
        for (std::wstring& alias : aliases_) {
            if (alias.empty()) {
                continue;
            }
            const std::wstring command = L"close " + alias;
            mciSendStringW(command.c_str(), nullptr, 0, nullptr);
            alias.clear();
        }
        for (auto& entry : gameAliases_) {
            if (!entry.second.empty()) {
                const std::wstring command = L"close " + entry.second;
                mciSendStringW(command.c_str(), nullptr, 0, nullptr);
            }
        }
        gameAliases_.clear();
    }

    // -- the sound thread ------------------------------------------------

    // Starts the thread and waits until it has a message queue, so the first
    // wake-up can never be lost. False only if Windows would not start it.
    bool start_worker()
    {
        if (worker_.joinable()) {
            return workerRunning_.load();
        }
        // Shared, not on this stack: the thread still holds the promise for
        // a moment after this function has its answer and returns.
        const auto ready = std::make_shared<std::promise<DWORD>>();
        std::future<DWORD> readyId = ready->get_future();
        try {
            worker_ = std::thread([this, ready]() { worker_main(*ready); });
        } catch (...) {
            return false;
        }
        const DWORD id = readyId.get();
        workerThreadId_.store(id);
        workerRunning_.store(id != 0);
        return id != 0;
    }

    void worker_main(std::promise<DWORD>& ready)
    {
#if defined(_WIN32)
        // The same apartment the window thread has, which is where these
        // clips were opened and played successfully until now.
        const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
#endif
        MSG message{};
        // Creates this thread's message queue before anyone can post to it.
        PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
        ready.set_value(GetCurrentThreadId());

        // A real message loop, not just a queue: the audio driver behind MCI
        // may create windows on this thread and expects them to be pumped.
        bool running = true;
        while (running && GetMessageW(&message, nullptr, 0, 0) > 0) {
            if (message.hwnd == nullptr && message.message == kWakeMessage) {
                running = run_queued();
                continue;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        run_queued();  // anything posted last, the clips' close included
#if defined(_WIN32)
        if (SUCCEEDED(com)) {
            CoUninitialize();
        }
#endif
    }

    // Runs every queued command in the order it was asked for. False once
    // shutdown() has asked the thread to end.
    bool run_queued()
    {
        for (;;) {
            std::function<void()> job;
            {
                std::lock_guard<std::mutex> lock(queueMutex_);
                if (queue_.empty()) {
                    return !stopRequested_;
                }
                job = std::move(queue_.front());
                queue_.pop_front();
            }
            try {
                job();
            } catch (...) {
                // No sound may ever take the launcher down with it.
            }
        }
    }

    // Queues one command for the sound thread. False when there is no sound
    // thread (never started, or shut down), in which case nothing is queued.
    bool post(std::function<void()> job) const
    {
        if (!workerRunning_.load()) {
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            queue_.push_back(std::move(job));
        }
        wake_worker();
        return true;
    }

    void wake_worker() const
    {
        const DWORD id = workerThreadId_.load();
        if (id != 0) {
            PostThreadMessageW(id, kWakeMessage, 0, 0);
        }
    }

    // `aliases_` is only ever touched on the sound thread -- opened, played,
    // stopped and closed there -- so it needs no lock, and MCI's own strings
    // stay owned by one place.
    std::array<std::wstring, static_cast<std::size_t>(SoundId::Count)> aliases_{};
    // The game's UI sounds by key (play_file); sound thread only, like
    // aliases_. Mutable because play_file is const like play().
    mutable std::map<std::string, std::wstring> gameAliases_;
    // When each match alert last started (sound thread only; see play_now).
    static constexpr int kAlertRepeatGapMs = 1500;
    mutable std::array<std::chrono::steady_clock::time_point,
                       static_cast<std::size_t>(SoundId::Count)> lastAlertStart_{};

    // These two ARE touched from two threads and used to be plain scalars,
    // which was a data race with no symptom loud enough to notice: the bridge
    // command that changes them runs on the dispatcher's worker pool (it
    // writes the config file, which can block), while play() and
    // settings/sound-test run inline on the UI thread. Relaxed ordering is
    // enough -- neither value guards anything else, and the only requirement
    // is that a read sees a whole int rather than a torn one.
    std::atomic<bool> enabled_{true};
    std::atomic<int> volumePercent_{kDefaultSoundVolumePercent};

    // ONE MCI COMMAND AT A TIME (sweep, 27 Sep 2026). play() is asked for on
    // the matchmaking poll thread (the accept countdown) and on the window
    // thread (sound tests), and the volume from a bridge worker, all against
    // the same open mpegvideo devices. The 6 Sep crash dump showed DSOUND.DLL
    // faulting on two threads at once. Since 28 Sep every command runs on the
    // one sound thread, so that cannot happen, and the queue below is all the
    // other threads ever touch.
    static constexpr UINT kWakeMessage = WM_APP + 0x5A;
    mutable std::mutex queueMutex_;
    mutable std::deque<std::function<void()>> queue_;
    bool stopRequested_ = false;  // guarded by queueMutex_
    std::thread worker_;
    std::atomic<DWORD> workerThreadId_{0};
    std::atomic<bool> workerRunning_{false};
};

}  // namespace cs
