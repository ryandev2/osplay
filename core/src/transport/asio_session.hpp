#pragma once

// Runs a SessionEngine over real sockets: a TCP control connection, a UDP media socket and a
// timer, all on one I/O thread owned by the session (DEVPLAN: "core owns one I/O thread").
// Observer callbacks run on that thread. Commands may come from any thread; they are executed on
// the I/O thread in order.

#include "crypto/noise.hpp"
#include "media/access_unit.hpp"
#include "protocol/control_messages.hpp"
#include "session/session_config.hpp"
#include "session/session_engine.hpp"
#include "transport/byte_pipe.hpp"
#include "transport/usbmux.hpp"
#include "util/error.hpp"
#include "util/expected.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace osplay::transport {

struct TransportOptions {
    /// Host: UDP port to announce instead of the socket's own, when a forwarder sits in between
    /// (port forwarding; the wire-inspection tests use it to route media through a relay).
    std::optional<std::uint16_t> advertised_media_port;
    /// Host: TCP port to listen on (0: any). Reusing the previous session's port keeps an existing
    /// Bonjour advertisement right; a port that is taken falls back to any.
    std::uint16_t control_port = 0;
};

/// Where usbmuxd listens: its Unix socket (macOS), or a port on 127.0.0.1 (Windows).
struct UsbmuxAddress {
#ifdef _WIN32
    std::uint16_t port = usbmux::kWindowsServicePort;
#else
    std::string path = std::string(usbmux::kSocketPath);
#endif
};

/// An iPad on the cable (its usbmuxd device ID) and the port its Osplay listens on.
struct UsbTarget {
    std::uint32_t device_id = 0;
    std::uint16_t port = 0;
    UsbmuxAddress usbmux;
};

class AsioSession {
public:
    /// Host: listens for one viewer on an ephemeral TCP port (both IPv4 and IPv6).
    [[nodiscard]] static Expected<std::unique_ptr<AsioSession>, Error>
    create_host(session::SessionConfig config, crypto::KeyPair identity,
                crypto::RandomSource& random, session::SessionObserver& observer,
                TransportOptions options = {});

    /// Viewer: connects to the host's control port.
    [[nodiscard]] static Expected<std::unique_ptr<AsioSession>, Error>
    create_viewer(session::SessionConfig config, crypto::KeyPair identity,
                  crypto::RandomSource& random, session::SessionObserver& observer,
                  const std::string& host, std::uint16_t port);

    /// Host over a USB cable: reaches the iPad through usbmuxd and runs the session as a stream
    /// link (control and media on one stream). Ends with NETWORK when nothing listens there.
    [[nodiscard]] static Expected<std::unique_ptr<AsioSession>, Error>
    create_host_usb(session::SessionConfig config, crypto::KeyPair identity,
                    crypto::RandomSource& random, session::SessionObserver& observer,
                    const UsbTarget& target);

    /// Viewer on a USB cable: waits on the loopback port for the host's connection through
    /// usbmuxd, then runs the session as a stream link. Fails when the port is taken.
    [[nodiscard]] static Expected<std::unique_ptr<AsioSession>, Error>
    create_viewer_usb(session::SessionConfig config, crypto::KeyPair identity,
                      crypto::RandomSource& random, session::SessionObserver& observer,
                      std::uint16_t port);

    /// Host over an Android accessory (PROTOCOL.md "Android accessory links"): runs the session as
    /// a stream link on `pipe`, starting with the viewer's first bytes, so it waits without a time
    /// limit.
    [[nodiscard]] static Expected<std::unique_ptr<AsioSession>, Error>
    create_host_pipe(session::SessionConfig config, crypto::KeyPair identity,
                     crypto::RandomSource& random, session::SessionObserver& observer,
                     std::unique_ptr<BytePipe> pipe);

    /// Viewer on an Android accessory: runs the session as a stream link on `pipe` at once.
    [[nodiscard]] static Expected<std::unique_ptr<AsioSession>, Error>
    create_viewer_pipe(session::SessionConfig config, crypto::KeyPair identity,
                       crypto::RandomSource& random, session::SessionObserver& observer,
                       std::unique_ptr<BytePipe> pipe);

    /// Sends Bye if possible, closes the sockets and joins the I/O thread. Must not be called from
    /// an observer callback.
    ~AsioSession();
    AsioSession(const AsioSession&) = delete;
    AsioSession& operator=(const AsioSession&) = delete;
    AsioSession(AsioSession&&) = delete;
    AsioSession& operator=(AsioSession&&) = delete;

    /// Host: the TCP port viewers connect to (advertised over Bonjour). USB viewer: the loopback
    /// port it listens on.
    [[nodiscard]] std::uint16_t control_port() const;

    /// Host: the UDP port the media socket is bound to (before any advertised_media_port override).
    [[nodiscard]] std::uint16_t media_port() const;

    // Commands: block until the I/O thread has executed them, so results are immediate. Must not
    // be called from an observer callback.
    [[nodiscard]] Status<Error> confirm_pairing(bool accepted);
    [[nodiscard]] Status<Error>
    configure_streams(const std::vector<protocol::StreamConfig>& streams);
    [[nodiscard]] Status<Error> request_keyframe(std::uint8_t stream_id);
    [[nodiscard]] Status<Error> pause_stream(std::uint8_t stream_id);
    [[nodiscard]] Status<Error> stop_stream(std::uint8_t stream_id);
    [[nodiscard]] Status<Error> resume_stream(std::uint8_t stream_id);
    [[nodiscard]] Status<Error> request_role_swap();
    [[nodiscard]] Status<Error> answer_role_swap(session::RoleSwapAnswer answer);
    [[nodiscard]] Status<Error> start_audio(const protocol::AudioConfig& config);
    [[nodiscard]] Status<Error> stop_audio();
    [[nodiscard]] Status<Error> request_mouse_control(bool enabled);
    [[nodiscard]] Status<Error> set_mouse_control(bool enabled,
                                                  bool allows_builtin_display = false);
    [[nodiscard]] Status<Error> leave_builtin_mouse_target();
    [[nodiscard]] bool uses_local_mouse_cursor() const;
    [[nodiscard]] bool uses_mouse_cursor_shapes() const;
    [[nodiscard]] bool uses_mouse_cursor_position() const;
    [[nodiscard]] bool supports_builtin_mouse_target() const;
    [[nodiscard]] bool allows_builtin_mouse_target() const;
    [[nodiscard]] Status<Error> set_mouse_target_visible_bottom(std::uint8_t stream_id,
                                                                std::uint16_t y);
    [[nodiscard]] std::uint16_t mouse_target_visible_bottom(std::uint8_t stream_id) const;
    /// Queues a validated event without blocking a window or input callback. Backpressure drops
    /// mouse moves and revokes control if even a button event could not be preserved.
    void push_mouse_event(const protocol::MouseEvent& event);

    /// Copies the samples and queues them; returns without waiting.
    void push_audio(std::span<const float> samples, std::uint8_t channels,
                    std::uint64_t capture_time_us);
    /// Viewer: the host's sound, read from the platform's audio thread (null on a host). Safe from
    /// any thread for the session's lifetime.
    [[nodiscard]] std::shared_ptr<media::AudioPlayout> audio_playout() const;

    /// Copies the access unit and queues it; returns without waiting for the network.
    void push_access_unit(const media::AccessUnit& unit);

    /// Sends Bye and closes the connection without waiting; observers then see Closed. The
    /// I/O thread keeps running until the session is destroyed.
    void close();
    /// As close, but tells the peer this device is going to sleep (Bye reason 3).
    void close_for_sleep();
    /// Host: as close, but tells the viewer no virtual display is left for it (PeerError busy).
    void refuse_busy();

    /// Copies the shape and queues it; returns without waiting.
    void push_cursor_shape(const media::CursorShape& shape);
    void push_cursor_position(const protocol::CursorPosition& position);

    class Impl;

private:
    explicit AsioSession(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> impl_;
};

} // namespace osplay::transport
