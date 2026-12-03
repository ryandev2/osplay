#include "capi/random_source.hpp"
#include "crypto/noise.hpp"
#include "protocol/constants.hpp"
#include "protocol/control_messages.hpp"
#include "protocol/text.hpp"
#include "session/session_config.hpp"
#include "session/session_engine.hpp"
#include "transport/asio_session.hpp"
#include "transport/byte_pipe.hpp"

#include <osplay/osplay.h>

#include <algorithm>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace {

namespace protocol = osplay::protocol;
namespace session = osplay::session;
using osplay::Error;

static_assert(OSPLAY_MAX_STRING_BYTES == protocol::kMaxStringBytes);
static_assert(OSPLAY_MAX_MONITORS == protocol::kMaxMonitors);
static_assert(OSPLAY_MAX_STREAMS == protocol::kMaxStreams);
static_assert(OSPLAY_CODEC_H264_ANNEX_B == protocol::kCodecH264AnnexB);
static_assert(OSPLAY_CAPABILITY_PLAYS_AUDIO == protocol::kCapabilityPlaysAudio);
static_assert(OSPLAY_CAPABILITY_SENDS_CURSOR == protocol::kCapabilitySendsCursor);
static_assert(OSPLAY_CAPABILITY_RENDERS_CURSOR == protocol::kCapabilityRendersCursor);
static_assert(OSPLAY_CAPABILITY_MOUSE_CONTROL == protocol::kCapabilityMouseControl);
static_assert(OSPLAY_CAPABILITY_LOCAL_MOUSE_CURSOR == protocol::kCapabilityLocalMouseCursor);
static_assert(OSPLAY_CAPABILITY_MOUSE_CURSOR_POSITION == protocol::kCapabilityMouseCursorPosition);
static_assert(OSPLAY_CAPABILITY_BUILTIN_MOUSE_TARGET == protocol::kCapabilityBuiltinMouseTarget);
static_assert(OSPLAY_BUILTIN_MOUSE_TARGET == protocol::kBuiltinMouseTarget);
static_assert(OSPLAY_MAX_RELATIVE_MOUSE_DELTA == protocol::kMaxRelativeMouseDelta);
static_assert(OSPLAY_MOUSE_ENTER_BUILTIN ==
              static_cast<int>(protocol::MouseEventKind::EnterBuiltin));
static_assert(OSPLAY_MOUSE_MOVE == static_cast<int>(protocol::MouseEventKind::Move));
static_assert(OSPLAY_MOUSE_BUTTON_DOWN == static_cast<int>(protocol::MouseEventKind::ButtonDown));
static_assert(OSPLAY_MOUSE_BUTTON_UP == static_cast<int>(protocol::MouseEventKind::ButtonUp));
static_assert(OSPLAY_MOUSE_SCROLL == static_cast<int>(protocol::MouseEventKind::Scroll));
static_assert(OSPLAY_AUDIO_SAMPLE_RATE == protocol::kAudioSampleRate);
static_assert(OSPLAY_PLATFORM_MACOS == static_cast<int>(protocol::Platform::MacOS) &&
              OSPLAY_PLATFORM_WINDOWS == static_cast<int>(protocol::Platform::Windows) &&
              OSPLAY_PLATFORM_IPADOS == static_cast<int>(protocol::Platform::IPadOS) &&
              OSPLAY_PLATFORM_ANDROID == static_cast<int>(protocol::Platform::Android));
static_assert(static_cast<int>(OSPLAY_SESSION_CLOSED) ==
              static_cast<int>(session::SessionState::Closed));
static_assert(static_cast<int>(OSPLAY_LOG_ERROR) == static_cast<int>(session::LogLevel::Error));
static_assert(static_cast<int>(OSPLAY_ROLE_SWAP_ACCEPTED) ==
              static_cast<int>(session::RoleSwapAnswer::Accepted));
static_assert(static_cast<int>(OSPLAY_ROLE_SWAP_CANNOT_HOST) ==
              static_cast<int>(session::RoleSwapAnswer::CannotHost));
static_assert(static_cast<int>(OSPLAY_ROLE_SWAP_BUSY) ==
              static_cast<int>(session::RoleSwapAnswer::Busy));
static_assert(static_cast<int>(OSPLAY_ROLE_SWAP_NO_ANSWER) ==
              static_cast<int>(session::RoleSwapAnswer::NoAnswer));

osplay_result to_result(Error error) {
    return static_cast<osplay_result>(error);
}

protocol::AudioConfig audio_config_from(const osplay_audio_config& config) {
    return {.codec = protocol::AudioCodec::Opus,
            .channels = config.channels,
            .frame_duration_us = config.frame_duration_us,
            .sample_rate_hz = config.sample_rate_hz,
            .bitrate_kbps = config.bitrate_kbps};
}

osplay_audio_config audio_config_to(const protocol::AudioConfig& config) {
    return {.sample_rate_hz = config.sample_rate_hz,
            .channels = config.channels,
            .frame_duration_us = config.frame_duration_us,
            .bitrate_kbps = config.bitrate_kbps};
}

/// Copies a NUL-terminated string if it is valid protocol text.
std::optional<std::string> text_from(const char* text) {
    if (text == nullptr) {
        return std::nullopt;
    }
    std::size_t length = 0;
    while (length <= protocol::kMaxStringBytes && text[length] != '\0') {
        ++length;
    }
    std::string value(text, length);
    const std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(value.data()),
                                              value.size());
    if (value.size() > protocol::kMaxStringBytes || !protocol::is_valid_text(bytes)) {
        return std::nullopt;
    }
    return value;
}

std::optional<protocol::Platform> platform_from(osplay_platform platform) {
    switch (platform) {
    case OSPLAY_PLATFORM_MACOS:
        return protocol::Platform::MacOS;
    case OSPLAY_PLATFORM_WINDOWS:
        return protocol::Platform::Windows;
    case OSPLAY_PLATFORM_IPADOS:
        return protocol::Platform::IPadOS;
    case OSPLAY_PLATFORM_ANDROID:
        return protocol::Platform::Android;
    default:
        return std::nullopt;
    }
}

osplay_platform platform_to(protocol::Platform platform) {
    // The values are the same on the wire and in the C API.
    return static_cast<osplay_platform>(platform);
}

std::optional<protocol::H264Profile> profile_from(osplay_h264_profile profile) {
    switch (profile) {
    case OSPLAY_H264_BASELINE:
        return protocol::H264Profile::Baseline;
    case OSPLAY_H264_MAIN:
        return protocol::H264Profile::Main;
    case OSPLAY_H264_HIGH:
        return protocol::H264Profile::High;
    default:
        return std::nullopt;
    }
}

std::optional<protocol::CursorMode> cursor_mode_from(osplay_cursor_mode mode) {
    switch (mode) {
    case OSPLAY_CURSOR_IN_VIDEO:
        return protocol::CursorMode::InVideo;
    case OSPLAY_CURSOR_SEPARATE:
        return protocol::CursorMode::Separate;
    default:
        return std::nullopt;
    }
}

std::optional<protocol::Monitor> monitor_from(const osplay_monitor& monitor) {
    auto name = text_from(monitor.name);
    if (!name) {
        return std::nullopt;
    }
    return protocol::Monitor{.monitor_id = monitor.monitor_id,
                             .width_px = monitor.width_px,
                             .height_px = monitor.height_px,
                             .refresh_millihertz = monitor.refresh_millihertz,
                             .physical_width_mm = monitor.physical_width_mm,
                             .physical_height_mm = monitor.physical_height_mm,
                             .scale_percent = monitor.scale_percent,
                             .name = std::move(*name)};
}

/// Converts and validates the platform's configuration with the same encoder the session uses.
std::optional<session::SessionConfig> config_from(const osplay_session_config& config,
                                                  protocol::Role role) {
    const auto platform = platform_from(config.platform);
    auto device_name = text_from(config.device_name);
    if (!platform || !device_name) {
        return std::nullopt;
    }
    const protocol::Capabilities capabilities{.codecs = config.capabilities.codecs,
                                              .max_streams = config.capabilities.max_streams,
                                              .flags = config.capabilities.flags,
                                              .max_width = config.capabilities.max_width,
                                              .max_height = config.capabilities.max_height,
                                              .max_refresh_hz = config.capabilities.max_refresh_hz};
    if (!protocol::encode_control(capabilities)) {
        return std::nullopt;
    }
    std::vector<protocol::Monitor> monitors;
    if (role == protocol::Role::Viewer) {
        if (config.monitors == nullptr || config.monitor_count == 0 ||
            config.monitor_count > protocol::kMaxMonitors) {
            return std::nullopt;
        }
        for (const auto& monitor : std::span(config.monitors, config.monitor_count)) {
            auto converted = monitor_from(monitor);
            if (!converted) {
                return std::nullopt;
            }
            monitors.push_back(std::move(*converted));
        }
        if (!protocol::encode_control(protocol::ViewerMonitors{.monitors = monitors})) {
            return std::nullopt;
        }
    } else if (config.monitors != nullptr || config.monitor_count != 0) {
        return std::nullopt;
    }
    return session::SessionConfig{.role = role,
                                  .platform = *platform,
                                  .device_name = std::move(*device_name),
                                  .capabilities = capabilities,
                                  .monitors = std::move(monitors),
                                  .tunables = {},
                                  .protocol_minor = protocol::kMinorVersion};
}

osplay_stream_config stream_config_to(const protocol::StreamConfig& config) {
    return {.stream_id = config.stream_id,
            .monitor_id = config.monitor_id,
            .width = config.width,
            .height = config.height,
            .refresh_millihertz = config.refresh_millihertz,
            .profile = static_cast<osplay_h264_profile>(config.profile),
            .cursor_mode = static_cast<osplay_cursor_mode>(config.cursor_mode),
            .bitrate_kbps = config.bitrate_kbps};
}

/// Forwards engine callbacks to the platform's C function pointers.
class CallbackObserver final : public session::SessionObserver {
public:
    explicit CallbackObserver(const osplay_session_callbacks& callbacks) : callbacks_(callbacks) {}

    void on_state(session::SessionState state, std::optional<Error> reason) override {
        callbacks_.on_state(callbacks_.context, static_cast<osplay_session_state>(state),
                            reason ? to_result(*reason) : OSPLAY_OK);
    }

    void on_peer(const protocol::Hello& hello) override {
        if (callbacks_.on_peer == nullptr) {
            return;
        }
        const osplay_peer_info peer{.platform = platform_to(hello.platform),
                                    .protocol_minor = hello.protocol_minor,
                                    .device_name = hello.device_name.c_str()};
        callbacks_.on_peer(callbacks_.context, &peer);
    }

    session::TrustDecision on_trust_query(const osplay::crypto::Key& key) override {
        switch (callbacks_.on_trust_query(callbacks_.context, key.data())) {
        case OSPLAY_TRUST_TRUSTED:
            return session::TrustDecision::Trusted;
        case OSPLAY_TRUST_UNKNOWN:
            return session::TrustDecision::Unknown;
        default:
            return session::TrustDecision::Blocked; // includes invalid answers
        }
    }

    void on_pairing_code(std::uint32_t code, const osplay::crypto::Key& key) override {
        if (callbacks_.on_pairing_code != nullptr) {
            callbacks_.on_pairing_code(callbacks_.context, code, key.data());
        }
    }

    void on_paired(const osplay::crypto::Key& key) override {
        if (callbacks_.on_paired != nullptr) {
            callbacks_.on_paired(callbacks_.context, key.data());
        }
    }

    void on_viewer_monitors(const std::vector<protocol::Monitor>& monitors,
                            const protocol::Capabilities& viewer) override {
        if (callbacks_.on_viewer_monitors == nullptr) {
            return;
        }
        std::vector<osplay_monitor> converted;
        converted.reserve(monitors.size());
        for (const auto& monitor : monitors) {
            converted.push_back({.monitor_id = monitor.monitor_id,
                                 .width_px = monitor.width_px,
                                 .height_px = monitor.height_px,
                                 .refresh_millihertz = monitor.refresh_millihertz,
                                 .physical_width_mm = monitor.physical_width_mm,
                                 .physical_height_mm = monitor.physical_height_mm,
                                 .scale_percent = monitor.scale_percent,
                                 .name = monitor.name.c_str()});
        }
        const osplay_capabilities limits{.codecs = viewer.codecs,
                                         .max_streams = viewer.max_streams,
                                         .flags = viewer.flags,
                                         .max_width = viewer.max_width,
                                         .max_height = viewer.max_height,
                                         .max_refresh_hz = viewer.max_refresh_hz};
        callbacks_.on_viewer_monitors(callbacks_.context, converted.data(), converted.size(),
                                      &limits);
    }

    void on_stream_config(const protocol::StreamConfig& config) override {
        if (callbacks_.on_stream_config != nullptr) {
            const auto converted = stream_config_to(config);
            callbacks_.on_stream_config(callbacks_.context, &converted);
        }
    }

    void on_keyframe_request(std::uint8_t stream_id) override {
        if (callbacks_.on_keyframe_request != nullptr) {
            callbacks_.on_keyframe_request(callbacks_.context, stream_id);
        }
    }

    void on_access_unit(const osplay::media::CompletedFrame& frame) override {
        if (callbacks_.on_access_unit == nullptr) {
            return;
        }
        const osplay_access_unit unit{.stream_id = frame.stream_id,
                                      .keyframe = static_cast<std::uint8_t>(frame.keyframe),
                                      .codec_config = static_cast<std::uint8_t>(frame.codec_config),
                                      .frame_id = frame.frame_id,
                                      .capture_time_us = frame.capture_time_us,
                                      .data = frame.data.data(),
                                      .length = frame.data.size()};
        callbacks_.on_access_unit(callbacks_.context, &unit);
    }

    void on_stream_stopped(std::uint8_t stream_id) override {
        if (callbacks_.on_stream_stopped != nullptr) {
            callbacks_.on_stream_stopped(callbacks_.context, stream_id);
        }
    }

    void on_role_swap_request(const osplay::crypto::Key& key) override {
        if (callbacks_.on_role_swap_request != nullptr) {
            callbacks_.on_role_swap_request(callbacks_.context, key.data());
        }
    }

    void on_bitrate_target(std::uint8_t stream_id, std::uint32_t bitrate_kbps) override {
        if (callbacks_.on_bitrate_target != nullptr) {
            callbacks_.on_bitrate_target(callbacks_.context, stream_id, bitrate_kbps);
        }
    }

    void on_audio_config(const protocol::AudioConfig& config) override {
        if (callbacks_.on_audio_config != nullptr) {
            const osplay_audio_config converted = audio_config_to(config);
            callbacks_.on_audio_config(callbacks_.context, &converted);
        }
    }

    void on_mouse_control_requested(bool enabled) override {
        if (callbacks_.on_mouse_control_requested != nullptr) {
            callbacks_.on_mouse_control_requested(callbacks_.context, enabled);
        }
    }

    void on_mouse_control_changed(bool enabled) override {
        if (callbacks_.on_mouse_control_changed != nullptr) {
            callbacks_.on_mouse_control_changed(callbacks_.context, enabled);
        }
    }

    void on_mouse_builtin_exit() override {
        if (callbacks_.on_mouse_builtin_exit != nullptr) {
            callbacks_.on_mouse_builtin_exit(callbacks_.context);
        }
    }

    void on_mouse_event(const protocol::MouseEvent& event) override {
        if (callbacks_.on_mouse_event != nullptr) {
            const osplay_mouse_event converted{.stream_id = event.stream_id,
                                               .kind =
                                                   static_cast<osplay_mouse_event_kind>(event.kind),
                                               .x = event.x,
                                               .y = event.y,
                                               .button = event.button,
                                               .wheel_x = event.wheel_x,
                                               .wheel_y = event.wheel_y};
            callbacks_.on_mouse_event(callbacks_.context, &converted);
        }
    }

    void on_audio_stopped() override {
        if (callbacks_.on_audio_stopped != nullptr) {
            callbacks_.on_audio_stopped(callbacks_.context);
        }
    }

    void on_role_swap_answer(session::RoleSwapAnswer answer,
                             const osplay::crypto::Key& key) override {
        if (callbacks_.on_role_swap_answer != nullptr) {
            callbacks_.on_role_swap_answer(
                callbacks_.context, static_cast<osplay_role_swap_answer>(answer), key.data());
        }
    }

    void on_cursor_shape(const osplay::media::CursorShape& shape) override {
        if (callbacks_.on_cursor_shape == nullptr) {
            return;
        }
        const osplay_cursor_shape converted{.stream_id = shape.stream_id,
                                            .shape_id = shape.shape_id,
                                            .width = shape.width,
                                            .height = shape.height,
                                            .hotspot_x = shape.hotspot_x,
                                            .hotspot_y = shape.hotspot_y,
                                            .bgra = shape.bgra.data(),
                                            .length = shape.bgra.size()};
        callbacks_.on_cursor_shape(callbacks_.context, &converted);
    }

    void on_cursor_position(const protocol::CursorPosition& position) override {
        if (callbacks_.on_cursor_position == nullptr) {
            return;
        }
        const osplay_cursor_position converted{.stream_id = position.stream_id,
                                               .visible =
                                                   static_cast<std::uint8_t>(position.visible),
                                               .shape_id = position.shape_id,
                                               .x = position.x,
                                               .y = position.y,
                                               .capture_time_us = position.capture_time_us};
        callbacks_.on_cursor_position(callbacks_.context, &converted);
    }

    void on_stats(const session::SessionStats& stats) override {
        if (callbacks_.on_stats == nullptr) {
            return;
        }
        std::vector<osplay_stream_stats> streams;
        streams.reserve(stats.streams.size());
        for (const auto& stream : stats.streams) {
            streams.push_back({.stream_id = stream.stream_id,
                               .loss_permille = stream.loss_permille,
                               .frames_per_second = stream.frames_per_second,
                               .bitrate_kbps = stream.bitrate_kbps,
                               .latency_us = stream.latency_us,
                               .frames_dropped = stream.frames_dropped,
                               .retransmitted_fragments = stream.retransmitted_fragments,
                               .keyframe_requests = stream.keyframe_requests});
        }
        std::optional<osplay_audio_stats> audio;
        if (stats.audio) {
            audio = osplay_audio_stats{.bitrate_kbps = stats.audio->bitrate_kbps,
                                       .buffered_us = stats.audio->buffered_us,
                                       .target_us = stats.audio->target_us,
                                       .latency_us = stats.audio->latency_us,
                                       .concealed_frames = stats.audio->concealed_frames,
                                       .late_packets = stats.audio->late_packets,
                                       .underruns = stats.audio->underruns};
        }
        const osplay_session_stats converted{.rtt_us = stats.rtt_us,
                                             .clock_offset_us = stats.clock_offset_us,
                                             .datagrams_rejected = stats.datagrams_rejected,
                                             .streams = streams.data(),
                                             .stream_count = streams.size(),
                                             .audio = audio ? &*audio : nullptr};
        callbacks_.on_stats(callbacks_.context, &converted);
    }

    void on_log(session::LogLevel level, std::string_view message) override {
        if (callbacks_.on_log != nullptr) {
            const std::string terminated(message);
            callbacks_.on_log(callbacks_.context, static_cast<osplay_log_level>(level),
                              terminated.c_str());
        }
    }

private:
    osplay_session_callbacks callbacks_;
};

bool valid_callbacks(const osplay_session_callbacks* callbacks) {
    return callbacks != nullptr && callbacks->on_state != nullptr &&
           callbacks->on_trust_query != nullptr;
}

} // namespace

/// The handle behind osplay_session*. Members are destroyed in reverse order, so the session (and
/// its I/O thread) stops before the random source and observer it refers to.
struct osplay_session {
    osplay_session(const osplay_random_source& random_source,
                   const osplay_session_callbacks& callbacks)
        : random(random_source), observer(callbacks) {}

    osplay::capi::CallbackRandomSource random;
    CallbackObserver observer;
    std::unique_ptr<osplay::transport::AsioSession> session;
    /// Viewer: read from the audio device's thread without passing through the I/O thread.
    std::shared_ptr<osplay::media::AudioPlayout> audio;
};

namespace {

/// Shared part of both create functions; `start` creates the AsioSession.
template <typename Start>
osplay_result create_session(const osplay_session_config* config, const uint8_t* secret_key,
                             const osplay_random_source* random,
                             const osplay_session_callbacks* callbacks, protocol::Role role,
                             osplay_session** out_session, const Start& start) {
    if (out_session == nullptr) {
        return OSPLAY_ERROR_INVALID_ARGUMENT;
    }
    *out_session = nullptr;
    if (config == nullptr || secret_key == nullptr || random == nullptr ||
        random->fill == nullptr || !valid_callbacks(callbacks)) {
        return OSPLAY_ERROR_INVALID_ARGUMENT;
    }
    auto session_config = config_from(*config, role);
    if (!session_config) {
        return OSPLAY_ERROR_INVALID_ARGUMENT;
    }
    // Pairing grants video only. Offer mouse forwarding for the supported roles only when the
    // platform can show consent and release buttons, or the Windows viewer can handle revocation.
    const bool mac_host =
        role == protocol::Role::Host && session_config->platform == protocol::Platform::MacOS &&
        callbacks->on_mouse_control_requested != nullptr &&
        callbacks->on_mouse_control_changed != nullptr && callbacks->on_mouse_event != nullptr;
    const bool windows_viewer = role == protocol::Role::Viewer &&
                                session_config->platform == protocol::Platform::Windows &&
                                callbacks->on_mouse_control_changed != nullptr;
    auto& flags = session_config->capabilities.flags;
    if (mac_host || windows_viewer) {
        flags |= protocol::kCapabilityMouseControl;
    } else {
        constexpr std::uint8_t mouse_flags = protocol::kCapabilityMouseControl |
                                             protocol::kCapabilityLocalMouseCursor |
                                             protocol::kCapabilityBuiltinMouseTarget;
        flags &= static_cast<std::uint8_t>(~mouse_flags);
    }
    if (windows_viewer && callbacks->on_mouse_builtin_exit == nullptr) {
        flags &= static_cast<std::uint8_t>(~protocol::kCapabilityBuiltinMouseTarget);
    }
    osplay::crypto::Key secret{};
    std::copy_n(secret_key, secret.size(), secret.begin());
    auto identity = osplay::crypto::KeyPair::from_secret(secret);
    osplay::crypto::wipe(secret);
    if (!identity) {
        return to_result(identity.error());
    }
    auto handle = std::make_unique<osplay_session>(*random, *callbacks);
    auto created = start(std::move(*session_config), std::move(identity.value()), *handle);
    if (!created) {
        return to_result(created.error());
    }
    handle->session = std::move(created.value());
    handle->audio = handle->session->audio_playout();
    *out_session = handle.release();
    return OSPLAY_OK;
}

/// No C++ exception may cross the C boundary: only allocation and thread creation can throw.
template <typename Body>
osplay_result guarded(const Body& body) noexcept {
    try {
        return body();
    } catch (...) {
        return OSPLAY_ERROR_INTERNAL;
    }
}

osplay_result to_status_result(const osplay::Status<Error>& status) {
    return status ? OSPLAY_OK : to_result(status.error());
}

/// A platform's osplay_byte_pipe; destroying it releases the platform's side.
class CallbackPipe final : public osplay::transport::BytePipe {
public:
    explicit CallbackPipe(const osplay_byte_pipe& pipe) : pipe_(pipe) {}
    ~CallbackPipe() override { pipe_.release(pipe_.context); }
    CallbackPipe(const CallbackPipe&) = delete;
    CallbackPipe& operator=(const CallbackPipe&) = delete;
    CallbackPipe(CallbackPipe&&) = delete;
    CallbackPipe& operator=(CallbackPipe&&) = delete;

    osplay::Expected<std::size_t, Error> read(std::span<std::uint8_t> buffer) override {
        std::size_t size = 0;
        const auto result = pipe_.read(pipe_.context, buffer.data(), buffer.size(), &size);
        return finished(result, size, buffer.size());
    }

    osplay::Expected<std::size_t, Error> write(std::span<const std::uint8_t> data) override {
        std::size_t written = 0;
        const auto result = pipe_.write(pipe_.context, data.data(), data.size(), &written);
        return finished(result, written, data.size());
    }

    void cancel() override { pipe_.cancel(pipe_.context); }

private:
    static osplay::Expected<std::size_t, Error> finished(osplay_result result, std::size_t size,
                                                         std::size_t limit) {
        if (result == OSPLAY_ERROR_CONNECTION_CLOSED) {
            return osplay::Expected<std::size_t, Error>::failure(Error::ConnectionClosed);
        }
        if (result != OSPLAY_OK || size > limit) {
            return osplay::Expected<std::size_t, Error>::failure(Error::NetworkError);
        }
        return size;
    }

    osplay_byte_pipe pipe_;
};

} // namespace

extern "C" {

osplay_result osplay_host_session_create(const osplay_session_config* config,
                                         const uint8_t* secret_key,
                                         const osplay_random_source* random,
                                         const osplay_session_callbacks* callbacks,
                                         osplay_session** out_session) {
    return guarded([&]() -> osplay_result {
        return create_session(
            config, secret_key, random, callbacks, protocol::Role::Host, out_session,
            [port = config == nullptr ? std::uint16_t{0} : config->control_port](
                session::SessionConfig session_config, osplay::crypto::KeyPair identity,
                osplay_session& handle) {
                return osplay::transport::AsioSession::create_host(
                    std::move(session_config), std::move(identity), handle.random, handle.observer,
                    osplay::transport::TransportOptions{.advertised_media_port = std::nullopt,
                                                        .control_port = port});
            });
    });
}

osplay_result osplay_viewer_session_create(const osplay_session_config* config,
                                           const uint8_t* secret_key,
                                           const osplay_random_source* random,
                                           const osplay_session_callbacks* callbacks,
                                           const char* host, uint16_t port,
                                           osplay_session** out_session) {
    return guarded([&]() -> osplay_result {
        if (host == nullptr || *host == '\0' || port == 0) {
            if (out_session != nullptr) {
                *out_session = nullptr;
            }
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        const std::string host_name(host);
        return create_session(
            config, secret_key, random, callbacks, protocol::Role::Viewer, out_session,
            [&host_name, port](session::SessionConfig session_config,
                               osplay::crypto::KeyPair identity, osplay_session& handle) {
                return osplay::transport::AsioSession::create_viewer(
                    std::move(session_config), std::move(identity), handle.random, handle.observer,
                    host_name, port);
            });
    });
}

osplay_result osplay_host_session_create_usb(const osplay_session_config* config,
                                             const uint8_t* secret_key,
                                             const osplay_random_source* random,
                                             const osplay_session_callbacks* callbacks,
                                             uint32_t device_id, uint16_t port,
                                             osplay_session** out_session) {
    return guarded([&]() -> osplay_result {
        if (port == 0) {
            if (out_session != nullptr) {
                *out_session = nullptr;
            }
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        return create_session(
            config, secret_key, random, callbacks, protocol::Role::Host, out_session,
            [device_id, port](session::SessionConfig session_config,
                              osplay::crypto::KeyPair identity, osplay_session& handle) {
                return osplay::transport::AsioSession::create_host_usb(
                    std::move(session_config), std::move(identity), handle.random, handle.observer,
                    {.device_id = device_id, .port = port, .usbmux = {}});
            });
    });
}

osplay_result osplay_viewer_session_create_usb(const osplay_session_config* config,
                                               const uint8_t* secret_key,
                                               const osplay_random_source* random,
                                               const osplay_session_callbacks* callbacks,
                                               uint16_t port, osplay_session** out_session) {
    return guarded([&]() -> osplay_result {
        if (port == 0) {
            if (out_session != nullptr) {
                *out_session = nullptr;
            }
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        return create_session(config, secret_key, random, callbacks, protocol::Role::Viewer,
                              out_session,
                              [port](session::SessionConfig session_config,
                                     osplay::crypto::KeyPair identity, osplay_session& handle) {
                                  return osplay::transport::AsioSession::create_viewer_usb(
                                      std::move(session_config), std::move(identity), handle.random,
                                      handle.observer, port);
                              });
    });
}

osplay_result osplay_host_session_create_accessory(const osplay_session_config* config,
                                                   const uint8_t* secret_key,
                                                   const osplay_random_source* random,
                                                   const osplay_session_callbacks* callbacks,
                                                   const osplay_byte_pipe* pipe,
                                                   osplay_session** out_session) {
    return guarded([&]() -> osplay_result {
        if (pipe == nullptr || pipe->read == nullptr || pipe->write == nullptr ||
            pipe->cancel == nullptr || pipe->release == nullptr) {
            if (out_session != nullptr) {
                *out_session = nullptr;
            }
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        std::unique_ptr<osplay::transport::BytePipe> owned = std::make_unique<CallbackPipe>(*pipe);
        return create_session(config, secret_key, random, callbacks, protocol::Role::Host,
                              out_session,
                              [&owned](session::SessionConfig session_config,
                                       osplay::crypto::KeyPair identity, osplay_session& handle) {
                                  return osplay::transport::AsioSession::create_host_pipe(
                                      std::move(session_config), std::move(identity), handle.random,
                                      handle.observer, std::move(owned));
                              });
    });
}

osplay_result osplay_viewer_session_create_accessory(const osplay_session_config* config,
                                                     const uint8_t* secret_key,
                                                     const osplay_random_source* random,
                                                     const osplay_session_callbacks* callbacks,
                                                     int fd, osplay_session** out_session) {
    return guarded([&]() -> osplay_result {
#ifdef _WIN32
        static_cast<void>(config);
        static_cast<void>(secret_key);
        static_cast<void>(random);
        static_cast<void>(callbacks);
        static_cast<void>(fd);
        if (out_session != nullptr) {
            *out_session = nullptr;
        }
        return OSPLAY_ERROR_INVALID_ARGUMENT;
#else
        if (fd < 0) {
            if (out_session != nullptr) {
                *out_session = nullptr;
            }
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        auto owned = osplay::transport::make_fd_pipe(fd); // closes fd also when this fails
        return create_session(config, secret_key, random, callbacks, protocol::Role::Viewer,
                              out_session,
                              [&owned](session::SessionConfig session_config,
                                       osplay::crypto::KeyPair identity, osplay_session& handle) {
                                  return osplay::transport::AsioSession::create_viewer_pipe(
                                      std::move(session_config), std::move(identity), handle.random,
                                      handle.observer, std::move(owned));
                              });
#endif
    });
}

osplay_result osplay_session_close(osplay_session* session) {
    return guarded([&]() -> osplay_result {
        if (session == nullptr) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        session->session->close();
        return OSPLAY_OK;
    });
}

osplay_result osplay_session_close_for_sleep(osplay_session* session) {
    return guarded([&]() -> osplay_result {
        if (session == nullptr) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        session->session->close_for_sleep();
        return OSPLAY_OK;
    });
}

osplay_result osplay_session_refuse_busy(osplay_session* session) {
    return guarded([&]() -> osplay_result {
        if (session == nullptr) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        session->session->refuse_busy();
        return OSPLAY_OK;
    });
}

void osplay_session_destroy(osplay_session* session) {
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): the C API hands out the raw pointer
    delete session;
}

osplay_result osplay_session_control_port(const osplay_session* session, uint16_t* out_port) {
    if (session == nullptr || out_port == nullptr) {
        return OSPLAY_ERROR_INVALID_ARGUMENT;
    }
    *out_port = session->session->control_port();
    return OSPLAY_OK;
}

osplay_result osplay_session_confirm_pairing(osplay_session* session, uint8_t accepted) {
    return guarded([&]() -> osplay_result {
        if (session == nullptr || accepted > 1) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        return to_status_result(session->session->confirm_pairing(accepted == 1));
    });
}

osplay_result osplay_session_configure_streams(osplay_session* session,
                                               const osplay_stream_config* streams, size_t count) {
    return guarded([&]() -> osplay_result {
        if (session == nullptr || streams == nullptr || count == 0 ||
            count > protocol::kMaxStreams) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        std::vector<protocol::StreamConfig> converted;
        for (const auto& stream : std::span(streams, count)) {
            const auto profile = profile_from(stream.profile);
            const auto cursor_mode = cursor_mode_from(stream.cursor_mode);
            if (!profile || !cursor_mode) {
                return OSPLAY_ERROR_INVALID_ARGUMENT;
            }
            converted.push_back({.stream_id = stream.stream_id,
                                 .monitor_id = stream.monitor_id,
                                 .width = stream.width,
                                 .height = stream.height,
                                 .refresh_millihertz = stream.refresh_millihertz,
                                 .codec = protocol::Codec::H264,
                                 .profile = *profile,
                                 .cursor_mode = *cursor_mode,
                                 .bitrate_kbps = stream.bitrate_kbps});
        }
        return to_status_result(session->session->configure_streams(converted));
    });
}

osplay_result osplay_session_push_access_unit(osplay_session* session,
                                              const osplay_access_unit* unit) {
    return guarded([&]() -> osplay_result {
        if (session == nullptr || unit == nullptr || unit->data == nullptr || unit->length == 0 ||
            unit->keyframe > 1 || unit->codec_config > 1 ||
            (unit->codec_config == 1 && unit->keyframe == 0)) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        if (unit->length >
            std::size_t{protocol::kMaxFragmentsPerFrame} * protocol::kMaxVideoPayload) {
            return OSPLAY_ERROR_TOO_LARGE;
        }
        session->session->push_access_unit({.stream_id = unit->stream_id,
                                            .keyframe = unit->keyframe == 1,
                                            .codec_config = unit->codec_config == 1,
                                            .capture_time_us = unit->capture_time_us,
                                            .data = std::span(unit->data, unit->length)});
        return OSPLAY_OK;
    });
}

osplay_result osplay_session_push_cursor_shape(osplay_session* session,
                                               const osplay_cursor_shape* shape) {
    return guarded([&]() -> osplay_result {
        if (session == nullptr || shape == nullptr || shape->bgra == nullptr) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        const osplay::media::CursorShape converted{.stream_id = shape->stream_id,
                                                   .shape_id = shape->shape_id,
                                                   .width = shape->width,
                                                   .height = shape->height,
                                                   .hotspot_x = shape->hotspot_x,
                                                   .hotspot_y = shape->hotspot_y,
                                                   .bgra = std::span(shape->bgra, shape->length)};
        // Validated here so a bad image fails synchronously instead of on the I/O thread.
        std::vector<protocol::CursorShapeFragment> fragments;
        if (!osplay::media::split_cursor_shape(converted, fragments)) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        session->session->push_cursor_shape(converted);
        return OSPLAY_OK;
    });
}

osplay_result osplay_session_push_cursor_position(osplay_session* session,
                                                  const osplay_cursor_position* position) {
    return guarded([&]() -> osplay_result {
        if (session == nullptr || position == nullptr || position->visible > 1) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        session->session->push_cursor_position({.stream_id = position->stream_id,
                                                .visible = position->visible == 1,
                                                .shape_id = position->shape_id,
                                                .x = position->x,
                                                .y = position->y,
                                                .capture_time_us = position->capture_time_us});
        return OSPLAY_OK;
    });
}

osplay_result osplay_session_request_keyframe(osplay_session* session, uint8_t stream_id) {
    return guarded([&]() -> osplay_result {
        if (session == nullptr) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        return to_status_result(session->session->request_keyframe(stream_id));
    });
}

osplay_result osplay_session_stop_stream(osplay_session* session, uint8_t stream_id) {
    return guarded([&]() -> osplay_result {
        if (session == nullptr) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        return to_status_result(session->session->stop_stream(stream_id));
    });
}

osplay_result osplay_session_pause_stream(osplay_session* session, uint8_t stream_id) {
    return guarded([&]() -> osplay_result {
        if (session == nullptr) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        return to_status_result(session->session->pause_stream(stream_id));
    });
}

osplay_result osplay_session_resume_stream(osplay_session* session, uint8_t stream_id) {
    return guarded([&]() -> osplay_result {
        if (session == nullptr) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        return to_status_result(session->session->resume_stream(stream_id));
    });
}

osplay_result osplay_session_request_role_swap(osplay_session* session) {
    return guarded([&]() -> osplay_result {
        if (session == nullptr) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        return to_status_result(session->session->request_role_swap());
    });
}

osplay_result osplay_session_answer_role_swap(osplay_session* session,
                                              osplay_role_swap_answer answer) {
    return guarded([&]() -> osplay_result {
        if (session == nullptr ||
            (answer != OSPLAY_ROLE_SWAP_ACCEPTED && answer != OSPLAY_ROLE_SWAP_CANNOT_HOST &&
             answer != OSPLAY_ROLE_SWAP_BUSY)) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        return to_status_result(
            session->session->answer_role_swap(static_cast<session::RoleSwapAnswer>(answer)));
    });
}

osplay_result osplay_session_start_audio(osplay_session* session,
                                         const osplay_audio_config* config) {
    return guarded([&]() -> osplay_result {
        if (session == nullptr || config == nullptr ||
            !protocol::encode_control(audio_config_from(*config))) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        return to_status_result(session->session->start_audio(audio_config_from(*config)));
    });
}

osplay_result osplay_session_push_audio(osplay_session* session, const float* samples,
                                        size_t frames, uint8_t channels, uint64_t capture_time_us) {
    return guarded([&]() -> osplay_result {
        if (session == nullptr || (samples == nullptr && frames > 0) || channels == 0 ||
            channels > 2) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        if (frames > 0) {
            session->session->push_audio(std::span(samples, frames * channels), channels,
                                         capture_time_us);
        }
        return OSPLAY_OK;
    });
}

osplay_result osplay_session_request_mouse_control(osplay_session* session, bool enabled) {
    return guarded([&]() -> osplay_result {
        if (session == nullptr) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        return to_status_result(session->session->request_mouse_control(enabled));
    });
}

osplay_result osplay_session_set_mouse_control(osplay_session* session, bool enabled) {
    return osplay_session_set_mouse_control_with_builtin(session, enabled, false);
}

osplay_result osplay_session_set_mouse_control_with_builtin(osplay_session* session, bool enabled,
                                                            bool allows_builtin_display) {
    return guarded([&]() -> osplay_result {
        if (session == nullptr) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        return to_status_result(
            session->session->set_mouse_control(enabled, allows_builtin_display));
    });
}

osplay_result osplay_session_leave_builtin_mouse_target(osplay_session* session) {
    return guarded([&]() -> osplay_result {
        if (session == nullptr) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        return to_status_result(session->session->leave_builtin_mouse_target());
    });
}

bool osplay_session_uses_local_mouse_cursor(osplay_session* session) {
    return session != nullptr && session->session->uses_local_mouse_cursor();
}

bool osplay_session_uses_mouse_cursor_shapes(osplay_session* session) {
    return session != nullptr && session->session->uses_mouse_cursor_shapes();
}

bool osplay_session_uses_mouse_cursor_position(osplay_session* session) {
    return session != nullptr && session->session->uses_mouse_cursor_position();
}

bool osplay_session_supports_builtin_mouse_target(osplay_session* session) {
    return session != nullptr && session->session->supports_builtin_mouse_target();
}

bool osplay_session_allows_builtin_mouse_target(osplay_session* session) {
    return session != nullptr && session->session->allows_builtin_mouse_target();
}

osplay_result osplay_session_set_mouse_target_visible_bottom(osplay_session* session,
                                                             uint8_t stream_id, uint16_t y) {
    return guarded([&]() -> osplay_result {
        if (session == nullptr) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        return to_status_result(session->session->set_mouse_target_visible_bottom(stream_id, y));
    });
}

uint16_t osplay_session_mouse_target_visible_bottom(osplay_session* session, uint8_t stream_id) {
    return session != nullptr ? session->session->mouse_target_visible_bottom(stream_id)
                              : UINT16_MAX;
}

osplay_result osplay_session_push_mouse_event(osplay_session* session,
                                              const osplay_mouse_event* event) {
    return guarded([&]() -> osplay_result {
        if (session == nullptr || event == nullptr || event->kind < OSPLAY_MOUSE_MOVE ||
            event->kind > OSPLAY_MOUSE_ENTER_BUILTIN) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        // The engine replaces this validation-only ID with the current granted request ID.
        const protocol::MouseEvent converted{.request_id = 1,
                                             .stream_id = event->stream_id,
                                             .kind =
                                                 static_cast<protocol::MouseEventKind>(event->kind),
                                             .x = event->x,
                                             .y = event->y,
                                             .button = event->button,
                                             .wheel_x = event->wheel_x,
                                             .wheel_y = event->wheel_y};
        if (!protocol::encode_control(converted)) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        session->session->push_mouse_event(converted);
        return OSPLAY_OK;
    });
}

osplay_result osplay_session_stop_audio(osplay_session* session) {
    return guarded([&]() -> osplay_result {
        if (session == nullptr) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        return to_status_result(session->session->stop_audio());
    });
}

osplay_result osplay_session_read_audio(osplay_session* session, float* out, size_t frames,
                                        uint8_t channels, uint64_t* out_capture_time_us) {
    return guarded([&]() -> osplay_result {
        if (out_capture_time_us != nullptr) {
            *out_capture_time_us = 0;
        }
        if (session == nullptr || (out == nullptr && frames > 0) || channels == 0) {
            return OSPLAY_ERROR_INVALID_ARGUMENT;
        }
        const std::span<float> samples(out, frames * channels);
        if (!session->audio) {
            std::ranges::fill(samples, 0.0F);
            return OSPLAY_ERROR_INVALID_STATE; // a host session plays nothing
        }
        const std::uint64_t capture = session->audio->read(samples, channels, osplay::Clock::now());
        if (out_capture_time_us != nullptr) {
            *out_capture_time_us = capture;
        }
        return OSPLAY_OK;
    });
}

} // extern "C"
