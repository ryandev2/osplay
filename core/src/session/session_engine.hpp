#pragma once

// The session protocol without I/O (docs/PROTOCOL.md): bytes, datagrams, time and commands go in;
// bytes, datagrams and observer callbacks come out. The Asio transport drives it on one thread;
// tests drive it with a simulated network and clock.
//
// Lifecycle: Connecting -> Handshaking -> AwaitingPairing -> Negotiating -> Streaming <-> Paused
// -> Closed. Every call must come from the same thread.

#include "crypto/media_crypto.hpp"
#include "crypto/noise.hpp"
#include "media/audio_encoder.hpp"
#include "media/audio_playout.hpp"
#include "media/cursor.hpp"
#include "media/packetizer.hpp"
#include "media/rate_limiter.hpp"
#include "media/reassembler.hpp"
#include "media/retransmit_cache.hpp"
#include "protocol/control_messages.hpp"
#include "protocol/media_packets.hpp"
#include "session/clock_offset.hpp"
#include "session/control_framer.hpp"
#include "session/session_config.hpp"
#include "util/error.hpp"
#include "util/expected.hpp"
#include "util/time.hpp"

#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace osplay::session {

enum class SessionState : std::uint8_t {
    Connecting = 1,
    Handshaking = 2,
    AwaitingPairing = 3,
    Negotiating = 4,
    Streaming = 5,
    Paused = 6,
    Closed = 7,
};

enum class TrustDecision : std::uint8_t { Trusted = 1, Unknown = 2, Blocked = 3 };

/// The outcome of a role swap request, as both sides see it.
enum class RoleSwapAnswer : std::uint8_t {
    Accepted = 1,
    CannotHost = 2, ///< the other side lacks a permission, driver or service to host
    Busy = 3,       ///< the other side cannot swap right now
    NoAnswer = 4,   ///< local only: no answer within role_swap_timeout
};
enum class LogLevel : std::uint8_t { Debug = 1, Info = 2, Warning = 3, Error = 4 };

struct StreamStats {
    std::uint8_t stream_id = 0;
    std::uint32_t frames_per_second = 0;
    std::uint32_t bitrate_kbps = 0;
    std::uint64_t frames_dropped = 0;
    std::uint64_t retransmitted_fragments = 0;
    std::uint64_t keyframe_requests = 0;
    std::uint16_t loss_permille = 0;
    /// Viewer: capture to delivery, using the measured clock offset. 0 if unknown.
    std::uint32_t latency_us = 0;
};

/// Protocol 1.3 sound. Counters are totals since the last AudioConfig.
struct AudioStats {
    std::uint32_t bitrate_kbps = 0;
    /// Viewer: the reserve held against network jitter and its current target.
    std::uint32_t buffered_us = 0;
    std::uint32_t target_us = 0;
    /// Viewer: capture to the platform's latest read, using the measured clock offset; 0 if
    /// unknown. The platform's own output latency comes on top.
    std::uint32_t latency_us = 0;
    std::uint64_t concealed_frames = 0;
    std::uint64_t late_packets = 0;
    std::uint64_t underruns = 0;
};

struct SessionStats {
    std::uint32_t rtt_us = 0;
    std::int64_t clock_offset_us = 0; // peer clock minus local clock
    std::uint64_t datagrams_rejected = 0;
    std::vector<StreamStats> streams;
    /// Present while the host sends sound (on both sides).
    std::optional<AudioStats> audio;
};

/// Callbacks from the engine. They run on the engine's thread and must not block or call back
/// into the engine synchronously, except where stated.
class SessionObserver {
public:
    virtual ~SessionObserver() = default;
    virtual void on_state(SessionState state, std::optional<Error> reason) = 0;
    virtual void on_peer(const protocol::Hello& hello) = 0;
    /// Decide quickly from in-memory data: the engine waits for the answer.
    [[nodiscard]] virtual TrustDecision on_trust_query(const crypto::Key& peer_static_key) = 0;
    /// First pairing: show the code; the user's answer goes to SessionEngine::confirm_pairing.
    virtual void on_pairing_code(std::uint32_t code, const crypto::Key& peer_static_key) = 0;
    /// Both users confirmed: store the key as trusted.
    virtual void on_paired(const crypto::Key& peer_static_key) = 0;
    /// Host: the viewer's monitors and what it can decode (its Capabilities, which it sends first;
    /// zero limits mean none).
    virtual void on_viewer_monitors(const std::vector<protocol::Monitor>& monitors,
                                    const protocol::Capabilities& viewer) = 0;
    virtual void on_stream_config(const protocol::StreamConfig& config) = 0; // viewer
    virtual void on_keyframe_request(std::uint8_t stream_id) = 0;            // host
    /// The peer stopped a stream for good (e.g. the viewer's monitor was unplugged).
    virtual void on_stream_stopped(std::uint8_t stream_id) = 0;
    virtual void on_access_unit(const media::CompletedFrame& frame) = 0; // viewer
    /// Viewer: a complete cursor image; the bytes are valid only during the call.
    virtual void on_cursor_shape(const media::CursorShape& shape) = 0;
    /// Viewer: the newest cursor position (older ones are dropped).
    virtual void on_cursor_position(const protocol::CursorPosition& position) = 0;
    virtual void on_stats(const SessionStats& stats) = 0;
    /// The peer asks to reverse the roles; answer with SessionEngine::answer_role_swap (later, not
    /// from this callback). The key identifies the peer to reconnect to after an accepted swap.
    virtual void on_role_swap_request(const crypto::Key& peer_static_key) = 0;
    /// The answer to this side's request. After Accepted the peer closes the session with Bye.
    virtual void on_role_swap_answer(RoleSwapAnswer answer, const crypto::Key& peer_static_key) = 0;
    /// Host: encode this stream at this bitrate from now on (adapted from receiver reports).
    virtual void on_bitrate_target(std::uint8_t stream_id, std::uint32_t bitrate_kbps) = 0;
    /// Viewer: the host sends sound in this format from now on; read it with
    /// SessionEngine::audio_playout from the audio device's thread.
    virtual void on_audio_config(const protocol::AudioConfig& config) = 0;
    /// Viewer: the host stopped sending sound.
    virtual void on_audio_stopped() = 0;
    /// Existing observers can ignore optional mouse forwarding.
    virtual void on_mouse_control_requested(bool /*enabled*/) {}
    virtual void on_mouse_control_changed(bool /*enabled*/) {}
    virtual void on_mouse_builtin_exit() {}
    virtual void on_mouse_event(const protocol::MouseEvent& /*event*/) {}
    virtual void on_log(LogLevel level, std::string_view message) = 0;
};

/// Where the engine's output goes.
class SessionTransport {
public:
    virtual ~SessionTransport() = default;
    virtual void send_control(std::span<const std::uint8_t> frame) = 0;
    virtual void send_datagram(std::span<const std::uint8_t> datagram) = 0;
    /// Viewer: tags locally queued input for this grant, or stops accepting it when zero.
    virtual void set_mouse_capabilities(std::uint8_t /*flags*/) {}
    virtual void set_builtin_mouse_allowed(bool /*allowed*/) {}
    virtual void set_mouse_target_visible_bottom(std::uint8_t /*stream_id*/, std::uint16_t /*y*/) {}
    virtual void set_outgoing_mouse_grant(std::uint32_t /*request_id*/) {}
    /// Viewer: send media to this UDP port on the host's address.
    virtual void set_media_destination_port(std::uint16_t port) = 0;
    /// Host: the datagram being processed came from the viewer; send media to its source.
    virtual void accept_media_source() = 0;
    /// Host: the local UDP port announced in MediaSetup.
    [[nodiscard]] virtual std::uint16_t local_media_port() const = 0;
    virtual void close() = 0;
};

class SessionEngine {
public:
    SessionEngine(SessionConfig config, crypto::KeyPair identity, crypto::RandomSource& random,
                  SessionObserver& observer, SessionTransport& transport);
    ~SessionEngine();
    SessionEngine(const SessionEngine&) = delete;
    SessionEngine& operator=(const SessionEngine&) = delete;
    SessionEngine(SessionEngine&&) = delete;
    SessionEngine& operator=(SessionEngine&&) = delete;

    // --- From the transport ---
    /// The TCP connection is up; both sides send Hello.
    void on_connected(TimePoint now);
    void on_control_bytes(std::span<const std::uint8_t> bytes, TimePoint now);
    /// Decrypts in place.
    void on_datagram(std::span<std::uint8_t> datagram, TimePoint now);
    void on_timer(TimePoint now);
    void on_transport_closed(Error reason);

    // --- Commands from the platform ---
    [[nodiscard]] Status<Error> confirm_pairing(bool accepted, TimePoint now);
    /// Host, after on_viewer_monitors: one config per stream to start.
    [[nodiscard]] Status<Error>
    configure_streams(const std::vector<protocol::StreamConfig>& streams, TimePoint now);
    /// Host: sends one encoded frame.
    [[nodiscard]] Status<Error> push_access_unit(const media::AccessUnit& unit, TimePoint now);
    /// Host: a new cursor image for a stream; it is sent now and again after every keyframe.
    [[nodiscard]] Status<Error> push_cursor_shape(const media::CursorShape& shape, TimePoint now);
    /// Host: where the cursor is; positions are not retransmitted, the next one replaces it.
    [[nodiscard]] Status<Error> push_cursor_position(const protocol::CursorPosition& position,
                                                     TimePoint now);
    /// Viewer: the decoder failed; asks the host for a keyframe (rate-limited per stream).
    [[nodiscard]] Status<Error> request_keyframe(std::uint8_t stream_id, TimePoint now);
    [[nodiscard]] Status<Error> pause_stream(std::uint8_t stream_id, TimePoint now);
    /// Ends one stream for good on both sides (StreamStop); the session stays up.
    [[nodiscard]] Status<Error> stop_stream(std::uint8_t stream_id, TimePoint now);
    [[nodiscard]] Status<Error> resume_stream(std::uint8_t stream_id, TimePoint now);
    /// Host: sends the computer's sound from now on (Streaming or Paused, protocol 1.3, a viewer
    /// that plays audio; InvalidState otherwise). Calling it again switches to the new format.
    [[nodiscard]] Status<Error> start_audio(const protocol::AudioConfig& config, TimePoint now);
    /// Host: whole sample frames of interleaved PCM in [-1, 1] with `channels` channels; the
    /// first one was captured at `capture_time_us` (core clock). Encoded and sent frame by frame;
    /// dropped while no audio runs.
    [[nodiscard]] Status<Error> push_audio(std::span<const float> samples, std::uint8_t channels,
                                           std::uint64_t capture_time_us, TimePoint now);
    /// Host: no more sound (AudioStop).
    [[nodiscard]] Status<Error> stop_audio(TimePoint now);
    [[nodiscard]] Status<Error> request_mouse_control(bool enabled, TimePoint now);
    [[nodiscard]] Status<Error> set_mouse_control(bool enabled, TimePoint now,
                                                  bool allows_builtin_display = false);
    [[nodiscard]] Status<Error> leave_builtin_mouse_target(TimePoint now);
    [[nodiscard]] Status<Error> set_mouse_target_visible_bottom(std::uint8_t stream_id,
                                                                std::uint16_t y, TimePoint now);
    [[nodiscard]] Status<Error> push_mouse_event(protocol::MouseEvent event, TimePoint now);
    /// Viewer: where the platform reads the host's sound, from any thread; null on a host. It
    /// lives as long as the engine.
    [[nodiscard]] const std::shared_ptr<media::AudioPlayout>& audio_playout() const {
        return audio_playout_;
    }
    /// Asks the peer to reverse the roles (Streaming or Paused only, one request at a time).
    [[nodiscard]] Status<Error> request_role_swap(TimePoint now);
    /// Answers on_role_swap_request: Accepted closes the session with Bye (role swap); a refusal
    /// (CannotHost or Busy) keeps it running.
    [[nodiscard]] Status<Error> answer_role_swap(RoleSwapAnswer answer, TimePoint now);
    /// Sends Bye (when the channel is encrypted) and closes.
    void close(protocol::ByeReason reason, TimePoint now);
    /// Host: turns the viewer away because no virtual display is left for it. The viewer's
    /// session closes with PeerBusy; this one closes without an error. Any state before Closed.
    void refuse_busy(TimePoint now);

    [[nodiscard]] SessionState state() const { return state_; }

private:
    struct HostStream;
    struct ViewerStream;
    class ReassemblyAdapter;

    // Control channel
    void handle_frame(std::span<const std::uint8_t> payload, TimePoint now);
    void handle_message(const protocol::ControlMessage& message, TimePoint now);
    [[nodiscard]] bool is_expected(protocol::ControlType type) const;
    void handle_hello(const protocol::Hello& hello);
    void handle_handshake(const protocol::HandshakeMessage& message, TimePoint now);
    void handle_pairing_confirm(const protocol::PairingConfirm& message, TimePoint now);
    void handle_stream_control(const protocol::ControlMessage& message, TimePoint now);
    void update_streaming_state();
    void handle_media_setup(const protocol::MediaSetup& message, TimePoint now);
    void handle_stream_config(const protocol::StreamConfig& config);
    void handle_nack(const protocol::Nack& nack, TimePoint now);
    void handle_keyframe_request(const protocol::KeyframeRequest& request, TimePoint now);
    void handle_ping(const protocol::Ping& ping, TimePoint now);
    void handle_pong(const protocol::Pong& pong, TimePoint now);
    void handle_peer_error(const protocol::PeerError& error);
    void handle_role_swap(const protocol::RoleSwap& message, TimePoint now);
    void handle_receiver_report(const protocol::ReceiverReport& report);
    void handle_audio_config(const protocol::AudioConfig& config, TimePoint now);
    void handle_audio_stop();
    [[nodiscard]] bool supports_mouse_control() const;
    [[nodiscard]] std::uint8_t negotiated_mouse_capabilities() const;
    [[nodiscard]] Status<Error>
    check_mouse_cursor_position(const protocol::CursorPosition& position) const;
    [[nodiscard]] bool supports_builtin_mouse_target() const;
    [[nodiscard]] bool mouse_target_has_active_stream(const protocol::MouseEvent& event) const;
    void handle_mouse_builtin_exit(const protocol::MouseBuiltinExit& exit);
    [[nodiscard]] bool has_active_mouse_stream(std::uint8_t stream_id) const;
    void handle_mouse_request(const protocol::MouseControlRequest& request, TimePoint now);
    void handle_mouse_state(const protocol::MouseControlState& state);
    void handle_mouse_event(const protocol::MouseEvent& event, TimePoint now);
    void clear_mouse_control();
    void revoke_mouse_control(TimePoint now);
    /// The flags this side announces: "plays audio" only to a peer that knows it (1.3).
    [[nodiscard]] protocol::Capabilities announced_capabilities() const;
    [[nodiscard]] bool plays_audio() const;
    void expire_role_swap(TimePoint now);
    void send(const protocol::ControlMessage& message, TimePoint now);
    void handshake_complete(TimePoint now);
    void finish_pairing_if_agreed(TimePoint now);
    void enter_negotiation(TimePoint now);
    void start_streams_if_ready(TimePoint now);

    // Media channel
    void send_cursor_shape(const HostStream& stream);
    void deliver_cursor_shape(const protocol::CursorShapeFragment& fragment);
    void deliver_cursor_position(const protocol::CursorPosition& position, TimePoint now);
    void send_fragments(const std::vector<protocol::VideoFragment>& fragments);
    /// Sends the queued fragments whose time has come (host pacing).
    void send_paced(TimePoint now);
    /// How long `bytes` take at the pacing rate: `pacing_rate_factor` × the streams' targets.
    [[nodiscard]] Microseconds rate_limited_window(std::size_t bytes) const;
    void send_udp_hello();
    void repeat_tails(TimePoint now);
    [[nodiscard]] bool seal_and_send(const protocol::MediaPacket& packet);
    void deliver_fragment(const protocol::VideoFragment& fragment, TimePoint now);
    void deliver_audio(const protocol::AudioPacket& packet, TimePoint now);
    [[nodiscard]] std::optional<AudioStats> audio_stats(Microseconds interval);

    // Housekeeping
    void send_reports(TimePoint now);
    void publish_stats(TimePoint now);
    void fail(Error reason, std::optional<std::uint16_t> peer_error_code, TimePoint now);
    /// Closes without sending anything; the only way out when sending itself failed.
    void abort_session(std::optional<Error> reason);
    void set_state(SessionState state, std::optional<Error> reason = std::nullopt);
    void log(LogLevel level, std::string_view message);
    [[nodiscard]] static std::uint64_t micros(TimePoint now);

    SessionConfig config_;
    crypto::KeyPair identity_;
    crypto::RandomSource& random_;
    SessionObserver& observer_;
    SessionTransport& transport_;

    SessionState state_ = SessionState::Connecting;
    FrameDecoder frames_;
    std::vector<std::uint8_t> frame_buffer_;
    std::optional<crypto::HandshakeState> handshake_;
    std::optional<crypto::SessionKeys> keys_;
    std::unique_ptr<crypto::MediaSealer> sealer_;
    std::unique_ptr<crypto::MediaOpener> opener_;
    crypto::Key peer_static_{};
    bool peer_hello_received_ = false;
    std::uint8_t peer_protocol_minor_ = 0;
    protocol::Platform peer_platform_ = protocol::Platform::MacOS;
    protocol::Capabilities peer_capabilities_{};
    bool closing_ = false;

    TrustDecision trust_ = TrustDecision::Unknown;
    bool local_decision_made_ = false;
    bool local_accepted_ = false;
    bool peer_accepted_ = false;

    std::optional<TimePoint> role_swap_requested_at_; // this side asked, no answer yet
    bool role_swap_offered_ = false;                  // the peer asked, not answered yet

    std::uint32_t mouse_request_id_ = 0;
    bool mouse_requested_ = false;
    bool mouse_granted_ = false;
    bool mouse_builtin_allowed_ = false;
    bool mouse_builtin_active_ = false;
    std::optional<TimePoint> mouse_event_window_;
    unsigned mouse_events_in_window_ = 0;

    bool monitors_received_ = false; // host
    std::optional<protocol::SessionToken> session_token_;
    bool media_peer_bound_ = false; // host: UdpHello received; viewer: MediaSetup received
    std::uint64_t next_sequence_ = 0;
    std::array<std::uint8_t, protocol::kMaxDatagramSize> datagram_{};
    std::vector<protocol::VideoFragment> fragments_;

    /// A frame being sent spread over `window` from `start`; fragments come from the stream's
    /// retransmit cache, which holds the frame anyway.
    struct PacedFrame {
        std::uint8_t stream_id = 0;
        std::uint32_t frame_id = 0;
        std::uint16_t next = 0;
        std::uint16_t count = 0;
        TimePoint start;
        Microseconds window{0};
    };
    std::deque<PacedFrame> paced_;
    TimePoint paced_until_; // when the last queued frame finishes
    std::vector<protocol::CursorShapeFragment> cursor_fragments_;

    std::map<std::uint8_t, std::unique_ptr<HostStream>> host_streams_;
    std::map<std::uint8_t, std::unique_ptr<ViewerStream>> viewer_streams_;

    std::unique_ptr<media::AudioEncoder> audio_encoder_; // host, while sound is sent
    std::uint32_t next_audio_sequence_ = 0;
    std::shared_ptr<media::AudioPlayout> audio_playout_; // viewer
    std::uint64_t audio_bytes_in_window_ = 0;

    TimePoint connected_at_;
    TimePoint last_sent_;
    TimePoint last_received_;
    TimePoint next_ping_;
    TimePoint next_report_;
    TimePoint next_stats_;
    TimePoint next_stats_log_;
    TimePoint next_udp_hello_;
    std::optional<TimePoint> last_media_received_;
    std::uint32_t next_ping_id_ = 0;
    std::optional<Microseconds> rtt_;
    std::int64_t clock_offset_us_ = 0;
    ClockOffsetEstimator clock_offsets_;
    std::uint64_t datagrams_rejected_ = 0;
};

} // namespace osplay::session
