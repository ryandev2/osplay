#include "../audio/viewer_audio.hpp"
#include "../audio/wasapi_audio_output.hpp"
#include "../engine_tunables.hpp"
#include "../media/precision_timer_scope.hpp"
#include "../present/presentation_thread.hpp"
#include "../viewer/monitor_layout.hpp"
#include "../viewer/viewer_orchestrator.hpp"
#include "../viewer/windows_monitors.hpp"
#include "../viewer/windows_viewer_stream.hpp"
#include "engine_results.hpp"
#include "session_trust.hpp"
#include "system_random.hpp"

#include <osplay/engine.h>
#include <osplay/osplay.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace {

using osplay::engine::guarded;
using osplay::engine::OfferedMonitor;
using osplay::engine::system_random;
using osplay::engine::to_result;

/// Streams the Windows viewer shows at once: one per offered monitor (Phase 13b: every monitor).
constexpr std::uint8_t kMaxViewerStreams = OSPLAY_MAX_STREAMS;

/// The orchestrator's view of the core session; detached before the session is destroyed.
class CapiViewerPort final : public osplay::engine::ViewerCorePort {
public:
    void attach(osplay_session* session) {
        const std::scoped_lock lock(mutex_, mouse_mutex_);
        session_ = session;
    }
    osplay_session* detach() {
        const std::scoped_lock lock(mutex_, mouse_mutex_);
        return std::exchange(session_, nullptr);
    }
    void close() {
        const std::scoped_lock lock(mutex_);
        if (session_ != nullptr) {
            static_cast<void>(osplay_session_close(session_)); // fails only when already closing
        }
    }
    void close_for_sleep() {
        const std::scoped_lock lock(mutex_);
        if (session_ != nullptr) {
            static_cast<void>(osplay_session_close_for_sleep(session_)); // fails only when closing
        }
    }
    [[nodiscard]] osplay_result request_role_swap() {
        const std::scoped_lock lock(mutex_);
        return session_ == nullptr ? OSPLAY_ERROR_INVALID_STATE
                                   : osplay_session_request_role_swap(session_);
    }
    [[nodiscard]] osplay_result answer_role_swap(osplay_role_swap_answer answer) {
        const std::scoped_lock lock(mutex_);
        return session_ == nullptr ? OSPLAY_ERROR_INVALID_STATE
                                   : osplay_session_answer_role_swap(session_, answer);
    }
    /// The host's sound, for the audio output's thread; silence once the session is detached.
    void read_audio(std::span<float> out, std::uint8_t channels) {
        const std::scoped_lock lock(mutex_);
        if (session_ == nullptr ||
            osplay_session_read_audio(session_, out.data(), out.size() / channels, channels,
                                      nullptr) != OSPLAY_OK) {
            std::ranges::fill(out, 0.0F);
        }
    }
    [[nodiscard]] osplay_result confirm_pairing(std::uint8_t accepted) {
        const std::scoped_lock lock(mutex_);
        return session_ == nullptr ? OSPLAY_ERROR_INVALID_STATE
                                   : osplay_session_confirm_pairing(session_, accepted);
    }

    [[nodiscard]] osplay_result request_mouse_control(bool enabled) {
        const std::scoped_lock lock(mutex_);
        return session_ == nullptr ? OSPLAY_ERROR_INVALID_STATE
                                   : osplay_session_request_mouse_control(session_, enabled);
    }

    void send_mouse(const osplay_mouse_event& event) {
        // This path queues input without waiting for the engine or its presentation callbacks.
        const std::scoped_lock lock(mouse_mutex_);
        if (session_ != nullptr) {
            static_cast<void>(osplay_session_push_mouse_event(session_, &event));
        }
    }

    osplay_result request_keyframe(std::uint8_t stream_id) override {
        return call(osplay_session_request_keyframe, stream_id);
    }
    osplay_result pause_stream(std::uint8_t stream_id) override {
        return call(osplay_session_pause_stream, stream_id);
    }
    osplay_result resume_stream(std::uint8_t stream_id) override {
        return call(osplay_session_resume_stream, stream_id);
    }
    osplay_result stop_stream(std::uint8_t stream_id) override {
        return call(osplay_session_stop_stream, stream_id);
    }

private:
    osplay_result call(osplay_result (*function)(osplay_session*, std::uint8_t),
                       std::uint8_t stream_id) {
        const std::scoped_lock lock(mutex_);
        return session_ == nullptr ? OSPLAY_ERROR_INVALID_STATE : function(session_, stream_id);
    }

    std::mutex mutex_;
    std::mutex mouse_mutex_;
    osplay_session* session_ = nullptr;
};

/// What this viewer announces beyond decoding.
std::uint8_t capability_flags(const osplay_engine_viewer_config& config) {
    unsigned flags = OSPLAY_CAPABILITY_LOCAL_MOUSE_CURSOR | OSPLAY_CAPABILITY_BUILTIN_MOUSE_TARGET |
                     OSPLAY_CAPABILITY_RENDERS_CURSOR | OSPLAY_CAPABILITY_MOUSE_CURSOR_POSITION;
    if (config.plays_sound != 0) {
        flags |= OSPLAY_CAPABILITY_PLAYS_AUDIO;
    }
    return static_cast<std::uint8_t>(flags);
}

std::vector<OfferedMonitor> offered_monitors() {
    return osplay::engine::offer_monitors(osplay::engine::active_physical_monitors());
}

} // namespace

struct osplay_engine_viewer final : private osplay::engine::ViewerObserver,
                                    private osplay::engine::AudioSource {
    explicit osplay_engine_viewer(const osplay_engine_viewer_callbacks& shell_callbacks)
        : callbacks(shell_callbacks),
          audio_outputs([this](osplay_log_level level, const std::string& message) {
              if (callbacks.on_log != nullptr) {
                  callbacks.on_log(callbacks.context, level, message.c_str());
              }
          }),
          audio(audio_outputs, *this) {}
    ~osplay_engine_viewer() override = default;
    osplay_engine_viewer(const osplay_engine_viewer&) = delete;
    osplay_engine_viewer& operator=(const osplay_engine_viewer&) = delete;
    osplay_engine_viewer(osplay_engine_viewer&&) = delete;
    osplay_engine_viewer& operator=(osplay_engine_viewer&&) = delete;

    osplay_engine_viewer_callbacks callbacks;
    /// The session's tick sends NACKs and drops late frames; at 15.6 ms it does neither in time.
    osplay::engine::PrecisionTimerScope timer;
    std::vector<OfferedMonitor> offered;
    std::unique_ptr<osplay::engine::PresentationThread> presentation;
    std::unique_ptr<osplay::engine::WindowsViewerStreamFactory> streams;
    CapiViewerPort port;
    std::unique_ptr<osplay::engine::ViewerOrchestrator> orchestrator;
    osplay_session* session = nullptr;
    osplay::engine::SessionTrust trust; ///< answers trust when started with the stored identity
    std::optional<osplay::engine::PublicKey> expected_peer; ///< set before starting the core
    /// The host's sound (AUD-04): opened by AudioConfig, read from the core on WASAPI's thread.
    osplay::engine::WasapiAudioOutputs audio_outputs;
    osplay::engine::ViewerAudio audio;
    std::atomic<bool> muted{false};           ///< the live mute: read, then silence
    std::atomic<bool> streaming{false};       ///< follows the core state, including pause/resume
    std::atomic<bool> mouse_requested{false}; ///< this PC explicitly opted into pointer forwarding
    std::uint8_t peer_protocol_minor = 0;    ///< written and read on the core's callback thread

    /// Guards `active`: the UI thread reaches the orchestrator only while it exists.
    std::mutex active_mutex;
    osplay::engine::ViewerOrchestrator* active = nullptr;

    template <typename Action>
    void with_orchestrator(const Action& action) {
        const std::scoped_lock lock(active_mutex);
        if (active != nullptr) {
            action(*active);
        }
    }

    osplay::engine::ViewerObserver& observer() { return *this; }

    /// Tells the shell the host sends sound now, or stopped.
    void sound_changed(bool playing) const {
        if (callbacks.on_sound != nullptr) {
            callbacks.on_sound(callbacks.context, playing ? 1 : 0);
        }
    }

    void mouse_state(std::uint8_t state, osplay_engine_result reason = OSPLAY_ENGINE_OK) const {
        if (callbacks.on_mouse_control != nullptr) {
            callbacks.on_mouse_control(callbacks.context, state, reason);
        }
    }

    void mouse_control_changed(bool granted) {
        if (!granted) {
            mouse_requested.store(false);
        }
        const bool active_mouse = granted && mouse_requested.load();
        const bool local_cursor = active_mouse && osplay_session_uses_local_mouse_cursor(session);
        const bool remote_cursor_shapes =
            local_cursor && osplay_session_uses_mouse_cursor_shapes(session);
        const bool remote_cursor_position =
            remote_cursor_shapes && osplay_session_uses_mouse_cursor_position(session);
        const bool builtin = active_mouse && osplay_session_allows_builtin_mouse_target(session);
        osplay::engine::PresentationThread::MouseBottoms bottom{};
        if (builtin) {
            for (std::size_t stream = 0; stream < bottom.size(); ++stream) {
                bottom[stream] = osplay_session_mouse_target_visible_bottom(
                    session, static_cast<std::uint8_t>(stream));
            }
        }
        presentation->set_mouse_control(active_mouse, local_cursor, builtin, bottom,
                                        remote_cursor_shapes, remote_cursor_position);
        mouse_state(active_mouse ? 2 : 0);
    }

    void mouse_shortcut() const {
        if (callbacks.on_mouse_shortcut != nullptr) {
            callbacks.on_mouse_shortcut(callbacks.context);
        }
    }

    void disable_local_mouse_control() {
        if (mouse_requested.exchange(false)) {
            presentation->set_mouse_control(false);
            mouse_state(0);
        }
    }

    void mouse_capture_lost() {
        disable_local_mouse_control();
        if (callbacks.on_mouse_capture_lost != nullptr) {
            callbacks.on_mouse_capture_lost(callbacks.context);
        }
    }

    void cancel_mouse_control() {
        disable_local_mouse_control();
        static_cast<void>(port.request_mouse_control(false));
    }

    osplay_engine_result toggle_mouse_control() {
        if (mouse_requested.load()) {
            cancel_mouse_control();
            return OSPLAY_ENGINE_OK;
        }
        if (!streaming.load()) {
            mouse_state(0, OSPLAY_ENGINE_ERROR_MOUSE_STREAM_NOT_READY);
            return OSPLAY_ENGINE_ERROR_MOUSE_STREAM_NOT_READY;
        }
        bool expected = false;
        if (!mouse_requested.compare_exchange_strong(expected, true)) {
            cancel_mouse_control();
            return OSPLAY_ENGINE_OK;
        }
        mouse_state(1);
        const osplay_result requested = port.request_mouse_control(true);
        if (requested == OSPLAY_OK) {
            return OSPLAY_ENGINE_OK;
        }
        mouse_requested.store(false);
        auto result = OSPLAY_ENGINE_ERROR_SESSION_FAILED;
        if (requested == OSPLAY_ERROR_UNSUPPORTED_VERSION) {
            result = OSPLAY_ENGINE_ERROR_PEER_TOO_OLD;
        } else if (requested == OSPLAY_ERROR_INVALID_STATE ||
                   requested == OSPLAY_ERROR_CONNECTION_CLOSED) {
            result = OSPLAY_ENGINE_ERROR_MOUSE_STREAM_NOT_READY;
        }
        mouse_state(0, result);
        return result;
    }

private:
    void read(std::span<float> out, std::uint8_t channels) override {
        port.read_audio(out, channels);
        if (muted.load()) {
            std::ranges::fill(out, 0.0F);
        }
    }
    void on_visibility(bool visible) override {
        if (!visible) {
            // Stop forwarding immediately, then let the shell cancel with the peer asynchronously.
            disable_local_mouse_control();
        }
        presentation->set_display_required(visible);
        if (callbacks.on_visibility != nullptr) {
            callbacks.on_visibility(callbacks.context, visible ? 1 : 0);
        }
    }
    void on_stream_failed(std::uint8_t stream_id, osplay::engine::PipelineError error) override {
        if (callbacks.on_stream_failed != nullptr) {
            callbacks.on_stream_failed(callbacks.context, stream_id, to_result(error));
        }
    }
};

namespace {

osplay_engine_viewer* viewer_of(void* context) {
    return static_cast<osplay_engine_viewer*>(context);
}

osplay_session_callbacks core_callbacks(osplay_engine_viewer* viewer) {
    osplay_session_callbacks callbacks{};
    callbacks.context = viewer;
    callbacks.on_state = [](void* context, osplay_session_state state, osplay_result reason) {
        auto* self = viewer_of(context);
        self->streaming.store(state == OSPLAY_SESSION_STREAMING);
        if (state == OSPLAY_SESSION_CLOSED) {
            self->mouse_control_changed(false);
            self->orchestrator->on_session_closed();
            self->audio.stop(); // the speakers are released with the session
        }
        self->callbacks.on_state(self->callbacks.context, state, reason);
    };
    callbacks.on_peer = [](void* context, const osplay_peer_info* peer) {
        auto* self = viewer_of(context);
        self->peer_protocol_minor = peer->protocol_minor;
        self->trust.introduced(peer->device_name);
        if (self->callbacks.on_peer != nullptr) {
            self->callbacks.on_peer(self->callbacks.context, peer->platform, peer->device_name);
        }
    };
    callbacks.on_trust_query = [](void* context, const uint8_t* key) {
        auto* self = viewer_of(context);
        if (self->expected_peer) {
            // Discovery is an address hint. Authenticate the chosen key and re-check that
            // it is still paired, without opening a pairing prompt for any other computer.
            return std::ranges::equal(*self->expected_peer, std::span(key, OSPLAY_KEY_SIZE)) &&
                           self->trust.trust(key) == OSPLAY_TRUST_TRUSTED
                       ? OSPLAY_TRUST_TRUSTED
                       : OSPLAY_TRUST_BLOCKED;
        }
        return self->trust.stored() ? self->trust.trust(key)
                                    : self->callbacks.on_trust_query(self->callbacks.context, key);
    };
    callbacks.on_pairing_code = [](void* context, uint32_t code, const uint8_t* key) {
        auto* self = viewer_of(context);
        if (self->callbacks.on_pairing_code != nullptr) {
            self->callbacks.on_pairing_code(self->callbacks.context, code, key);
        }
    };
    callbacks.on_paired = [](void* context, const uint8_t* key) {
        auto* self = viewer_of(context);
        if (self->trust.stored()) {
            self->trust.paired(key);
            osplay::engine::SessionTrust::paired_stored(key);
        }
        if (self->callbacks.on_paired != nullptr) {
            self->callbacks.on_paired(self->callbacks.context, key);
        }
    };
    callbacks.on_stream_config = [](void* context, const osplay_stream_config* config) {
        viewer_of(context)->orchestrator->on_stream_config(*config);
    };
    callbacks.on_access_unit = [](void* context, const osplay_access_unit* unit) {
        viewer_of(context)->orchestrator->on_access_unit(*unit);
    };
    callbacks.on_stream_stopped = [](void* context, uint8_t stream_id) {
        viewer_of(context)->orchestrator->on_stream_stopped(stream_id);
    };
    callbacks.on_cursor_shape = [](void* context, const osplay_cursor_shape* shape) {
        viewer_of(context)->presentation->set_remote_cursor_shape(*shape);
    };
    callbacks.on_cursor_position = [](void* context, const osplay_cursor_position* position) {
        viewer_of(context)->presentation->set_remote_cursor_position(*position);
    };
    callbacks.on_audio_config = [](void* context, const osplay_audio_config* config) {
        auto* self = viewer_of(context);
        if (!self->audio.configure(*config) && self->callbacks.on_log != nullptr) {
            self->callbacks.on_log(self->callbacks.context, OSPLAY_LOG_WARNING,
                                   "Audio output could not be opened; the sound stays off");
        }
        self->sound_changed(true);
    };
    callbacks.on_audio_stopped = [](void* context) {
        auto* self = viewer_of(context);
        self->audio.stop();
        self->sound_changed(false);
    };
    callbacks.on_stats = [](void* context, const osplay_session_stats* stats) {
        auto* self = viewer_of(context);
        if (self->callbacks.on_stats != nullptr) {
            self->callbacks.on_stats(self->callbacks.context, stats);
        }
    };
    callbacks.on_mouse_control_changed = [](void* context, bool enabled) {
        viewer_of(context)->mouse_control_changed(enabled);
    };
    callbacks.on_mouse_builtin_exit = [](void* context) {
        auto* self = viewer_of(context);
        self->presentation->leave_builtin_from_mac(
            self->peer_protocol_minor >= OSPLAY_MOUSE_DRAG_HANDOFF_PROTOCOL_MINOR);
    };
    callbacks.on_role_swap_request = [](void* context, const uint8_t* key) {
        auto* self = viewer_of(context);
        if (self->callbacks.on_role_swap_request != nullptr) {
            const osplay::engine::PeerDeviceId peer(key);
            self->callbacks.on_role_swap_request(self->callbacks.context, peer.bytes.data());
        }
    };
    callbacks.on_role_swap_answer = [](void* context, osplay_role_swap_answer answer,
                                       const uint8_t* key) {
        auto* self = viewer_of(context);
        if (self->callbacks.on_role_swap_answer != nullptr) {
            const osplay::engine::PeerDeviceId peer(key);
            self->callbacks.on_role_swap_answer(self->callbacks.context, answer, peer.bytes.data());
        }
    };
    callbacks.on_log = [](void* context, osplay_log_level level, const char* message) {
        auto* self = viewer_of(context);
        if (self->callbacks.on_log != nullptr) {
            self->callbacks.on_log(self->callbacks.context, level, message);
        }
    };
    return callbacks;
}

/// The shell's hotkey, or the default when it set none.
osplay::engine::PresentationThread::Hotkey hotkey_of(const osplay_engine_viewer_config& config) {
    if (config.hotkey_key == 0) {
        return {.modifiers = osplay::engine::kViewerHotkeyModifiers,
                .key = osplay::engine::kViewerHotkeyKey};
    }
    return {.modifiers = config.hotkey_modifiers, .key = config.hotkey_key};
}

/// The requested monitors that are attached, or all of them when none were named.
std::vector<OfferedMonitor> select_monitors(const osplay_engine_viewer_config& config) {
    std::vector<OfferedMonitor> all = offered_monitors();
    if (config.monitor_ids == nullptr) {
        return all;
    }
    const std::span requested(config.monitor_ids, config.monitor_id_count);
    std::erase_if(all, [&](const OfferedMonitor& monitor) {
        return std::ranges::find(requested, monitor.monitor.id) == requested.end();
    });
    return all;
}

} // namespace

extern "C" {

osplay_engine_result osplay_engine_list_monitors(osplay_engine_monitor* out_monitors,
                                                 size_t capacity, size_t* out_count) {
    return guarded([&] {
        if (out_monitors == nullptr || out_count == nullptr || capacity < OSPLAY_MAX_MONITORS) {
            return OSPLAY_ENGINE_ERROR_INVALID_ARGUMENT;
        }
        const auto monitors = offered_monitors();
        const std::span out(out_monitors, capacity);
        for (std::size_t i = 0; i < monitors.size(); ++i) {
            const OfferedMonitor& source = monitors[i];
            const osplay_monitor& d = source.monitor.description;
            osplay_engine_monitor& target = out[i];
            target = osplay_engine_monitor{};
            target.monitor_id = d.monitor_id;
            target.width_px = d.width_px;
            target.height_px = d.height_px;
            target.refresh_millihertz = d.refresh_millihertz;
            target.physical_width_mm = d.physical_width_mm;
            target.physical_height_mm = d.physical_height_mm;
            target.scale_percent = d.scale_percent;
            target.left = source.monitor.rect.left;
            target.top = source.monitor.rect.top;
            target.right = source.monitor.rect.right;
            target.bottom = source.monitor.rect.bottom;
            // At most 64 bytes, so the NUL always fits.
            std::memcpy(static_cast<char*>(target.name_utf8), source.name.data(),
                        std::min(source.name.size(), sizeof(target.name_utf8) - 1));
        }
        *out_count = monitors.size();
        return OSPLAY_ENGINE_OK;
    });
}

static osplay_engine_result start_viewer(const osplay_engine_viewer_config* config,
                                        const osplay_engine_viewer_callbacks* callbacks,
                                        const uint8_t* public_key, osplay_engine_viewer** out_viewer) {
    return guarded([&] {
        if (out_viewer == nullptr) {
            return OSPLAY_ENGINE_ERROR_INVALID_ARGUMENT;
        }
        *out_viewer = nullptr;
        if (config == nullptr || config->device_name_utf8 == nullptr ||
            config->host_utf8 == nullptr || config->port == 0 ||
            (config->monitor_ids == nullptr && config->monitor_id_count != 0) ||
            callbacks == nullptr || callbacks->on_state == nullptr ||
            (config->secret_key != nullptr &&
             (callbacks->on_trust_query == nullptr || public_key != nullptr))) {
            return OSPLAY_ENGINE_ERROR_INVALID_ARGUMENT;
        }
        auto viewer = std::make_unique<osplay_engine_viewer>(*callbacks);
        if (public_key != nullptr) {
            auto& peer = viewer->expected_peer.emplace();
            std::copy_n(public_key, peer.size(), peer.begin());
        }
        osplay::engine::KeyStoreError store_failure{};
        auto secret = viewer->trust.secret_for(config->secret_key, store_failure);
        if (!secret) {
            return to_result(store_failure);
        }
        // Revoking or removing the peer ends the session (non-blocking Bye).
        viewer->trust.set_end_session([self = viewer.get()] { self->port.close(); });
        viewer->offered = select_monitors(*config);
        if (viewer->offered.empty()) {
            return OSPLAY_ENGINE_ERROR_MONITOR_NOT_FOUND;
        }
        osplay_engine_viewer* self = viewer.get();
        viewer->presentation = std::make_unique<osplay::engine::PresentationThread>(
            osplay::engine::PresentationThread::Callbacks{
                .on_hotkey =
                    [self] {
                        self->with_orchestrator(
                            [](osplay::engine::ViewerOrchestrator& o) { o.toggle_visibility(); });
                    },
                .on_display_change =
                    [self] {
                        const auto active = osplay::engine::active_physical_monitors();
                        if (osplay::engine::mode_changed(self->offered, active)) {
                            // The host made its displays for the old mode: start over.
                            if (self->callbacks.on_monitors_changed != nullptr) {
                                self->callbacks.on_monitors_changed(self->callbacks.context);
                            }
                            self->port.close();
                            return;
                        }
                        const auto attached = osplay::engine::still_attached(self->offered, active);
                        self->with_orchestrator([&](osplay::engine::ViewerOrchestrator& o) {
                            o.on_monitors_changed(attached);
                        });
                    },
                .on_mouse_hotkey = [self] { self->mouse_shortcut(); },
                .on_mouse_capture_lost = [self] { self->mouse_capture_lost(); },
                .on_mouse =
                    [self](const osplay_mouse_event& event) { self->port.send_mouse(event); },
            },
            hotkey_of(*config));
        viewer->streams =
            std::make_unique<osplay::engine::WindowsViewerStreamFactory>(*viewer->presentation);
        std::vector<osplay::engine::ViewerMonitor> monitors;
        std::vector<osplay_monitor> descriptions;
        for (const OfferedMonitor& monitor : viewer->offered) {
            monitors.push_back(monitor.monitor);
            osplay_monitor description = monitor.monitor.description;
            description.name = monitor.name.c_str();
            descriptions.push_back(description);
        }
        viewer->orchestrator = std::make_unique<osplay::engine::ViewerOrchestrator>(
            viewer->port, *viewer->streams, viewer->observer(), std::move(monitors));
        {
            const std::scoped_lock lock(viewer->active_mutex);
            viewer->active = viewer->orchestrator.get();
        }
        viewer->presentation->set_display_required(true);

        const osplay_session_config session_config{
            .platform = OSPLAY_PLATFORM_WINDOWS,
            .device_name = config->device_name_utf8,
            .capabilities = {.codecs = OSPLAY_CODEC_H264_ANNEX_B,
                             .max_streams = static_cast<std::uint8_t>(
                                 std::min<std::size_t>(descriptions.size(), kMaxViewerStreams)),
                             .flags = capability_flags(*config),
                             .max_width = 7680,
                             .max_height = 4320,
                             .max_refresh_hz = 240},
            .monitors = descriptions.data(),
            .monitor_count = descriptions.size(),
            .control_port = 0,
        };
        const osplay_random_source random{.fill = system_random, .context = nullptr};
        const osplay_session_callbacks session_callbacks = core_callbacks(viewer.get());
        osplay_session* session = nullptr;
        const osplay_result created = osplay_viewer_session_create(
            &session_config, secret->data(), &random, &session_callbacks, config->host_utf8,
            config->port, &session);
        SecureZeroMemory(secret->data(), secret->size());
        if (created != OSPLAY_OK) {
            osplay_engine_viewer_destroy(viewer.release());
            return created == OSPLAY_ERROR_INVALID_ARGUMENT ? OSPLAY_ENGINE_ERROR_INVALID_ARGUMENT
                                                            : OSPLAY_ENGINE_ERROR_SESSION_FAILED;
        }
        viewer->session = session;
        viewer->port.attach(session);
        *out_viewer = viewer.release(); // ownership passes to the caller until _destroy
        return OSPLAY_ENGINE_OK;
    });
}

osplay_engine_result osplay_engine_viewer_start(const osplay_engine_viewer_config* config,
                                                const osplay_engine_viewer_callbacks* callbacks,
                                                osplay_engine_viewer** out_viewer) {
    return start_viewer(config, callbacks, nullptr, out_viewer);
}

osplay_engine_result osplay_engine_viewer_start_paired(
    const osplay_engine_viewer_config* config, const osplay_engine_viewer_callbacks* callbacks,
    const uint8_t* public_key, osplay_engine_viewer** out_viewer) {
    if (public_key == nullptr) {
        if (out_viewer != nullptr) {
            *out_viewer = nullptr;
        }
        return OSPLAY_ENGINE_ERROR_INVALID_ARGUMENT;
    }
    return start_viewer(config, callbacks, public_key, out_viewer);
}

osplay_engine_result osplay_engine_viewer_hotkey_registered(osplay_engine_viewer* viewer,
                                                            uint8_t* out_registered) {
    return guarded([&] {
        if (viewer == nullptr || out_registered == nullptr) {
            return OSPLAY_ENGINE_ERROR_INVALID_ARGUMENT;
        }
        *out_registered = viewer->presentation->hotkey_registered() ? 1 : 0;
        return OSPLAY_ENGINE_OK;
    });
}

osplay_engine_result osplay_engine_viewer_confirm_pairing(osplay_engine_viewer* viewer,
                                                          uint8_t accepted) {
    return guarded([&] {
        if (viewer == nullptr || accepted > 1) {
            return OSPLAY_ENGINE_ERROR_INVALID_ARGUMENT;
        }
        return viewer->port.confirm_pairing(accepted) == OSPLAY_OK
                   ? OSPLAY_ENGINE_OK
                   : OSPLAY_ENGINE_ERROR_SESSION_FAILED;
    });
}

osplay_engine_result osplay_engine_viewer_set_visible(osplay_engine_viewer* viewer,
                                                      uint8_t visible) {
    return guarded([&] {
        if (viewer == nullptr || visible > 1) {
            return OSPLAY_ENGINE_ERROR_INVALID_ARGUMENT;
        }
        viewer->orchestrator->set_visible(visible == 1);
        return OSPLAY_ENGINE_OK;
    });
}

osplay_engine_result osplay_engine_viewer_toggle_mouse_control(osplay_engine_viewer* viewer) {
    return guarded([&] {
        return viewer == nullptr ? OSPLAY_ENGINE_ERROR_INVALID_ARGUMENT
                                 : viewer->toggle_mouse_control();
    });
}

osplay_engine_result osplay_engine_viewer_cancel_mouse_control(osplay_engine_viewer* viewer) {
    return guarded([&] {
        if (viewer == nullptr) {
            return OSPLAY_ENGINE_ERROR_INVALID_ARGUMENT;
        }
        viewer->cancel_mouse_control();
        return OSPLAY_ENGINE_OK;
    });
}

osplay_engine_result osplay_engine_viewer_set_muted(osplay_engine_viewer* viewer, uint8_t muted) {
    return guarded([&] {
        if (viewer == nullptr || muted > 1) {
            return OSPLAY_ENGINE_ERROR_INVALID_ARGUMENT;
        }
        viewer->muted.store(muted == 1);
        return OSPLAY_ENGINE_OK;
    });
}

osplay_engine_result osplay_engine_viewer_stream_stats(osplay_engine_viewer* viewer,
                                                       osplay_engine_stream_figures* out_stats,
                                                       size_t capacity, size_t* out_count) {
    return guarded([&] {
        if (viewer == nullptr || out_stats == nullptr || out_count == nullptr ||
            capacity < OSPLAY_MAX_STREAMS) {
            return OSPLAY_ENGINE_ERROR_INVALID_ARGUMENT;
        }
        const std::span out(out_stats, capacity);
        std::size_t count = 0;
        for (const auto& [stream_id, stats] : viewer->orchestrator->stats()) {
            if (count == out.size()) {
                break;
            }
            out[count++] = {.stream_id = stream_id,
                            .frames_presented = stats.frames_presented,
                            .decode_errors = stats.decode_errors};
        }
        *out_count = count;
        return OSPLAY_ENGINE_OK;
    });
}

osplay_engine_result osplay_engine_viewer_set_overlay(osplay_engine_viewer* viewer,
                                                      uint8_t stream_id, const char* text_utf8) {
    return guarded([&] {
        if (viewer == nullptr) {
            return OSPLAY_ENGINE_ERROR_INVALID_ARGUMENT;
        }
        std::string text = text_utf8 == nullptr ? std::string() : std::string(text_utf8);
        if (text.size() > osplay::engine::kOverlayTextLimit) {
            return OSPLAY_ENGINE_ERROR_INVALID_ARGUMENT;
        }
        viewer->orchestrator->set_overlay(stream_id, std::move(text));
        return OSPLAY_ENGINE_OK;
    });
}

osplay_engine_result osplay_engine_viewer_request_role_swap(osplay_engine_viewer* viewer) {
    return guarded([&] {
        if (viewer == nullptr) {
            return OSPLAY_ENGINE_ERROR_INVALID_ARGUMENT;
        }
        return osplay::engine::role_swap_result(viewer->port.request_role_swap());
    });
}

osplay_engine_result osplay_engine_viewer_answer_role_swap(osplay_engine_viewer* viewer,
                                                           osplay_role_swap_answer answer) {
    return guarded([&] {
        if (viewer == nullptr) {
            return OSPLAY_ENGINE_ERROR_INVALID_ARGUMENT;
        }
        return osplay::engine::role_swap_result(viewer->port.answer_role_swap(answer));
    });
}

osplay_engine_result osplay_engine_viewer_stop(osplay_engine_viewer* viewer) {
    return guarded([&] {
        if (viewer == nullptr) {
            return OSPLAY_ENGINE_ERROR_INVALID_ARGUMENT;
        }
        viewer->port.close();
        return OSPLAY_ENGINE_OK;
    });
}

osplay_engine_result osplay_engine_viewer_suspend(osplay_engine_viewer* viewer) {
    return guarded([&] {
        if (viewer == nullptr) {
            return OSPLAY_ENGINE_ERROR_INVALID_ARGUMENT;
        }
        viewer->port.close_for_sleep();
        return OSPLAY_ENGINE_OK;
    });
}

void osplay_engine_viewer_destroy(osplay_engine_viewer* viewer) {
    // Taking ownership back from the caller.
    const std::unique_ptr<osplay_engine_viewer> owned(viewer);
    if (!owned) {
        return;
    }
    static_cast<void>(guarded([&] {
        // Order matters: no core callbacks into a dead orchestrator, no UI events into it either,
        // and the windows close on the UI thread before it stops.
        // The audio thread reads through the port: it stops first, and a late AudioConfig from the
        // I/O thread opens nothing.
        osplay_session* session = owned->port.detach();
        owned->audio.shutdown();
        osplay_session_destroy(session); // joins the core's I/O thread
        {
            const std::scoped_lock lock(owned->active_mutex);
            owned->active = nullptr;
        }
        owned->orchestrator.reset(); // closes every stream and its window
        owned->streams.reset();
        owned->presentation.reset();
        return OSPLAY_ENGINE_OK;
    }));
}

} // extern "C"
