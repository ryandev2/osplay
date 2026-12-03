#pragma once

// The viewer's UI thread (DEVPLAN: presentation runs on its own thread): it owns the borderless
// windows that cover the target monitors, the hide/show hotkey and the display-required power
// state, and reports display changes. Swap chains present from the stream threads; only window
// creation, destruction and messages happen here.

#include "host/stream_pipeline.hpp"

#include <osplay/osplay.h>

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <thread>
#include <unordered_map>

namespace osplay::engine {

class PresentationThread {
public:
    struct Callbacks {
        std::function<void()> on_hotkey;         ///< the hide/show hotkey was pressed
        std::function<void()> on_display_change; ///< monitors were added, removed or changed
        std::function<void()> on_mouse_hotkey;   ///< toggles forwarding to the Mac
        std::function<void(const osplay_mouse_event&)> on_mouse; ///< a viewer-window pointer event
    };

    /// RegisterHotKey's MOD_* bits (without MOD_NOREPEAT) and virtual-key code.
    struct Hotkey {
        unsigned modifiers = 0;
        unsigned key = 0;
    };

    /// Starts the thread; `hotkey_registered` reports whether the hotkey could be taken.
    PresentationThread(Callbacks callbacks, Hotkey hotkey);
    ~PresentationThread();
    PresentationThread(const PresentationThread&) = delete;
    PresentationThread& operator=(const PresentationThread&) = delete;
    PresentationThread(PresentationThread&&) = delete;
    PresentationThread& operator=(PresentationThread&&) = delete;

    [[nodiscard]] bool hotkey_registered() const { return hotkey_registered_; }

    /// A borderless topmost window exactly covering `rect` (desktop pixels); null on failure.
    [[nodiscard]] HWND create_window(const MonitorRect& rect, bool visible, std::uint8_t stream_id);
    void destroy_window(HWND window);
    /// Asynchronous, so a decode thread never waits for the UI thread to repaint.
    static void show_window(HWND window, bool visible);
    /// Keeps the displays on while a viewer is visible (SetThreadExecutionState on this thread).
    void set_display_required(bool required);
    /// A remote grant may arrive on the session's I/O thread.
    void set_mouse_control(bool enabled);

private:
    static LRESULT CALLBACK window_procedure(HWND window, UINT message, WPARAM wparam,
                                             LPARAM lparam);
    static LRESULT CALLBACK viewer_procedure(HWND window, UINT message, WPARAM wparam,
                                             LPARAM lparam);
    void run(Hotkey hotkey, std::promise<bool> ready);
    [[nodiscard]] std::optional<osplay_mouse_event> pointer_event() const;
    [[nodiscard]] bool handle_mouse(HWND window, UINT message, WPARAM wparam);
    void emit_mouse(const osplay_mouse_event& event);
    void flush_motion();
    void release_mouse();
    void update_cursor();
    void invoke(const std::function<void()>& task);

    Callbacks callbacks_;
    HWND control_window_ = nullptr; // hidden; receives the hotkey, display changes and tasks
    bool hotkey_registered_ = false;
    std::atomic<bool> mouse_enabled_{false};
    // Viewer windows, button state and pending motion belong to the presentation thread.
    std::unordered_map<HWND, std::uint8_t> viewer_windows_;
    std::optional<osplay_mouse_event> pointer_;
    std::optional<osplay_mouse_event> pending_move_;
    std::chrono::steady_clock::time_point last_move_{};
    unsigned pressed_ = 0;
    int wheel_x_ = 0;
    int wheel_y_ = 0;
    std::thread thread_;
};

} // namespace osplay::engine
