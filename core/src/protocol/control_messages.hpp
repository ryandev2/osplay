#pragma once

// Control channel messages (docs/PROTOCOL.md, "Control channel"). One struct per message type;
// field names and ranges follow the document.

#include "protocol/constants.hpp"
#include "protocol/error.hpp"
#include "util/expected.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace osplay::protocol {

enum class ControlType : std::uint8_t {
    Hello = 0x01,
    HandshakeMessage = 0x02,
    PairingConfirm = 0x03,
    Capabilities = 0x04,
    ViewerMonitors = 0x05,
    StreamConfig = 0x06,
    StreamStart = 0x07,
    StreamPause = 0x08,
    StreamResume = 0x09,
    StreamStop = 0x0A,
    KeyframeRequest = 0x0B,
    Nack = 0x0C,
    ReceiverReport = 0x0D,
    Ping = 0x0E,
    Pong = 0x0F,
    Heartbeat = 0x10,
    Error = 0x11,
    Bye = 0x12,
    MediaSetup = 0x13,
    RoleSwap = 0x14,
    AudioConfig = 0x15,
    AudioStop = 0x16,
    MouseControlRequest = 0x17,
    MouseControlState = 0x18,
    MouseEvent = 0x19,
    MouseBuiltinExit = 0x1A,
    MouseTargetVisibleBottom = 0x1B,
};

enum class Role : std::uint8_t { Host = 1, Viewer = 2 };
enum class Platform : std::uint8_t { MacOS = 1, Windows = 2, IPadOS = 3, Android = 4 };

/// Platforms this protocol version knows; Osplay 0.1 (protocol 1.1 and older) knows 1 and 2 only.
[[nodiscard]] constexpr bool is_known(Platform platform) {
    return platform >= Platform::MacOS && platform <= Platform::Android;
}
enum class PairingDecision : std::uint8_t { Accepted = 1, Rejected = 2 };
enum class Codec : std::uint8_t { H264 = 1 };
enum class H264Profile : std::uint8_t { Baseline = 66, Main = 77, High = 100 };
enum class CursorMode : std::uint8_t { InVideo = 0, Separate = 1 };
enum class KeyframeReason : std::uint8_t {
    DecoderError = 1,
    FrameLost = 2,
    StreamStart = 3,
    StreamResume = 4
};
enum class ByeReason : std::uint8_t {
    UserDisconnected = 1,
    ApplicationQuit = 2,
    Sleeping = 3,
    Error = 4,
    RoleSwap = 5
};
enum class RoleSwapStep : std::uint8_t { Request = 1, Accept = 2, Refuse = 3 };
enum class RoleSwapRefusal : std::uint8_t { None = 0, CannotHost = 1, Busy = 2 };
enum class AudioCodec : std::uint8_t { Opus = 1 };
enum class MouseEventKind : std::uint8_t {
    Move = 0,
    ButtonDown = 1,
    ButtonUp = 2,
    Scroll = 3,
    EnterBuiltin = 4
};

inline constexpr std::uint32_t kCodecH264AnnexB = 1U << 0U;
inline constexpr std::uint8_t kCapabilitySendsCursor = 1U << 0U;
inline constexpr std::uint8_t kCapabilityRendersCursor = 1U << 1U;
/// Protocol 1.3: the viewer plays the host's sound. Sent only to a peer of 1.3 or later, whose
/// decoder accepts the bit; older peers refuse unknown flags.
inline constexpr std::uint8_t kCapabilityPlaysAudio = 1U << 2U;
/// Protocol 1.4: Windows viewer requests mouse control and the Mac host can grant it.
inline constexpr std::uint8_t kCapabilityMouseControl = 1U << 3U;
inline constexpr std::uint8_t kCapabilityLocalMouseCursor = 1U << 4U;
inline constexpr std::uint8_t kCapabilityBuiltinMouseTarget = 1U << 5U;
inline constexpr std::uint8_t kCapabilityMouseCursorPosition = 1U << 6U;
inline constexpr std::uint8_t kBuiltinMouseTarget = 0xFF;
inline constexpr int kMaxRelativeMouseDelta = 4096;

using SessionToken = std::array<std::uint8_t, kSessionTokenSize>;

struct Hello {
    static constexpr ControlType kType = ControlType::Hello;
    Role role = Role::Host;
    Platform platform = Platform::MacOS;
    std::uint8_t protocol_minor = kMinorVersion;
    std::string device_name;
    bool operator==(const Hello&) const = default;
};

struct HandshakeMessage {
    static constexpr ControlType kType = ControlType::HandshakeMessage;
    std::uint8_t step = 1;
    std::vector<std::uint8_t> payload;
    bool operator==(const HandshakeMessage&) const = default;
};

struct PairingConfirm {
    static constexpr ControlType kType = ControlType::PairingConfirm;
    PairingDecision decision = PairingDecision::Accepted;
    bool operator==(const PairingConfirm&) const = default;
};

struct Capabilities {
    static constexpr ControlType kType = ControlType::Capabilities;
    std::uint32_t codecs = kCodecH264AnnexB;
    std::uint8_t max_streams = 1;
    std::uint8_t flags = 0;
    std::uint16_t max_width = 0;
    std::uint16_t max_height = 0;
    std::uint16_t max_refresh_hz = 0;
    bool operator==(const Capabilities&) const = default;
};

struct Monitor {
    std::uint8_t monitor_id = 0;
    std::uint16_t width_px = 0;
    std::uint16_t height_px = 0;
    std::uint32_t refresh_millihertz = 0;
    std::uint16_t physical_width_mm = 0;
    std::uint16_t physical_height_mm = 0;
    std::uint16_t scale_percent = 100;
    std::string name;
    bool operator==(const Monitor&) const = default;
};

struct ViewerMonitors {
    static constexpr ControlType kType = ControlType::ViewerMonitors;
    std::vector<Monitor> monitors;
    bool operator==(const ViewerMonitors&) const = default;
};

struct StreamConfig {
    static constexpr ControlType kType = ControlType::StreamConfig;
    std::uint8_t stream_id = 0;
    std::uint8_t monitor_id = 0;
    std::uint16_t width = 0;
    std::uint16_t height = 0;
    std::uint32_t refresh_millihertz = 0;
    Codec codec = Codec::H264;
    H264Profile profile = H264Profile::High;
    CursorMode cursor_mode = CursorMode::InVideo;
    std::uint32_t bitrate_kbps = 0;
    bool operator==(const StreamConfig&) const = default;
};

struct StreamStart {
    static constexpr ControlType kType = ControlType::StreamStart;
    std::uint8_t stream_id = 0;
    bool operator==(const StreamStart&) const = default;
};

struct StreamPause {
    static constexpr ControlType kType = ControlType::StreamPause;
    std::uint8_t stream_id = 0;
    bool operator==(const StreamPause&) const = default;
};

struct StreamResume {
    static constexpr ControlType kType = ControlType::StreamResume;
    std::uint8_t stream_id = 0;
    bool operator==(const StreamResume&) const = default;
};

struct StreamStop {
    static constexpr ControlType kType = ControlType::StreamStop;
    std::uint8_t stream_id = 0;
    bool operator==(const StreamStop&) const = default;
};

struct KeyframeRequest {
    static constexpr ControlType kType = ControlType::KeyframeRequest;
    std::uint8_t stream_id = 0;
    KeyframeReason reason = KeyframeReason::FrameLost;
    bool operator==(const KeyframeRequest&) const = default;
};

struct NackRange {
    std::uint16_t first_fragment = 0;
    std::uint16_t count = 0;
    bool operator==(const NackRange&) const = default;
};

struct Nack {
    static constexpr ControlType kType = ControlType::Nack;
    std::uint8_t stream_id = 0;
    std::uint32_t frame_id = 0;
    std::vector<NackRange> ranges;
    bool operator==(const Nack&) const = default;
};

struct ReceiverReport {
    static constexpr ControlType kType = ControlType::ReceiverReport;
    std::uint8_t stream_id = 0;
    std::uint16_t loss_permille = 0;
    std::uint32_t frames_received = 0;
    std::uint32_t frames_dropped = 0;
    std::uint32_t decode_time_us = 0;
    std::uint32_t jitter_us = 0;
    bool operator==(const ReceiverReport&) const = default;
};

struct Ping {
    static constexpr ControlType kType = ControlType::Ping;
    std::uint32_t ping_id = 0;
    std::uint64_t send_time_us = 0;
    bool operator==(const Ping&) const = default;
};

struct Pong {
    static constexpr ControlType kType = ControlType::Pong;
    std::uint32_t ping_id = 0;
    std::uint64_t ping_send_time_us = 0;
    std::uint64_t receive_time_us = 0;
    std::uint64_t reply_time_us = 0;
    bool operator==(const Pong&) const = default;
};

struct Heartbeat {
    static constexpr ControlType kType = ControlType::Heartbeat;
    bool operator==(const Heartbeat&) const = default;
};

/// The Error message (type 0x11); named PeerError to keep it apart from protocol::Error.
struct PeerError {
    static constexpr ControlType kType = ControlType::Error;
    std::uint16_t code = 0;
    bool operator==(const PeerError&) const = default;
};

struct Bye {
    static constexpr ControlType kType = ControlType::Bye;
    ByeReason reason = ByeReason::UserDisconnected;
    bool operator==(const Bye&) const = default;
};

struct MediaSetup {
    static constexpr ControlType kType = ControlType::MediaSetup;
    std::uint16_t udp_port = 0;
    SessionToken session_token{};
    bool operator==(const MediaSetup&) const = default;
};

/// Either side asks to reverse the roles; the other accepts (then closes with Bye 5) or refuses.
struct RoleSwap {
    static constexpr ControlType kType = ControlType::RoleSwap;
    RoleSwapStep step = RoleSwapStep::Request;
    RoleSwapRefusal refusal = RoleSwapRefusal::None; ///< set only when refusing
    bool operator==(const RoleSwap&) const = default;
};

/// Host to viewer (protocol 1.3): the host sends its sound from now on, in this format. Sent again
/// when the format changes; the viewer then starts over with a new decoder.
struct AudioConfig {
    static constexpr ControlType kType = ControlType::AudioConfig;
    AudioCodec codec = AudioCodec::Opus;
    std::uint8_t channels = 2;
    std::uint16_t frame_duration_us = 10'000;
    std::uint32_t sample_rate_hz = kAudioSampleRate;
    std::uint16_t bitrate_kbps = 128;
    bool operator==(const AudioConfig&) const = default;
};

/// Host to viewer (protocol 1.3): no more sound until the next AudioConfig.
struct AudioStop {
    static constexpr ControlType kType = ControlType::AudioStop;
    bool operator==(const AudioStop&) const = default;
};

struct MouseControlRequest {
    static constexpr ControlType kType = ControlType::MouseControlRequest;
    std::uint32_t request_id = 0;
    bool enabled = false;
    bool operator==(const MouseControlRequest&) const = default;
};

struct MouseControlState {
    static constexpr ControlType kType = ControlType::MouseControlState;
    std::uint32_t request_id = 0;
    bool enabled = false;
    bool allows_builtin_display = false;
    bool operator==(const MouseControlState&) const = default;
};

struct MouseEvent {
    static constexpr ControlType kType = ControlType::MouseEvent;
    std::uint32_t request_id = 0;
    std::uint8_t stream_id = 0;
    MouseEventKind kind = MouseEventKind::Move;
    std::uint16_t x = 0;
    std::uint16_t y = 0;
    std::uint8_t button = 0;
    std::int16_t wheel_x = 0;
    std::int16_t wheel_y = 0;
    bool operator==(const MouseEvent&) const = default;
};

struct MouseBuiltinExit {
    static constexpr ControlType kType = ControlType::MouseBuiltinExit;
    std::uint32_t request_id = 0;
    bool operator==(const MouseBuiltinExit&) const = default;
};

struct MouseTargetVisibleBottom {
    static constexpr ControlType kType = ControlType::MouseTargetVisibleBottom;
    std::uint8_t stream_id = 0;
    std::uint16_t y = 65535;
    bool operator==(const MouseTargetVisibleBottom&) const = default;
};

/// Frame durations Opus encodes, in microseconds.
[[nodiscard]] constexpr bool is_opus_frame_duration(std::uint16_t duration_us) {
    return duration_us == 2'500 || duration_us == 5'000 || duration_us == 10'000 ||
           duration_us == 20'000 || duration_us == 40'000 || duration_us == 60'000;
}

using ControlMessage =
    std::variant<Hello, HandshakeMessage, PairingConfirm, Capabilities, ViewerMonitors,
                 StreamConfig, StreamStart, StreamPause, StreamResume, StreamStop, KeyframeRequest,
                 Nack, ReceiverReport, Ping, Pong, Heartbeat, PeerError, Bye, MediaSetup, RoleSwap,
                 AudioConfig, AudioStop, MouseControlRequest, MouseControlState, MouseEvent,
                 MouseBuiltinExit, MouseTargetVisibleBottom>;

[[nodiscard]] ControlType type_of(const ControlMessage& message);

/// Decodes one control message (the frame payload, without the length prefix).
[[nodiscard]] Expected<ControlMessage, Error> decode_control(std::span<const std::uint8_t> bytes);

/// Encodes one control message; fails with the error a decoder would report for invalid values.
[[nodiscard]] Expected<std::vector<std::uint8_t>, Error>
encode_control(const ControlMessage& message);

} // namespace osplay::protocol
