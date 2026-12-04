#include "present/presentation_thread.hpp"

#include <windowsx.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <limits>
#include <new>
#include <utility>

namespace osplay::engine {
namespace {

constexpr const wchar_t* kControlClass = L"OsplayViewerControl";
constexpr const wchar_t* kViewerClass = L"OsplayViewerWindow";
constexpr UINT kTaskMessage = WM_APP + 1;
constexpr UINT kMouseControlMessage = WM_APP + 2;
constexpr UINT kBuiltinExitMessage = WM_APP + 3;
constexpr UINT kCursorUpdateMessage = WM_APP + 4;
constexpr int kHotkeyId = 1;
constexpr int kMouseHotkeyId = 2;
constexpr UINT_PTR kMouseMoveTimer = 1;
constexpr auto kMouseMoveInterval = std::chrono::milliseconds(8);
constexpr auto kLocalMousePriority = std::chrono::milliseconds(80);
constexpr auto kRemoteCursorFreshness = std::chrono::milliseconds(200);
constexpr auto kWarpMessageLifetime = std::chrono::milliseconds(100);
constexpr std::uint8_t kMouseButtonCount = 5;
constexpr std::uint16_t kFullViewerHeight = std::numeric_limits<std::uint16_t>::max();
constexpr USHORT kDesktopUsagePage = 1;
constexpr USHORT kMouseUsage = 2;

std::uint16_t mouse_delta(LONG delta) {
    constexpr auto limit = static_cast<LONG>(OSPLAY_MAX_RELATIVE_MOUSE_DELTA);
    return std::bit_cast<std::uint16_t>(
        static_cast<std::int16_t>(std::clamp(delta, -limit, limit)));
}

std::uint16_t normalized_coordinate(LONG value, LONG extent) {
    if (extent <= 1) {
        return 0;
    }
    const auto position = std::clamp(value, 0L, extent - 1);
    return static_cast<std::uint16_t>(static_cast<std::int64_t>(position) * UINT16_MAX /
                                      (extent - 1));
}

LONG client_coordinate(std::int32_t normalized, LONG extent) {
    return static_cast<LONG>(
        (static_cast<std::int64_t>(normalized) * (extent - 1) + UINT16_MAX / 2) / UINT16_MAX);
}

bool system_mouse_button_down() {
    constexpr std::array buttons{VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2};
    return std::ranges::any_of(buttons, [](int button) { return GetAsyncKeyState(button) < 0; });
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

bool follows_shape(std::uint32_t candidate, std::uint32_t previous) {
    // Shape IDs increase for each change. A late datagram must not replace a newer cursor.
    return std::bit_cast<std::int32_t>(candidate - previous) > 0;
}

HCURSOR make_cursor(const CursorImage& image) {
    BITMAPINFO color_info{};
    color_info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    color_info.bmiHeader.biWidth = image.width;
    color_info.bmiHeader.biHeight = -static_cast<LONG>(image.height);
    color_info.bmiHeader.biPlanes = 1;
    color_info.bmiHeader.biBitCount = 32;
    color_info.bmiHeader.biCompression = BI_RGB;
    void* color_bits = nullptr;
    const HBITMAP color =
        CreateDIBSection(nullptr, &color_info, DIB_RGB_COLORS, &color_bits, nullptr, 0);
    if (color == nullptr) {
        return nullptr;
    }

    struct MaskInfo {
        BITMAPINFOHEADER header;
        std::array<RGBQUAD, 2> colors; // black and white entries for the 1-bit AND mask
    };
    MaskInfo mask_info{.header = color_info.bmiHeader,
                       .colors = {RGBQUAD{}, RGBQUAD{255, 255, 255, 0}}};
    mask_info.header.biBitCount = 1;
    void* mask_bits = nullptr;
    const HBITMAP mask = CreateDIBSection(nullptr, reinterpret_cast<BITMAPINFO*>(&mask_info),
                                          DIB_RGB_COLORS, &mask_bits, nullptr, 0);
    if (mask == nullptr) {
        DeleteObject(color);
        return nullptr;
    }

    std::memcpy(color_bits, image.bgra.data(), image.bgra.size());
    // Align each 1-bit row to a DWORD. Transparent pixels also set the Win32 AND mask.
    const auto mask_pitch = (static_cast<std::size_t>(image.width) + 31) / 32 * 4;
    auto* mask_bytes = static_cast<std::uint8_t*>(mask_bits);
    std::fill_n(mask_bytes, mask_pitch * image.height, std::uint8_t{0});
    for (std::size_t row = 0; row < image.height; ++row) {
        for (std::size_t x = 0; x < image.width; ++x) {
            if (image.bgra[(row * image.width + x) * 4 + 3] == 0) {
                mask_bytes[row * mask_pitch + x / 8] |= static_cast<std::uint8_t>(0x80U >> (x % 8));
            }
        }
    }
    ICONINFO info{.fIcon = FALSE,
                  .xHotspot = image.hotspot_x,
                  .yHotspot = image.hotspot_y,
                  .hbmMask = mask,
                  .hbmColor = color};
    const HCURSOR cursor = CreateIconIndirect(&info);
    DeleteObject(mask);
    DeleteObject(color);
    return cursor;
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
        window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP,
                                 kViewerClass, L"Osplay Ryan Fork",
                                 WS_POPUP | (visible ? WS_VISIBLE : 0U), rect.left, rect.top,
                                 rect.right - rect.left, rect.bottom - rect.top, nullptr, nullptr,
                                 GetModuleHandleW(nullptr), this);
        if (window != nullptr) {
            viewer_windows_.emplace(window, stream_id);
        }
    });
    return window;
}

void PresentationThread::destroy_window(HWND window) {
    invoke([&] {
        if (builtin_window_ == window) {
            builtin_capture_lost();
        } else if (GetCapture() == window) {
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

void PresentationThread::set_mouse_control(bool enabled, bool local_cursor, bool builtin_target,
                                           const MouseBottoms& bottom, bool remote_cursor_shapes,
                                           bool remote_cursor_position) {
    for (std::size_t stream = 0; stream < bottom.size(); ++stream) {
        visible_bottom_[stream].store(bottom[stream] == 0 ? kFullViewerHeight : bottom[stream]);
    }
    {
        const std::scoped_lock lock(cursor_inbox_mutex_);
        const bool accepts_remote_cursor = enabled && local_cursor && remote_cursor_shapes;
        const bool follows_remote_cursor = accepts_remote_cursor && remote_cursor_position;
        if (accepts_remote_cursor_ != accepts_remote_cursor ||
            follows_remote_cursor_.load() != follows_remote_cursor) {
            accepts_remote_cursor_ = accepts_remote_cursor;
            pending_cursor_shape_.reset();
            pending_cursor_position_.reset();
            ++cursor_epoch_;
        }
        follows_remote_cursor_.store(follows_remote_cursor);
        remote_cursor_shapes_.store(remote_cursor_shapes);
        local_cursor_.store(local_cursor);
        builtin_target_.store(builtin_target);
        mouse_enabled_.store(enabled);
    }
    if (control_window_ != nullptr) {
        PostMessageW(control_window_, kMouseControlMessage, 0, 0);
    }
}

void PresentationThread::leave_builtin_from_mac(bool preserve_buttons) {
    if (control_window_ != nullptr) {
        PostMessageW(control_window_, kBuiltinExitMessage, preserve_buttons ? 1 : 0, 0);
    }
}

void PresentationThread::set_remote_cursor_shape(const osplay_cursor_shape& shape) {
    if (shape.width == 0 || shape.width > kMaxCursorSide || shape.height == 0 ||
        shape.height > kMaxCursorSide || shape.hotspot_x >= shape.width ||
        shape.hotspot_y >= shape.height || shape.bgra == nullptr ||
        shape.length != static_cast<std::size_t>(shape.width) * shape.height * 4) {
        return;
    }
    const std::scoped_lock lock(cursor_inbox_mutex_);
    if (!accepts_remote_cursor_ ||
        (pending_cursor_shape_ && !follows_shape(shape.shape_id, pending_cursor_shape_->id))) {
        return;
    }
    try {
        // The core's image storage is only valid for this callback.
        pending_cursor_shape_ =
            RemoteCursorShape{.id = shape.shape_id,
                              .image = {.width = shape.width,
                                        .height = shape.height,
                                        .hotspot_x = shape.hotspot_x,
                                        .hotspot_y = shape.hotspot_y,
                                        .bgra = {shape.bgra, shape.bgra + shape.length}}};
    } catch (const std::bad_alloc&) {
        return;
    }
    post_cursor_update();
}

void PresentationThread::set_remote_cursor_position(const osplay_cursor_position& position) {
    const std::scoped_lock lock(cursor_inbox_mutex_);
    if (!accepts_remote_cursor_ ||
        (pending_cursor_position_ &&
         position.capture_time_us < pending_cursor_position_->position.capture_time_us)) {
        return;
    }
    pending_cursor_position_ =
        RemoteCursorPosition{.position = position, .received = std::chrono::steady_clock::now()};
    post_cursor_update();
}

void PresentationThread::post_cursor_update() {
    // Called with cursor_inbox_mutex_ held. Never wait for the UI thread from the session callback.
    if (!cursor_update_posted_ && control_window_ != nullptr) {
        cursor_update_posted_ = PostMessageW(control_window_, kCursorUpdateMessage, 0, 0) != FALSE;
    }
}

void PresentationThread::apply_cursor_updates() {
    std::optional<RemoteCursorShape> shape;
    std::optional<RemoteCursorPosition> position;
    std::uint32_t epoch = 0;
    {
        const std::scoped_lock lock(cursor_inbox_mutex_);
        shape = std::exchange(pending_cursor_shape_, std::nullopt);
        position = std::exchange(pending_cursor_position_, std::nullopt);
        epoch = cursor_epoch_.load();
        cursor_update_posted_ = false;
    }
    refresh_cursor_epoch();
    if (epoch != applied_cursor_epoch_) {
        return;
    }
    if (position && (!remote_cursor_position_ || position->position.capture_time_us >=
                                                     remote_cursor_position_->capture_time_us)) {
        remote_cursor_position_ = position->position;
        follow_remote_cursor(position->position, position->received);
    }
    if (shape && (!remote_cursor_shape_id_ || follows_shape(shape->id, *remote_cursor_shape_id_)) &&
        (!unconfirmed_cursor_shape_ || follows_shape(shape->id, unconfirmed_cursor_shape_->id))) {
        unconfirmed_cursor_shape_ = std::move(shape);
    }
    if (remote_cursor_position_ && unconfirmed_cursor_shape_) {
        const auto id = unconfirmed_cursor_shape_->id;
        if (remote_cursor_position_->shape_id == id && remote_cursor_position_->visible != 0) {
            const HCURSOR cursor = make_cursor(unconfirmed_cursor_shape_->image);
            unconfirmed_cursor_shape_.reset();
            if (cursor != nullptr) {
                remote_cursor_shape_id_ = id;
                replace_remote_cursor(cursor);
                return;
            }
        } else if (follows_shape(remote_cursor_position_->shape_id, id)) {
            unconfirmed_cursor_shape_.reset();
        }
    }
    update_cursor();
}

void PresentationThread::follow_remote_cursor(const osplay_cursor_position& position,
                                              std::chrono::steady_clock::time_point received) {
    const auto now = std::chrono::steady_clock::now();
    if (!follows_remote_cursor_.load() || !mouse_enabled_.load() || builtin_window_ != nullptr ||
        pressed_ != 0 || position.visible == 0 || position.stream_id >= visible_bottom_.size() ||
        position.x < 0 || position.x > UINT16_MAX || position.y < 0 ||
        position.y > visible_bottom_[position.stream_id].load() ||
        now - received > kRemoteCursorFreshness ||
        now - last_windows_activity_ < kLocalMousePriority) {
        return;
    }

    // Let queued hardware moves reach the viewer before moving the cursor in the other direction.
    // This also keeps at most one synthetic move pending.
    if ((HIWORD(GetQueueStatus(QS_MOUSEMOVE)) & QS_MOUSEMOVE) != 0 || system_mouse_button_down()) {
        return;
    }
    POINT current{};
    if (!GetCursorPos(&current) ||
        (!viewer_windows_.contains(GetForegroundWindow()) && !pointer_event(current))) {
        return;
    }
    const HWND target = window_for_stream(position.stream_id);
    RECT client{};
    if (target == nullptr || !IsWindowVisible(target) || !GetClientRect(target, &client) ||
        client.right <= client.left || client.bottom <= client.top) {
        return;
    }
    POINT point{client.left + client_coordinate(position.x, client.right - client.left),
                client.top + client_coordinate(position.y, client.bottom - client.top)};
    RECT clip{};
    if (!ClientToScreen(target, &point) || WindowFromPoint(point) != target ||
        !GetClipCursor(&clip) || !PtInRect(&clip, point) ||
        (current.x == point.x && current.y == point.y) ||
        applied_cursor_epoch_ != cursor_epoch_.load()) {
        return;
    }
    if (SetCursorPos(point.x, point.y)) {
        cursor_warp_ = CursorWarp{.point = point, .expires = now + kWarpMessageLifetime};
        pointer_ = pointer_event(point);
    }
}

void PresentationThread::refresh_cursor_epoch() {
    const auto epoch = cursor_epoch_.load();
    if (applied_cursor_epoch_ != epoch) {
        applied_cursor_epoch_ = epoch;
        unconfirmed_cursor_shape_.reset();
        remote_cursor_shape_id_.reset();
        remote_cursor_position_.reset();
        cursor_warp_.reset();
        replace_remote_cursor(nullptr);
    }
}

void PresentationThread::replace_remote_cursor(HCURSOR cursor) {
    const HCURSOR previous = std::exchange(remote_cursor_, cursor);
    update_cursor();
    if (previous != nullptr) {
        if (GetCursor() == previous) {
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        }
        DestroyCursor(previous);
    }
}

std::optional<osplay_mouse_event> PresentationThread::pointer_event() const {
    POINT point{};
    if (!GetCursorPos(&point)) {
        return std::nullopt;
    }
    return pointer_event(point);
}

std::optional<osplay_mouse_event> PresentationThread::pointer_event(POINT point) const {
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

HWND PresentationThread::window_for_stream(std::uint8_t stream_id) const {
    for (const auto& [window, stream] : viewer_windows_) {
        if (stream == stream_id) {
            return window;
        }
    }
    return nullptr;
}

std::array<HWND, OSPLAY_MAX_STREAMS> PresentationThread::windows_left_to_right() const {
    struct LocatedWindow {
        HWND window = nullptr;
        LONG left = 0;
        LONG top = 0;
    };
    std::array<LocatedWindow, OSPLAY_MAX_STREAMS> located{};
    std::size_t count = 0;
    for (const auto& [window, stream] : viewer_windows_) {
        static_cast<void>(stream);
        RECT frame{};
        if (count < located.size() && IsWindowVisible(window) && GetWindowRect(window, &frame)) {
            located[count++] = {.window = window, .left = frame.left, .top = frame.top};
        }
    }
    std::sort(located.begin(), located.begin() + static_cast<std::ptrdiff_t>(count),
              [](const auto& a, const auto& b) {
                  return a.left == b.left ? a.top < b.top : a.left < b.left;
              });
    std::array<HWND, OSPLAY_MAX_STREAMS> result{};
    for (std::size_t index = 0; index < count; ++index) {
        result[index] = located[index].window;
    }
    return result;
}

bool PresentationThread::enter_builtin(const osplay_mouse_event& position) {
    const HWND source = window_for_stream(position.stream_id);
    RECT frame{};
    if (source == nullptr || !GetWindowRect(source, &frame)) {
        return false;
    }
    const auto windows = windows_left_to_right();
    const auto end = std::find(windows.begin(), windows.end(), nullptr);
    const auto found = std::find(windows.begin(), end, source);
    if (found == end) {
        return false;
    }
    RECT current_clip{};
    const LONG left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const LONG top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const RECT desktop{left, top, left + GetSystemMetrics(SM_CXVIRTUALSCREEN),
                       top + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
    if (!GetClipCursor(&current_clip) || !EqualRect(&current_clip, &desktop)) {
        return false; // never take over another application's cursor confinement
    }
    if (GetForegroundWindow() != source) {
        SetForegroundWindow(source);
    }
    if (GetForegroundWindow() != source) {
        return false; // foreground raw input is restricted to this viewer
    }
    const RAWINPUTDEVICE mouse{kDesktopUsagePage, kMouseUsage, 0, source};
    if (!RegisterRawInputDevices(&mouse, 1, static_cast<UINT>(sizeof(mouse)))) {
        return false;
    }
    builtin_window_ = source;
    if (ClipCursor(&frame) == FALSE) {
        release_mouse();
        return false;
    }
    builtin_clip_ = frame;
    SetCapture(source);
    if (GetCapture() != source) {
        release_mouse();
        return false;
    }
    flush_motion();
    released_in_builtin_ = 0;
    const auto index = static_cast<std::uint32_t>(found - windows.begin());
    const auto count = static_cast<std::uint32_t>(end - windows.begin());
    auto entry = position;
    entry.stream_id = OSPLAY_BUILTIN_MOUSE_TARGET;
    entry.kind = OSPLAY_MOUSE_ENTER_BUILTIN;
    entry.x = static_cast<std::uint16_t>((index * kFullViewerHeight + position.x) / count);
    entry.y = 0;
    emit_mouse(entry);
    pointer_ = osplay_mouse_event{.stream_id = OSPLAY_BUILTIN_MOUSE_TARGET,
                                  .kind = OSPLAY_MOUSE_MOVE,
                                  .x = 0,
                                  .y = 0,
                                  .button = 0,
                                  .wheel_x = 0,
                                  .wheel_y = 0};
    update_cursor();
    return true;
}

void PresentationThread::leave_builtin(bool return_to_middle, bool preserve_buttons) {
    const HWND source = std::exchange(builtin_window_, nullptr);
    if (source == nullptr) {
        return;
    }
    pending_move_.reset();
    KillTimer(control_window_, kMouseMoveTimer);
    const RAWINPUTDEVICE mouse{kDesktopUsagePage, kMouseUsage, RIDEV_REMOVE, nullptr};
    RegisterRawInputDevices(&mouse, 1, static_cast<UINT>(sizeof(mouse)));
    if (const auto clip = std::exchange(builtin_clip_, std::nullopt)) {
        RECT current{};
        if (GetClipCursor(&current) && EqualRect(&current, &*clip)) {
            ClipCursor(nullptr);
        }
    }
    const unsigned releases = std::exchange(released_in_builtin_, 0);
    if (!preserve_buttons) {
        pressed_ = 0; // older Macs release held buttons at this point
    }
    if (pressed_ == 0 && viewer_windows_.contains(GetCapture())) {
        ReleaseCapture();
    }
    if (pressed_ != 0 && (GetCapture() != source || GetForegroundWindow() != source)) {
        builtin_capture_lost();
        return;
    }
    pointer_.reset();
    if (return_to_middle) {
        const auto windows = windows_left_to_right();
        const auto count = std::find(windows.begin(), windows.end(), nullptr) - windows.begin();
        if (count > 0) {
            const HWND middle = windows[static_cast<std::size_t>(count / 2)];
            RECT frame{};
            const auto stream = viewer_windows_.find(middle);
            if (stream != viewer_windows_.end() && stream->second < visible_bottom_.size() &&
                GetWindowRect(middle, &frame)) {
                const LONG height = frame.bottom - frame.top;
                const auto bottom = visible_bottom_[stream->second].load();
                const auto y = static_cast<LONG>(static_cast<std::int64_t>(height - 1) * bottom /
                                                 kFullViewerHeight);
                if (SetCursorPos(frame.left + (frame.right - frame.left) / 2,
                                 frame.top + std::max(0L, y - 3))) {
                    pointer_ = pointer_event();
                }
            }
        }
    }
    if (preserve_buttons && (pressed_ != 0 || releases != 0)) {
        if (!pointer_) {
            builtin_capture_lost();
            return;
        }
        emit_mouse(*pointer_);
        auto release = *pointer_;
        release.kind = OSPLAY_MOUSE_BUTTON_UP;
        // A release sent just before the exit can arrive after the host changed targets.
        // Reconcile released buttons on the shared display; duplicate releases are harmless.
        for (std::uint8_t button = 0; button < kMouseButtonCount; ++button) {
            if ((releases & ~pressed_ & (1U << button)) != 0) {
                release.button = button;
                emit_mouse(release);
            }
        }
    }
    update_cursor();
}

void PresentationThread::builtin_capture_lost() {
    release_mouse();
    mouse_enabled_.store(false);
    update_cursor();
    if (callbacks_.on_mouse_capture_lost) {
        callbacks_.on_mouse_capture_lost();
    }
}

void PresentationThread::raw_mouse_motion(HRAWINPUT handle) {
    if (!mouse_enabled_.load() || builtin_window_ == nullptr ||
        GetForegroundWindow() != builtin_window_) {
        return;
    }
    RAWINPUT input{};
    UINT size = static_cast<UINT>(sizeof(input));
    if (GetRawInputData(handle, RID_INPUT, &input, &size,
                        static_cast<UINT>(sizeof(RAWINPUTHEADER))) ==
            std::numeric_limits<UINT>::max() ||
        input.header.dwType != RIM_TYPEMOUSE ||
        (input.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) != 0) {
        return;
    }
    const LONG x = input.data.mouse.lLastX;
    const LONG y = input.data.mouse.lLastY;
    if (x != 0 || y != 0) {
        queue_motion({.stream_id = OSPLAY_BUILTIN_MOUSE_TARGET,
                      .kind = OSPLAY_MOUSE_MOVE,
                      .x = mouse_delta(x),
                      .y = mouse_delta(y),
                      .button = 0,
                      .wheel_x = 0,
                      .wheel_y = 0});
    }
}

void PresentationThread::queue_motion(osplay_mouse_event event) {
    if (pending_move_ && event.stream_id == OSPLAY_BUILTIN_MOUSE_TARGET &&
        pending_move_->stream_id == OSPLAY_BUILTIN_MOUSE_TARGET) {
        event.x = mouse_delta(static_cast<LONG>(std::bit_cast<std::int16_t>(pending_move_->x)) +
                              std::bit_cast<std::int16_t>(event.x));
        event.y = mouse_delta(static_cast<LONG>(std::bit_cast<std::int16_t>(pending_move_->y)) +
                              std::bit_cast<std::int16_t>(event.y));
    }
    pending_move_ = event;
    if (std::chrono::steady_clock::now() - last_move_ >= kMouseMoveInterval) {
        flush_motion();
    } else {
        SetTimer(control_window_, kMouseMoveTimer, static_cast<UINT>(kMouseMoveInterval.count()),
                 nullptr);
    }
}

void PresentationThread::emit_mouse(const osplay_mouse_event& event) {
    if (callbacks_.on_mouse) {
        callbacks_.on_mouse(event);
    }
}

void PresentationThread::flush_motion() {
    KillTimer(control_window_, kMouseMoveTimer);
    const auto pending = std::exchange(pending_move_, std::nullopt);
    if (pending && mouse_enabled_.load() &&
        (pending->stream_id == OSPLAY_BUILTIN_MOUSE_TARGET ? builtin_window_ != nullptr
                                                           : pointer_event().has_value())) {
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
    leave_builtin(false);
    if (viewer_windows_.contains(GetCapture())) {
        ReleaseCapture();
    }
}

void PresentationThread::update_cursor() {
    if (builtin_window_ != nullptr) {
        SetCursor(nullptr);
    } else if (pointer_event()) {
        const bool forwarding = mouse_enabled_.load();
        if (forwarding && !local_cursor_.load()) {
            SetCursor(nullptr); // the legacy Mac stream already contains the cursor
            return;
        }
        if (forwarding && remote_cursor_shapes_.load()) {
            const bool visible = applied_cursor_epoch_ == cursor_epoch_.load() &&
                                 remote_cursor_position_ && remote_cursor_position_->visible != 0;
            SetCursor(visible ? remote_cursor_ : nullptr);
            return;
        }
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
    }
}

bool PresentationThread::handle_mouse(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_CAPTURECHANGED || message == WM_CANCELMODE || message == WM_KILLFOCUS ||
        message == WM_MOUSELEAVE) {
        if (builtin_window_ == window && message != WM_MOUSELEAVE) {
            builtin_capture_lost();
        } else if (pressed_ != 0 && builtin_window_ == nullptr &&
                   (message != WM_MOUSELEAVE || !viewer_windows_.contains(GetCapture()))) {
            release_mouse();
        }
        return false;
    }
    const auto button = button_for(message, wparam);
    const bool is_wheel = message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL;
    if (!mouse_enabled_.load() || (!button && !is_wheel && message != WM_MOUSEMOVE)) {
        return false;
    }
    const bool builtin = builtin_window_ != nullptr;
    if (builtin && message == WM_MOUSEMOVE) {
        return true; // relative motion comes from foreground WM_INPUT
    }
    if (message == WM_MOUSEMOVE && cursor_warp_) {
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        const auto warp = std::exchange(cursor_warp_, std::nullopt);
        if (std::chrono::steady_clock::now() <= warp->expires && ClientToScreen(window, &point) &&
            point.x == warp->point.x && point.y == warp->point.y) {
            return true; // SetCursorPos moved the Windows cursor to the Mac's existing position.
        }
    }
    auto event = pointer_;
    if (!builtin) {
        if (button) {
            // Mouse messages can be queued while the real pointer moves. Click where the button
            // was pressed or released, rather than at whatever point GetCursorPos now reports.
            POINT clicked{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            event = ClientToScreen(window, &clicked) ? pointer_event(clicked) : std::nullopt;
        } else {
            event = pointer_event();
        }
    }
    if (!event) {
        release_mouse();
        return true;
    }
    last_windows_activity_ = std::chrono::steady_clock::now();
    if (message == WM_MOUSEMOVE) {
        const auto previous = std::exchange(pointer_, event);
        if (builtin_target_.load() && event->stream_id < visible_bottom_.size() && previous &&
            previous->stream_id == event->stream_id && previous->y < event->y &&
            event->y >= visible_bottom_[event->stream_id].load() && enter_builtin(*event)) {
            return true;
        }
        queue_motion(*event);
        return true;
    }
    pointer_ = event;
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
        // Keep capture on the original viewer until the last release. Transferring it between
        // viewers during a multi-button click generates a synchronous WM_CAPTURECHANGED.
        if (!viewer_windows_.contains(GetCapture())) {
            SetCapture(window);
        }
        if (!viewer_windows_.contains(GetCapture())) {
            TRACKMOUSEEVENT track{sizeof(TRACKMOUSEEVENT), TME_LEAVE, window, 0};
            TrackMouseEvent(&track);
        }
        event->kind = OSPLAY_MOUSE_BUTTON_DOWN;
    } else {
        if (builtin) {
            released_in_builtin_ |= 1U << *button;
        }
        pressed_ &= ~(1U << *button);
        event->kind = OSPLAY_MOUSE_BUTTON_UP;
    }
    emit_mouse(*event);
    if (pressed_ == 0 && !builtin && viewer_windows_.contains(GetCapture())) {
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
            self->refresh_cursor_epoch();
            self->update_cursor();
        }
        return 0;
    case kCursorUpdateMessage:
        if (self != nullptr) {
            self->apply_cursor_updates();
        }
        return 0;
    case kBuiltinExitMessage:
        if (self != nullptr) {
            self->leave_builtin(true, wparam != 0 && self->mouse_enabled_.load());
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
            self->leave_builtin(false);
            self->replace_remote_cursor(nullptr);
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
    if (message == WM_INPUT && self != nullptr) {
        if (self->builtin_window_ == window) {
            self->raw_mouse_motion(
                reinterpret_cast<HRAWINPUT>(lparam)); // NOLINT(performance-no-int-to-ptr)
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }
    if (message == WM_ERASEBKGND) {
        return 1;
    }
    if (message == WM_CLOSE) {
        return 0; // viewer windows are closed by the session, not by Alt+F4
    }
    if (self != nullptr && self->handle_mouse(window, message, wparam, lparam)) {
        return message == WM_XBUTTONDOWN || message == WM_XBUTTONUP ? TRUE : 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

} // namespace osplay::engine
