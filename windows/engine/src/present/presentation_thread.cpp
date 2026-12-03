#include "present/presentation_thread.hpp"

#include <algorithm>
#include <cstdint>
#include <exception>
#include <utility>

namespace osplay::engine {
namespace {

constexpr const wchar_t* kControlClass = L"OsplayViewerControl";
constexpr const wchar_t* kViewerClass = L"OsplayViewerWindow";
constexpr UINT kTaskMessage = WM_APP + 1;
constexpr UINT kMouseControlMessage = WM_APP + 2;
constexpr int kHotkeyId = 1;
constexpr int kMouseHotkeyId = 2;
constexpr UINT_PTR kMouseMoveTimer = 1;
constexpr auto kMouseMoveInterval = std::chrono::milliseconds(8);
constexpr std::uint8_t kMouseButtonCount = 5;

std::uint16_t normalized_coordinate(LONG value, LONG extent) {
    if (extent <= 1) {
        return 0;
    }
    const auto position = std::clamp(value, 0L, extent - 1);
    return static_cast<std::uint16_t>(static_cast<std::int64_t>(position) * UINT16_MAX /
                                      (extent - 1));
}

std::optional<std::uint8_t> button_for(UINT message, WPARAM wparam) {
    switch (message) {
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
        return std::uint8_t{0};
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
        return std::uint8_t{1};
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
        return std::uint8_t{2};
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP:
        return static_cast<std::uint8_t>(GET_XBUTTON_WPARAM(wparam) == XBUTTON1 ? 3 : 4);
    default:
        return std::nullopt;
    }
}

bool is_button_down(UINT message) {
    return message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN || message == WM_MBUTTONDOWN ||
           message == WM_XBUTTONDOWN;
}

} // namespace

PresentationThread::PresentationThread(Callbacks callbacks, Hotkey hotkey)
    : callbacks_(std::move(callbacks)) {
    std::promise<bool> ready;
    auto started = ready.get_future();
    thread_ = std::thread(
        [this, hotkey, promise = std::move(ready)]() mutable { run(hotkey, std::move(promise)); });
    hotkey_registered_ = started.get();
}

PresentationThread::~PresentationThread() {
    try {
        if (control_window_ != nullptr) {
            PostMessageW(control_window_, WM_CLOSE, 0, 0);
        }
        thread_.join();
    } catch (...) {
        std::terminate(); // the UI thread cannot be left running behind its owner
    }
}

HWND PresentationThread::create_window(const MonitorRect& rect, bool visible,
                                       std::uint8_t stream_id) {
    HWND window = nullptr;
    invoke([&] {
        // No redirection surface: the flip-model swap chain is the only content, which lets DWM
        // hand the monitor to it directly (independent flip).
        window = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP, kViewerClass, L"Osplay",
            WS_POPUP | (visible ? WS_VISIBLE : 0U), rect.left, rect.top, rect.right - rect.left,
            rect.bottom - rect.top, nullptr, nullptr, GetModuleHandleW(nullptr), this);
        if (window != nullptr) {
            viewer_windows_.emplace(window, stream_id);
        }
    });
    return window;
}

void PresentationThread::destroy_window(HWND window) {
    invoke([&] {
        if (GetCapture() == window) {
            release_mouse();
        }
        viewer_windows_.erase(window);
        DestroyWindow(window);
    });
}

void PresentationThread::show_window(HWND window, bool visible) {
    ShowWindowAsync(window, visible ? SW_SHOWNOACTIVATE : SW_HIDE);
}

void PresentationThread::set_display_required(bool required) {
    invoke([required] {
        SetThreadExecutionState(ES_CONTINUOUS |
                                (required ? ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED : 0U));
    });
}

void PresentationThread::set_mouse_control(bool enabled) {
    mouse_enabled_.store(enabled);
    if (control_window_ != nullptr) {
        PostMessageW(control_window_, kMouseControlMessage, 0, 0);
    }
}

std::optional<osplay_mouse_event> PresentationThread::pointer_event() const {
    POINT point{};
    if (!GetCursorPos(&point)) {
        return std::nullopt;
    }
    const HWND target = WindowFromPoint(point);
    const auto stream = viewer_windows_.find(target);
    RECT client{};
    if (stream == viewer_windows_.end() || !IsWindowVisible(target) ||
        !ScreenToClient(target, &point) || !GetClientRect(target, &client) ||
        !PtInRect(&client, point)) {
        return std::nullopt;
    }
    return osplay_mouse_event{.stream_id = stream->second,
                              .kind = OSPLAY_MOUSE_MOVE,
                              .x = normalized_coordinate(point.x, client.right),
                              .y = normalized_coordinate(point.y, client.bottom),
                              .button = 0,
                              .wheel_x = 0,
                              .wheel_y = 0};
}

void PresentationThread::emit_mouse(const osplay_mouse_event& event) {
    if (callbacks_.on_mouse) {
        callbacks_.on_mouse(event);
    }
}

void PresentationThread::flush_motion() {
    KillTimer(control_window_, kMouseMoveTimer);
    const auto pending = std::exchange(pending_move_, std::nullopt);
    if (pending && mouse_enabled_.load() && pointer_event()) {
        emit_mouse(*pending);
        last_move_ = std::chrono::steady_clock::now();
    }
}

void PresentationThread::release_mouse() {
    KillTimer(control_window_, kMouseMoveTimer);
    pending_move_.reset();
    const unsigned held = std::exchange(pressed_, 0);
    if (pointer_ && mouse_enabled_.load()) {
        auto release = *pointer_;
        release.kind = OSPLAY_MOUSE_BUTTON_UP;
        for (std::uint8_t button = 0; button < kMouseButtonCount; ++button) {
            if ((held & (1U << button)) != 0) {
                release.button = button;
                emit_mouse(release);
            }
        }
    }
    pointer_.reset();
    if (viewer_windows_.contains(GetCapture())) {
        ReleaseCapture();
    }
}

void PresentationThread::update_cursor() {
    if (pointer_event()) {
        SetCursor(mouse_enabled_.load() ? nullptr : LoadCursorW(nullptr, IDC_ARROW));
    }
}

bool PresentationThread::handle_mouse(HWND window, UINT message, WPARAM wparam) {
    if (message == WM_CAPTURECHANGED || message == WM_CANCELMODE || message == WM_MOUSELEAVE) {
        if (pressed_ != 0) {
            release_mouse();
        }
        return false;
    }
    const auto button = button_for(message, wparam);
    const bool is_wheel = message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL;
    if (!mouse_enabled_.load() || (!button && !is_wheel && message != WM_MOUSEMOVE)) {
        return false;
    }
    auto event = pointer_event();
    if (!event) {
        release_mouse();
        return true;
    }
    pointer_ = event;
    if (message == WM_MOUSEMOVE) {
        pending_move_ = event;
        if (std::chrono::steady_clock::now() - last_move_ >= kMouseMoveInterval) {
            flush_motion();
        } else {
            SetTimer(control_window_, kMouseMoveTimer,
                     static_cast<UINT>(kMouseMoveInterval.count()), nullptr);
        }
        return true;
    }
    flush_motion();
    if (is_wheel) {
        int& remainder = message == WM_MOUSEWHEEL ? wheel_y_ : wheel_x_;
        remainder += GET_WHEEL_DELTA_WPARAM(wparam);
        const auto notches = static_cast<std::int16_t>(remainder / WHEEL_DELTA);
        remainder %= WHEEL_DELTA;
        event->kind = OSPLAY_MOUSE_SCROLL;
        (message == WM_MOUSEWHEEL ? event->wheel_y : event->wheel_x) = notches;
        if (notches != 0) {
            emit_mouse(*event);
        }
        return true;
    }
    event->button = *button;
    if (is_button_down(message)) {
        pressed_ |= 1U << *button;
        SetCapture(window); // only during a pressed button over a viewer window
        if (GetCapture() != window) {
            TRACKMOUSEEVENT track{sizeof(TRACKMOUSEEVENT), TME_LEAVE, window, 0};
            TrackMouseEvent(&track);
        }
        event->kind = OSPLAY_MOUSE_BUTTON_DOWN;
    } else {
        pressed_ &= ~(1U << *button);
        event->kind = OSPLAY_MOUSE_BUTTON_UP;
    }
    emit_mouse(*event);
    if (pressed_ == 0 && viewer_windows_.contains(GetCapture())) {
        ReleaseCapture();
    }
    return true;
}

void PresentationThread::invoke(const std::function<void()>& task) {
    if (std::this_thread::get_id() == thread_.get_id()) {
        task();
        return;
    }
    // Runs synchronously on the UI thread.
    SendMessageW(control_window_, kTaskMessage, 0, reinterpret_cast<LPARAM>(&task));
}

void PresentationThread::run(Hotkey hotkey, std::promise<bool> ready) {
    // Window rectangles and monitor sizes in physical pixels, whatever the host process declares.
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = window_procedure;
    window_class.hInstance = instance;
    window_class.lpszClassName = kControlClass;
    RegisterClassExW(&window_class);
    window_class.lpszClassName = kViewerClass;
    window_class.lpfnWndProc = viewer_procedure;
    window_class.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    RegisterClassExW(&window_class);

    // A hidden top-level window: message-only windows would miss WM_DISPLAYCHANGE broadcasts.
    control_window_ = CreateWindowExW(0, kControlClass, L"Osplay", WS_OVERLAPPED, 0, 0, 0, 0,
                                      nullptr, nullptr, instance, this);
    const bool registered = control_window_ != nullptr &&
                            RegisterHotKey(control_window_, kHotkeyId,
                                           hotkey.modifiers | MOD_NOREPEAT, hotkey.key) != FALSE;
    if (control_window_ != nullptr) {
        RegisterHotKey(control_window_, kMouseHotkeyId,
                       MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_NOREPEAT, 'M');
    }
    ready.set_value(registered);
    if (control_window_ == nullptr) {
        return;
    }
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    SetThreadExecutionState(ES_CONTINUOUS);
}

LRESULT CALLBACK PresentationThread::window_procedure(HWND window, UINT message, WPARAM wparam,
                                                      LPARAM lparam) {
    if (message == WM_NCCREATE) {
        const auto* create =
            reinterpret_cast<const CREATESTRUCTW*>(lparam); // NOLINT(performance-no-int-to-ptr)
        SetWindowLongPtrW(window, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        return DefWindowProcW(window, message, wparam, lparam);
    }
    // This procedure only receives messages for the hidden control window.
    auto* self = reinterpret_cast<PresentationThread*>( // NOLINT(performance-no-int-to-ptr)
        GetWindowLongPtrW(window, GWLP_USERDATA));
    switch (message) {
    case kTaskMessage:
        try {
            // NOLINTNEXTLINE(performance-no-int-to-ptr): the task pointer sent by invoke()
            (*reinterpret_cast<const std::function<void()>*>(lparam))();
        } catch (...) {
            // The caller's task must not unwind through Win32; it reports its own result.
            OutputDebugStringW(L"Osplay: a presentation task threw\n");
        }
        return 0;
    case WM_HOTKEY:
        if (self != nullptr && wparam == kHotkeyId && self->callbacks_.on_hotkey) {
            self->callbacks_.on_hotkey();
        } else if (self != nullptr && wparam == kMouseHotkeyId &&
                   self->callbacks_.on_mouse_hotkey) {
            self->callbacks_.on_mouse_hotkey();
        }
        return 0;
    case kMouseControlMessage:
        if (self != nullptr) {
            self->release_mouse();
            self->wheel_x_ = 0;
            self->wheel_y_ = 0;
            self->update_cursor();
        }
        return 0;
    case WM_TIMER:
        if (self != nullptr && wparam == kMouseMoveTimer) {
            self->flush_motion();
        }
        return 0;
    case WM_DISPLAYCHANGE:
        if (self != nullptr && self->callbacks_.on_display_change) {
            self->callbacks_.on_display_change();
        }
        return 0;
    case WM_CLOSE:
        if (self != nullptr) {
            UnregisterHotKey(window, kMouseHotkeyId);
            UnregisterHotKey(window, kHotkeyId); // fails harmlessly if it was never registered
            DestroyWindow(window);
        }
        return 0;
    case WM_DESTROY:
        if (self != nullptr) {
            PostQuitMessage(0);
        }
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

LRESULT CALLBACK PresentationThread::viewer_procedure(HWND window, UINT message, WPARAM wparam,
                                                      LPARAM lparam) {
    if (message == WM_NCCREATE) {
        const auto* create =
            reinterpret_cast<const CREATESTRUCTW*>(lparam); // NOLINT(performance-no-int-to-ptr)
        SetWindowLongPtrW(window, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        return DefWindowProcW(window, message, wparam, lparam);
    }
    auto* self = reinterpret_cast<PresentationThread*>( // NOLINT(performance-no-int-to-ptr)
        GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_SETCURSOR && self != nullptr) {
        self->update_cursor();
        return TRUE;
    }
    if (message == WM_ERASEBKGND) {
        return 1;
    }
    if (message == WM_CLOSE) {
        return 0; // viewer windows are closed by the session, not by Alt+F4
    }
    if (self != nullptr && self->handle_mouse(window, message, wparam)) {
        return message == WM_XBUTTONDOWN || message == WM_XBUTTONUP ? TRUE : 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

} // namespace osplay::engine
