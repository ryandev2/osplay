/*
 * Osplay core — public C API.
 *
 * This is the only public header of the shared core library. It is consumed by C++ (Windows
 * engine), Swift (through the OsplayCore clang module) and C# (through P/Invoke), so it stays
 * plain C: opaque handles, POD structs and fixed-width integers only.
 */
#ifndef OSPLAY_OSPLAY_H
#define OSPLAY_OSPLAY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Single source of truth for the core version; CMake parses these lines. */
#define OSPLAY_CORE_VERSION_MAJOR 0
#define OSPLAY_CORE_VERSION_MINOR 1
#define OSPLAY_CORE_VERSION_PATCH 0

typedef struct osplay_version {
    uint16_t major;
    uint16_t minor;
    uint16_t patch;
} osplay_version;

/* Wire protocol constants (docs/PROTOCOL.md). */
#define OSPLAY_PROTOCOL_VERSION 1
/* 1.2: tablets; 1.3: audio; 1.4: mouse forwarding; 1.5: scoped mouse extensions. */
#define OSPLAY_PROTOCOL_MINOR 7
#define OSPLAY_MOUSE_DRAG_HANDOFF_PROTOCOL_MINOR 7
#define OSPLAY_MAX_CONTROL_MESSAGE_SIZE 4096
#define OSPLAY_MAX_MEDIA_PLAINTEXT_SIZE 1184

/*
 * Result of every core call. Values are stable and documented in docs/PROTOCOL.md ("Error codes");
 * new codes are only ever appended. Platforms map them to localized messages; core never produces
 * user-facing text.
 */
/*
 * Plain C enums: this header is consumed from C, Swift and C#. Each ends with a *_MAX_ENUM value
 * so the C++ side can receive any 32-bit value from a binding without undefined behaviour; it is
 * never a valid argument or result.
 */
/* NOLINTBEGIN(cppcoreguidelines-use-enum-class,performance-enum-size) */
typedef enum osplay_result {
    OSPLAY_OK = 0,
    OSPLAY_ERROR_INVALID_ARGUMENT = 1,
    OSPLAY_ERROR_BUFFER_TOO_SMALL = 2,
    OSPLAY_ERROR_TRUNCATED = 3,
    OSPLAY_ERROR_BAD_MAGIC = 4,
    OSPLAY_ERROR_UNSUPPORTED_VERSION = 5,
    OSPLAY_ERROR_UNKNOWN_TYPE = 6,
    OSPLAY_ERROR_TRAILING_BYTES = 7,
    OSPLAY_ERROR_VALUE_OUT_OF_RANGE = 8,
    OSPLAY_ERROR_INVALID_STRING = 9,
    OSPLAY_ERROR_TOO_LARGE = 10,
    OSPLAY_ERROR_DECRYPTION_FAILED = 11,
    OSPLAY_ERROR_HANDSHAKE_OUT_OF_ORDER = 12,
    OSPLAY_ERROR_REPLAYED = 13,
    OSPLAY_ERROR_NONCE_EXHAUSTED = 14,
    OSPLAY_ERROR_INVALID_KEY = 15,
    OSPLAY_ERROR_RANDOM_UNAVAILABLE = 16,
    OSPLAY_ERROR_TIMED_OUT = 17,
    OSPLAY_ERROR_CONNECTION_CLOSED = 18,
    OSPLAY_ERROR_PEER_ERROR = 19,
    OSPLAY_ERROR_UNEXPECTED_MESSAGE = 20,
    OSPLAY_ERROR_NOT_TRUSTED = 21,
    OSPLAY_ERROR_PAIRING_REJECTED = 22,
    OSPLAY_ERROR_PEER_BUSY = 23,
    OSPLAY_ERROR_INVALID_STATE = 24,
    OSPLAY_ERROR_NETWORK = 25,
    OSPLAY_ERROR_INTERNAL = 26,
    OSPLAY_ERROR_PEER_SLEEPING = 27, /* the peer closed because it is going to sleep */
    OSPLAY_RESULT_MAX_ENUM = 0x7FFFFFFF
} osplay_result;

typedef enum osplay_wire_kind {
    OSPLAY_WIRE_CONTROL_MESSAGE = 1, /* one control message, without the TCP length prefix */
    OSPLAY_WIRE_MEDIA_PACKET = 2,    /* one plaintext media packet, without the AEAD tag */
    OSPLAY_WIRE_KIND_MAX_ENUM = 0x7FFFFFFF
} osplay_wire_kind;
/* NOLINTEND(cppcoreguidelines-use-enum-class,performance-enum-size) */

#define OSPLAY_KEY_SIZE 32
#define OSPLAY_DEVICE_ID_SIZE 16

/*
 * Cryptographically secure random bytes from the platform (SecRandomCopyBytes on macOS,
 * BCryptGenRandom on Windows). `fill` writes exactly `length` bytes and returns OSPLAY_OK, or
 * returns any other code to report failure. It may be called from any thread.
 */
typedef struct osplay_random_source {
    osplay_result (*fill)(void* context, uint8_t* buffer, size_t length);
    void* context;
} osplay_random_source;

/*
 * Version of the core library that is actually linked. Comparing it with the
 * OSPLAY_CORE_VERSION_* macros seen at compile time detects header/library mismatches.
 * Thread-safe; may be called from any thread.
 */
osplay_version osplay_core_version(void);

/*
 * The core's monotonic clock in microseconds: the time base of osplay_access_unit.capture_time_us
 * and of the session's clock offset. It keeps counting while the computer sleeps, unlike some
 * platform media clocks (e.g. CMClock's host time on macOS), so platforms convert capture times
 * to it: capture_time_us = osplay_clock_microseconds() - (media clock now - capture time).
 * Thread-safe.
 */
uint64_t osplay_clock_microseconds(void);

/*
 * The size a host streams a monitor at (DEVPLAN Phase 13c): the monitor fitted inside
 * max_width × max_height with its aspect ratio kept, the longer side against the box's longer
 * side (so portrait monitors fit too), never larger than the monitor or than a stream may be,
 * both sides even. max_width = max_height = 0 means no limit (the monitor's own size).
 * OSPLAY_ERROR_INVALID_ARGUMENT for a zero monitor side or a NULL output. Pure and thread-safe.
 */
osplay_result osplay_fit_stream_size(uint32_t monitor_width, uint32_t monitor_height,
                                     uint32_t max_width, uint32_t max_height, uint32_t* out_width,
                                     uint32_t* out_height);

/*
 * Protocol diagnostics. Both functions are pure and thread-safe; `data` may be NULL only when
 * `length` is 0.
 *
 * osplay_protocol_validate decodes one message or packet with every check the session applies and
 * writes its type (PROTOCOL.md type value) to `out_type`.
 */
osplay_result osplay_protocol_validate(osplay_wire_kind kind, const uint8_t* data, size_t length,
                                       uint8_t* out_type);

/*
 * Device identity: a static X25519 key pair. Platforms store the 32-byte secret (Keychain, DPAPI);
 * core never persists it. All buffers are OSPLAY_KEY_SIZE bytes unless stated otherwise.
 *
 * osplay_identity_generate creates a new key pair from `random`.
 */
osplay_result osplay_identity_generate(const osplay_random_source* random, uint8_t* secret_key,
                                       uint8_t* public_key);

/* Validates a stored secret (an all-zero secret is rejected) and derives its public key. */
osplay_result osplay_identity_public_key(const uint8_t* secret_key, uint8_t* public_key);

/* The device ID advertised over Bonjour (OSPLAY_DEVICE_ID_SIZE bytes, see PROTOCOL.md). */
osplay_result osplay_identity_device_id(const uint8_t* public_key, uint8_t* device_id);

/*
 * Decodes and re-encodes. Encoding is canonical, so a valid input comes back byte for byte.
 * Writes the encoded size to `out_length`; fails with OSPLAY_ERROR_BUFFER_TOO_SMALL if `capacity`
 * is not enough.
 */
osplay_result osplay_protocol_reencode(osplay_wire_kind kind, const uint8_t* data, size_t length,
                                       uint8_t* out, size_t capacity, size_t* out_length);

/*
 * Sessions (docs/PROTOCOL.md "Session flow"). A session is one host and one viewer over a TCP
 * control connection and a UDP media socket (or, on a USB cable, one stream carrying both), driven
 * by one I/O thread owned by the session.
 *
 * Threading: every callback runs on that I/O thread, must return quickly and must not call
 * osplay_session_destroy. The command functions may be called from any thread except a callback;
 * they wait (at most 5 s) until the I/O thread has executed them. Pointers passed to callbacks are
 * valid only for the duration of the call; copy what you keep.
 */
/* NOLINTBEGIN(cppcoreguidelines-use-enum-class,performance-enum-size) */
typedef enum osplay_session_state {
    OSPLAY_SESSION_CONNECTING = 1,
    OSPLAY_SESSION_HANDSHAKING = 2,
    OSPLAY_SESSION_AWAITING_PAIRING = 3,
    OSPLAY_SESSION_NEGOTIATING = 4,
    OSPLAY_SESSION_STREAMING = 5,
    OSPLAY_SESSION_PAUSED = 6,
    OSPLAY_SESSION_CLOSED = 7,
    OSPLAY_SESSION_STATE_MAX_ENUM = 0x7FFFFFFF
} osplay_session_state;

typedef enum osplay_trust {
    OSPLAY_TRUST_TRUSTED = 1, /* known key: no pairing code */
    OSPLAY_TRUST_UNKNOWN = 2, /* first contact: show the pairing code */
    OSPLAY_TRUST_BLOCKED = 3, /* refuse the session */
    OSPLAY_TRUST_MAX_ENUM = 0x7FFFFFFF
} osplay_trust;

typedef enum osplay_log_level {
    OSPLAY_LOG_DEBUG = 1,
    OSPLAY_LOG_INFO = 2,
    OSPLAY_LOG_WARNING = 3,
    OSPLAY_LOG_ERROR = 4,
    OSPLAY_LOG_LEVEL_MAX_ENUM = 0x7FFFFFFF
} osplay_log_level;

typedef enum osplay_platform {
    OSPLAY_PLATFORM_MACOS = 1,
    OSPLAY_PLATFORM_WINDOWS = 2,
    OSPLAY_PLATFORM_IPADOS = 3,  /* protocol 1.2 */
    OSPLAY_PLATFORM_ANDROID = 4, /* protocol 1.2 */
    OSPLAY_PLATFORM_MAX_ENUM = 0x7FFFFFFF
} osplay_platform;

typedef enum osplay_h264_profile {
    OSPLAY_H264_BASELINE = 66,
    OSPLAY_H264_MAIN = 77,
    OSPLAY_H264_HIGH = 100,
    OSPLAY_H264_PROFILE_MAX_ENUM = 0x7FFFFFFF
} osplay_h264_profile;

typedef enum osplay_cursor_mode {
    OSPLAY_CURSOR_IN_VIDEO = 0,
    OSPLAY_CURSOR_SEPARATE = 1,
    OSPLAY_CURSOR_MODE_MAX_ENUM = 0x7FFFFFFF
} osplay_cursor_mode;
/* NOLINTEND(cppcoreguidelines-use-enum-class,performance-enum-size) */

/*
 * Discovery (PROTOCOL.md "Discovery"): the Bonjour TXT record, so both platforms' DNS-SD code
 * shares one format and one set of checks. Pure and thread-safe.
 */
#define OSPLAY_SERVICE_TYPE "_osplay._tcp"
#define OSPLAY_TXT_KEY_PROTOCOL_VERSION "pv"
#define OSPLAY_TXT_KEY_NAME "name"
#define OSPLAY_TXT_KEY_DEVICE_ID "id"
#define OSPLAY_TXT_KEY_ROLES "roles"
#define OSPLAY_TXT_KEY_OS "os"
#define OSPLAY_TXT_KEY_PROTOCOL_MINOR "pm" /* protocol 1.2; absent from Osplay 0.1 records */
#define OSPLAY_TXT_VALUE_SIZE 65           /* the longest value (the 64-byte name) and its NUL */
#define OSPLAY_ROLE_HOST 1U
#define OSPLAY_ROLE_VIEWER 2U

typedef struct osplay_advertisement {
    uint32_t protocol_version; /* OSPLAY_PROTOCOL_VERSION when advertising */
    osplay_platform platform;
    uint8_t roles; /* OSPLAY_ROLE_* bits, at least one */
    /* OSPLAY_PROTOCOL_MINOR when advertising; 0 in a peer's record without "pm" (Osplay 0.1,
     * which refuses the iPadOS and Android platforms). */
    uint8_t protocol_minor;
    uint8_t device_id[OSPLAY_DEVICE_ID_SIZE];
    char name[OSPLAY_TXT_VALUE_SIZE]; /* NUL-terminated UTF-8, 1 to 64 bytes */
} osplay_advertisement;

/* NUL-terminated TXT values; a key missing from a peer's record is an empty string. */
typedef struct osplay_txt_record {
    char protocol_version[OSPLAY_TXT_VALUE_SIZE];
    char name[OSPLAY_TXT_VALUE_SIZE];
    char device_id[OSPLAY_TXT_VALUE_SIZE];
    char roles[OSPLAY_TXT_VALUE_SIZE];
    char os[OSPLAY_TXT_VALUE_SIZE];
    char protocol_minor[OSPLAY_TXT_VALUE_SIZE];
} osplay_txt_record;

osplay_result osplay_advertisement_to_txt(const osplay_advertisement* advertisement,
                                          osplay_txt_record* out_record);

/* A peer's record. A different protocol version is returned, not refused, so the UI can tell the
 * user to update the other device. */
osplay_result osplay_advertisement_from_txt(const osplay_txt_record* record,
                                            osplay_advertisement* out_advertisement);

#define OSPLAY_CODEC_H264_ANNEX_B 1u /* osplay_capabilities.codecs bit */
#define OSPLAY_MAX_STRING_BYTES 64   /* UTF-8 bytes in a device or monitor name */
#define OSPLAY_MAX_MONITORS 4
#define OSPLAY_MAX_STREAMS 4

/* Strings are NUL-terminated UTF-8 without control characters. */
typedef struct osplay_monitor {
    uint8_t monitor_id;
    uint16_t width_px;
    uint16_t height_px;
    uint32_t refresh_millihertz;
    uint16_t physical_width_mm;
    uint16_t physical_height_mm;
    uint16_t scale_percent;
    const char* name;
} osplay_monitor;

/* This viewer understands cursor shapes and positions sent outside the video. */
#define OSPLAY_CAPABILITY_SENDS_CURSOR 1u
#define OSPLAY_CAPABILITY_RENDERS_CURSOR 2u

/* osplay_capabilities.flags bit (protocol 1.3): this viewer plays the host's sound. The core
 * announces it only to peers of protocol 1.3 or later. */
#define OSPLAY_CAPABILITY_PLAYS_AUDIO 4u
#define OSPLAY_CAPABILITY_MOUSE_CONTROL 8u
#define OSPLAY_CAPABILITY_LOCAL_MOUSE_CURSOR 16u
#define OSPLAY_CAPABILITY_BUILTIN_MOUSE_TARGET 32u
#define OSPLAY_CAPABILITY_MOUSE_CURSOR_POSITION 64u
#define OSPLAY_BUILTIN_MOUSE_TARGET 255u
#define OSPLAY_MAX_RELATIVE_MOUSE_DELTA 4096

typedef struct osplay_capabilities {
    uint32_t codecs; /* OSPLAY_CODEC_* bits */
    uint8_t max_streams;
    uint8_t flags; /* OSPLAY_CAPABILITY_* bits */
    uint16_t max_width;
    uint16_t max_height;
    uint16_t max_refresh_hz;
} osplay_capabilities;

typedef struct osplay_session_config {
    osplay_platform platform;
    const char* device_name;
    osplay_capabilities capabilities;
    const osplay_monitor* monitors; /* viewer: the monitors it offers; host: NULL */
    size_t monitor_count;
    /* Host: TCP port to listen on, 0 for any. Pass the previous session's port when listening
     * again, so an existing Bonjour advertisement stays right; a taken port falls back to any. */
    uint16_t control_port;
} osplay_session_config;

typedef struct osplay_stream_config {
    uint8_t stream_id;
    uint8_t monitor_id;
    uint16_t width;
    uint16_t height;
    uint32_t refresh_millihertz;
    osplay_h264_profile profile; /* the codec is H.264 Annex B in protocol v1 */
    osplay_cursor_mode cursor_mode;
    uint32_t bitrate_kbps;
} osplay_stream_config;

/* One encoded frame. `frame_id` is set by the viewer callback and ignored when pushing. */
typedef struct osplay_access_unit {
    uint8_t stream_id;
    uint8_t keyframe;     /* 0 or 1 */
    uint8_t codec_config; /* 1 if the unit carries SPS/PPS; requires keyframe */
    uint32_t frame_id;
    uint64_t capture_time_us; /* host's osplay_clock_microseconds() time base */
    const uint8_t* data;
    size_t length;
} osplay_access_unit;

/* A cursor image: premultiplied BGRA, rows top to bottom, no padding (width × height × 4 bytes). */
typedef struct osplay_cursor_shape {
    uint8_t stream_id;
    uint32_t shape_id; /* changes whenever the image changes */
    uint16_t width;    /* 1–256 */
    uint16_t height;   /* 1–256 */
    uint16_t hotspot_x;
    uint16_t hotspot_y;
    const uint8_t* bgra;
    size_t length;
} osplay_cursor_shape;

typedef struct osplay_cursor_position {
    uint8_t stream_id;
    uint8_t visible; /* 0 or 1 */
    uint32_t shape_id;
    int32_t x; /* hotspot in stream pixels; may lie outside the stream */
    int32_t y;
    uint64_t capture_time_us; /* osplay_clock_microseconds() time base */
} osplay_cursor_position;

typedef struct osplay_stream_stats {
    uint8_t stream_id;
    uint16_t loss_permille;
    uint32_t frames_per_second;
    uint32_t bitrate_kbps;
    uint32_t latency_us; /* viewer: capture to delivery; 0 if unknown */
    uint64_t frames_dropped;
    uint64_t retransmitted_fragments;
    uint64_t keyframe_requests;
} osplay_stream_stats;

/*
 * Sound (protocol 1.3): Opus at 48 kHz. PCM is interleaved 32-bit float in [-1, 1]; a sample
 * frame holds one sample per channel.
 */
#define OSPLAY_AUDIO_SAMPLE_RATE 48000
typedef struct osplay_audio_config {
    uint32_t sample_rate_hz;    /* OSPLAY_AUDIO_SAMPLE_RATE */
    uint8_t channels;           /* 1 or 2 */
    uint16_t frame_duration_us; /* 2500, 5000, 10000, 20000, 40000 or 60000 */
    uint16_t bitrate_kbps;      /* 6–510 */
} osplay_audio_config;
/* Counters are totals since the host's latest osplay_session_start_audio. */
typedef struct osplay_audio_stats {
    uint32_t bitrate_kbps;
    uint32_t buffered_us; /* viewer: the reserve held against network jitter */
    uint32_t target_us;   /* viewer: the reserve it aims for (grows after it ran dry) */
    /* Viewer: capture to the latest osplay_session_read_audio, using the clock offset; 0 if
     * unknown. The device's own output latency comes on top. */
    uint32_t latency_us;
    uint64_t concealed_frames;
    uint64_t late_packets;
    uint64_t underruns;
} osplay_audio_stats;
typedef struct osplay_session_stats {
    uint32_t rtt_us;
    int64_t clock_offset_us; /* peer clock minus local clock */
    uint64_t datagrams_rejected;
    const osplay_stream_stats* streams;
    size_t stream_count;
    const osplay_audio_stats* audio; /* NULL while the host sends no sound */
} osplay_session_stats;

typedef struct osplay_peer_info {
    osplay_platform platform;
    uint8_t protocol_minor;
    const char* device_name;
} osplay_peer_info;

/*
 * `on_state` and `on_trust_query` are required; any other member may be NULL. Keys are
 * OSPLAY_KEY_SIZE bytes.
 */
/* NOLINTBEGIN(cppcoreguidelines-use-enum-class,performance-enum-size): plain C */
/* The outcome of a role swap request (osplay_session_request_role_swap). */
typedef enum osplay_role_swap_answer {
    OSPLAY_ROLE_SWAP_ACCEPTED = 1,
    OSPLAY_ROLE_SWAP_CANNOT_HOST = 2, /* the other side lacks a permission, driver or service */
    OSPLAY_ROLE_SWAP_BUSY = 3,        /* the other side cannot swap right now */
    OSPLAY_ROLE_SWAP_NO_ANSWER = 4,   /* no answer within 10 s (reported locally only) */
    OSPLAY_ROLE_SWAP_ANSWER_MAX_ENUM = 0x7FFFFFFF
} osplay_role_swap_answer;
/* NOLINTEND(cppcoreguidelines-use-enum-class,performance-enum-size) */

/* Viewer mouse input: only from the active presentation, after a host grant. */
/* NOLINTBEGIN(cppcoreguidelines-use-enum-class,performance-enum-size) */
typedef enum osplay_mouse_event_kind {
    OSPLAY_MOUSE_MOVE = 0,
    OSPLAY_MOUSE_BUTTON_DOWN = 1,
    OSPLAY_MOUSE_BUTTON_UP = 2,
    OSPLAY_MOUSE_SCROLL = 3,
    OSPLAY_MOUSE_ENTER_BUILTIN = 4,
    OSPLAY_MOUSE_EVENT_KIND_MAX_ENUM = 0x7FFFFFFF
} osplay_mouse_event_kind;
/* NOLINTEND(cppcoreguidelines-use-enum-class,performance-enum-size) */

typedef struct osplay_mouse_event {
    uint8_t stream_id;
    osplay_mouse_event_kind kind;
    /* Stream target: 0–65535 across the presented frame. Enter built-in: x is the normalized
     * starting position and y is zero. Built-in motion: signed 16-bit pixel delta bit patterns.
     * Built-in button and scroll events have x and y zero. */
    uint16_t x;
    uint16_t y;
    uint8_t button; /* Left, right, middle, extra 1 or extra 2 (0 through 4). */
    int16_t wheel_x;
    int16_t wheel_y;
} osplay_mouse_event;

typedef struct osplay_session_callbacks {
    void* context;
    /* `reason` is OSPLAY_OK unless the session closed because of an error. */
    void (*on_state)(void* context, osplay_session_state state, osplay_result reason);
    void (*on_peer)(void* context, const osplay_peer_info* peer);
    /* Answer from memory: the I/O thread waits for it. */
    osplay_trust (*on_trust_query)(void* context, const uint8_t* peer_public_key);
    /* First pairing: show `code` (6 digits), then call osplay_session_confirm_pairing. */
    void (*on_pairing_code)(void* context, uint32_t code, const uint8_t* peer_public_key);
    /* Both users accepted: store the key as trusted. */
    void (*on_paired)(void* context, const uint8_t* peer_public_key);
    /* Host: the viewer's monitors and what it can decode (max_width, max_height, max_refresh_hz;
     * 0 means no limit); answer with osplay_session_configure_streams, every stream fitted inside
     * those limits (osplay_fit_stream_size). */
    void (*on_viewer_monitors)(void* context, const osplay_monitor* monitors, size_t count,
                               const osplay_capabilities* viewer);
    /* Viewer: a stream the host is about to send. */
    void (*on_stream_config)(void* context, const osplay_stream_config* config);
    /* Host: encode a keyframe for this stream next. */
    void (*on_keyframe_request)(void* context, uint8_t stream_id);
    /* Viewer: a complete frame, in order. */
    void (*on_access_unit)(void* context, const osplay_access_unit* unit);
    void (*on_stats)(void* context, const osplay_session_stats* stats);
    void (*on_log)(void* context, osplay_log_level level, const char* message);
    /* Viewer: a complete cursor image, for streams with separate cursor mode. */
    void (*on_cursor_shape)(void* context, const osplay_cursor_shape* shape);
    /* Viewer: the newest cursor position; older ones are dropped. */
    void (*on_cursor_position)(void* context, const osplay_cursor_position* position);
    /* The peer stopped a stream for good (e.g. the viewer's monitor was unplugged). */
    void (*on_stream_stopped)(void* context, uint8_t stream_id);
    /* The peer asks to reverse the roles: answer with osplay_session_answer_role_swap, not from
     * this callback. Without it requests go unanswered (the peer sees NO_ANSWER). The key names the
     * peer to reconnect to after the swap. */
    void (*on_role_swap_request)(void* context, const uint8_t* peer_public_key);
    /* The answer to osplay_session_request_role_swap. After ACCEPTED the peer closes the session
     * (CLOSED with OSPLAY_OK); this side then hosts if it was the viewer and views if it hosted. */
    void (*on_role_swap_answer)(void* context, osplay_role_swap_answer answer,
                                const uint8_t* peer_public_key);
    /* Host: the link to the viewer changed; encode this stream at `bitrate_kbps` from now on
     * (never above the configured bitrate). */
    void (*on_bitrate_target)(void* context, uint8_t stream_id, uint32_t bitrate_kbps);
    /* Viewer: the host sends sound in this format from now on; open the audio device and fill it
     * with osplay_session_read_audio. Comes again when the format changes. */
    void (*on_audio_config)(void* context, const osplay_audio_config* config);
    /* Viewer: the host stopped sending sound; close the audio device. */
    void (*on_audio_stopped)(void* context);
    /* Host: show a local confirmation for true, and dismiss it for false. Enabling the
     * advertised capability requires all three mouse callbacks on a Mac host. */
    void (*on_mouse_control_requested)(void* context, bool enabled);
    /* Both: the grant became active or ended. Use false to release held buttons. */
    void (*on_mouse_control_changed)(void* context, bool enabled);
    /* Host: validated pointer input on a stream, while a grant is active. */
    void (*on_mouse_event)(void* context, const osplay_mouse_event* event);
    /* Windows viewer: the Mac ended the relative handoff, with shared-display consent intact. */
    void (*on_mouse_builtin_exit)(void* context);
} osplay_session_callbacks;

typedef struct osplay_session osplay_session;

/*
 * Creates a host session listening for one viewer on an ephemeral TCP port (IPv4 and IPv6).
 * `secret_key` is the device identity. `random` and `callbacks` are copied; their contexts must
 * outlive the session.
 */
osplay_result osplay_host_session_create(const osplay_session_config* config,
                                         const uint8_t* secret_key,
                                         const osplay_random_source* random,
                                         const osplay_session_callbacks* callbacks,
                                         osplay_session** out_session);

/* Creates a viewer session connecting to `host` (name or address) on `port`. */
osplay_result osplay_viewer_session_create(const osplay_session_config* config,
                                           const uint8_t* secret_key,
                                           const osplay_random_source* random,
                                           const osplay_session_callbacks* callbacks,
                                           const char* host, uint16_t port,
                                           osplay_session** out_session);

/*
 * USB (PROTOCOL.md "Stream links"): an iPad on a cable is reached through usbmuxd, part of macOS;
 * on Windows the Apple Mobile Device Service (Apple Devices or iTunes) provides it. The iPad's
 * Osplay listens on OSPLAY_USB_PORT on its loopback interface and the host connects to it, so the
 * connection runs from host to viewer while the session roles stay the same. Control and media
 * share that one stream.
 */
#define OSPLAY_USB_PORT 41847

/* Host: connects through usbmuxd to `port` on device `device_id` (from osplay_usb_callbacks). The
 * session ends with OSPLAY_ERROR_NETWORK when nothing listens there (Osplay is not open on the
 * iPad) or usbmuxd is missing; try again later. config->control_port is ignored. */
osplay_result osplay_host_session_create_usb(const osplay_session_config* config,
                                             const uint8_t* secret_key,
                                             const osplay_random_source* random,
                                             const osplay_session_callbacks* callbacks,
                                             uint32_t device_id, uint16_t port,
                                             osplay_session** out_session);

/* Viewer: waits on `port` of the loopback interface for a host on the cable, without a time
 * limit. Fails with OSPLAY_ERROR_NETWORK when the port is taken. config->control_port is ignored.
 */
osplay_result osplay_viewer_session_create_usb(const osplay_session_config* config,
                                               const uint8_t* secret_key,
                                               const osplay_random_source* random,
                                               const osplay_session_callbacks* callbacks,
                                               uint16_t port, osplay_session** out_session);

/*
 * Android over a USB cable (PROTOCOL.md "Android accessory links"): the computer switches the
 * device into Android Open Accessory mode with osplay_aoa_switch, the device comes back as an
 * accessory (osplay_aoa_is_accessory) and Osplay on it opens that accessory. The session runs as a
 * stream link over the accessory's two bulk endpoints; the viewer speaks first.
 */

/* A blocking pipe over the accessory's bulk endpoints, which the platform provides to a host. */
typedef struct osplay_byte_pipe {
    void* context;
    /* Blocks until bytes arrive on the IN endpoint and stores their count; a zero-length packet
     * may store 0. Returns OSPLAY_OK, or an error once the cable is gone or after cancel. */
    osplay_result (*read)(void* context, uint8_t* buffer, size_t capacity, size_t* out_size);
    /* Blocks until some of `data` is sent on the OUT endpoint and stores how much. */
    osplay_result (*write)(void* context, const uint8_t* data, size_t size, size_t* out_written);
    /* Unblocks read and write for good. Called once, from any thread, while they may run. */
    void (*cancel)(void* context);
    /* Called once, after read and write have returned for the last time; also when creating the
     * session fails. It may come from another thread and after osplay_session_destroy. */
    void (*release)(void* context);
} osplay_byte_pipe;

/* Host: runs a session over `pipe` (copied), starting with the viewer's first bytes, so it waits
 * without a time limit. config->control_port is ignored. */
osplay_result osplay_host_session_create_accessory(const osplay_session_config* config,
                                                   const uint8_t* secret_key,
                                                   const osplay_random_source* random,
                                                   const osplay_session_callbacks* callbacks,
                                                   const osplay_byte_pipe* pipe,
                                                   osplay_session** out_session);

/* Viewer (Android): runs a session at once on the accessory's file descriptor (from
 * UsbManager.openAccessory), which the core then owns and closes, also when this fails. Not on
 * Windows (OSPLAY_ERROR_INVALID_ARGUMENT). config->control_port is ignored. */
osplay_result osplay_viewer_session_create_accessory(const osplay_session_config* config,
                                                     const uint8_t* secret_key,
                                                     const osplay_random_source* random,
                                                     const osplay_session_callbacks* callbacks,
                                                     int fd, osplay_session** out_session);

/* One control transfer on endpoint 0, done by the platform. `data` holds `length` bytes: sent for
 * an OUT request (request_type bit 7 clear), filled for an IN request. Stores how many bytes the
 * data stage moved. */
typedef osplay_result (*osplay_usb_control_transfer)(void* context, uint8_t request_type,
                                                     uint8_t request, uint16_t value,
                                                     uint16_t index, uint8_t* data, uint16_t length,
                                                     uint16_t* out_transferred);

/* Switches an Android device into accessory mode with Osplay's identity: asks for the AOA
 * protocol, sends the identity strings and START. The device then leaves the bus and comes back
 * as an accessory. OSPLAY_ERROR_UNSUPPORTED_VERSION when the device answers without AOA (not
 * Android); a failed transfer's own result otherwise. */
osplay_result osplay_aoa_switch(void* context, osplay_usb_control_transfer transfer);

/* 1 when the USB IDs are those of an Android device in accessory mode, else 0. */
uint8_t osplay_aoa_is_accessory(uint16_t vendor_id, uint16_t product_id);

/*
 * Sends Bye and closes the connection without waiting; on_state then reports CLOSED. Unlike
 * osplay_session_destroy it may be called from a callback. Later commands fail with
 * OSPLAY_ERROR_INVALID_STATE.
 */
osplay_result osplay_session_close(osplay_session* session);

/* Like osplay_session_close, but tells the peer this device is going to sleep (the peer's session
 * closes with OSPLAY_ERROR_PEER_SLEEPING, so it can wait for this device to come back). */
osplay_result osplay_session_close_for_sleep(osplay_session* session);

/* Host: like osplay_session_close, but tells the viewer this host has no virtual display left for
 * it (the viewer's session closes with OSPLAY_ERROR_PEER_BUSY; this one closes without an error).
 * Works in any state, also before pairing. */
osplay_result osplay_session_refuse_busy(osplay_session* session);

/* Sends Bye when possible, closes the sockets and joins the I/O thread. NULL is ignored. */
void osplay_session_destroy(osplay_session* session);

/* Host: the TCP port to advertise over Bonjour. USB viewer: the loopback port it listens on. */
osplay_result osplay_session_control_port(const osplay_session* session, uint16_t* out_port);

/* Answers on_pairing_code with the local user's decision (`accepted` is 0 or 1). */
osplay_result osplay_session_confirm_pairing(osplay_session* session, uint8_t accepted);

/* Host: starts one stream per config, once, after on_viewer_monitors. */
osplay_result osplay_session_configure_streams(osplay_session* session,
                                               const osplay_stream_config* streams, size_t count);

/*
 * Host: queues one encoded frame and returns without waiting for the network. The data is
 * copied. Frames for a paused stream, or pushed before streaming starts, are dropped.
 */
osplay_result osplay_session_push_access_unit(osplay_session* session,
                                              const osplay_access_unit* unit);

/*
 * Host: a new cursor image (copied); it is sent now and again after every keyframe, so viewers
 * that join late or lose packets recover it.
 */
osplay_result osplay_session_push_cursor_shape(osplay_session* session,
                                               const osplay_cursor_shape* shape);

/* Host: where the cursor is; send at most at the stream's refresh rate. Not retransmitted. */
osplay_result osplay_session_push_cursor_position(osplay_session* session,
                                                  const osplay_cursor_position* position);

/* Viewer: the decoder failed; asks the host for a keyframe. Rate-limited per stream. */
osplay_result osplay_session_request_keyframe(osplay_session* session, uint8_t stream_id);

osplay_result osplay_session_pause_stream(osplay_session* session, uint8_t stream_id);

/* Ends one stream for good on both sides (the peer's on_stream_stopped); the session stays up. */
osplay_result osplay_session_stop_stream(osplay_session* session, uint8_t stream_id);
osplay_result osplay_session_resume_stream(osplay_session* session, uint8_t stream_id);

/* Asks the peer to reverse the roles (streaming or paused only, one request at a time). The answer
 * arrives in on_role_swap_answer. */
osplay_result osplay_session_request_role_swap(osplay_session* session);

/* Answers on_role_swap_request: ACCEPTED sends the acceptance and closes the session; CANNOT_HOST
 * or BUSY refuses and keeps it running. */
osplay_result osplay_session_answer_role_swap(osplay_session* session,
                                              osplay_role_swap_answer answer);

/*
 * Host: sends the computer's sound to the viewer from now on, once the session is streaming.
 * OSPLAY_ERROR_INVALID_STATE when the viewer does not play sound (its capabilities in
 * on_viewer_monitors lack OSPLAY_CAPABILITY_PLAYS_AUDIO); OSPLAY_ERROR_INVALID_ARGUMENT for a
 * config outside the ranges above. Calling it again switches to the new format.
 */
osplay_result osplay_session_start_audio(osplay_session* session,
                                         const osplay_audio_config* config);
/*
 * Host: `frames` sample frames of `channels` channels (the started config's), the first captured at
 * `capture_time_us` (osplay_clock_microseconds() time base). Copied and queued; returns without
 * waiting. Encoded in frames of the config's duration; dropped while no sound is started.
 */
osplay_result osplay_session_push_audio(osplay_session* session, const float* samples,
                                        size_t frames, uint8_t channels, uint64_t capture_time_us);
/* Windows viewer: request or cancel mouse control. An old peer returns UNSUPPORTED_VERSION. */
osplay_result osplay_session_request_mouse_control(osplay_session* session, bool enabled);
/* Mac host: grant, reject or revoke mouse control. A grant requires a pending viewer request. */
osplay_result osplay_session_set_mouse_control(osplay_session* session, bool enabled);
/* Mac host: like set_mouse_control, with an explicit built-in-display scope for this grant. */
osplay_result osplay_session_set_mouse_control_with_builtin(osplay_session* session, bool enabled,
                                                            bool allows_builtin_display);
/* Mac host: returns control to the shared displays without revoking the current grant. */
osplay_result osplay_session_leave_builtin_mouse_target(osplay_session* session);
/* Nonblocking queries. The built-in scope is only allowed after the Mac grants it. */
bool osplay_session_uses_local_mouse_cursor(osplay_session* session);
bool osplay_session_uses_mouse_cursor_shapes(osplay_session* session);
/* With an active mouse grant, CursorPosition uses normalized coordinates, or -1/-1 for style only.
 */
bool osplay_session_uses_mouse_cursor_position(osplay_session* session);
bool osplay_session_supports_builtin_mouse_target(osplay_session* session);
bool osplay_session_allows_builtin_mouse_target(osplay_session* session);
/// Publishes the last usable Y coordinate on an active viewer stream (1 ... 65535).
osplay_result osplay_session_set_mouse_target_visible_bottom(osplay_session* session,
                                                             uint8_t stream_id, uint16_t y);
/// A nonblocking viewer query. Defaults to 65535 for an unreported stream.
uint16_t osplay_session_mouse_target_visible_bottom(osplay_session* session, uint8_t stream_id);
/* Windows viewer: queues a validated mouse event without blocking. The engine drops input
 * without a current grant. A stalled queue may drop moves or revoke the grant. */
osplay_result osplay_session_push_mouse_event(osplay_session* session,
                                              const osplay_mouse_event* event);
/* Host: stops sending sound (the viewer's on_audio_stopped). */
osplay_result osplay_session_stop_audio(osplay_session* session);
/*
 * Viewer: fills `out` with `frames` sample frames of `channels` channels of the host's sound. Call
 * it from the audio device's own thread, whenever the device wants samples: it never waits for the
 * network, and the jitter buffer behind it follows the device's clock. It writes silence while no
 * sound is configured, while the reserve refills after a stall (after a short fade), and when
 * `channels` differs from the config. Stores the host capture time of the first decoded sample in
 * `out_capture_time_us` (may be NULL), or 0 if no decoded samples played. Stop the device before
 * osplay_session_destroy.
 */
osplay_result osplay_session_read_audio(osplay_session* session, float* out, size_t frames,
                                        uint8_t channels, uint64_t* out_capture_time_us);
/*
 * The iPads on a USB cable, followed through usbmuxd on a thread of the watcher's own; callbacks
 * run there and must return quickly. Devices usbmuxd reaches over Wi-Fi are left out. When
 * usbmuxd is missing (Windows without Apple Devices) or restarts, the watcher tries again every
 * few seconds and reports the devices it knew as detached. A device ID changes when the cable is
 * plugged in again.
 */
typedef struct osplay_usb_callbacks {
    void* context;
    void (*on_attached)(void* context, uint32_t device_id);
    void (*on_detached)(void* context, uint32_t device_id);
} osplay_usb_callbacks;

typedef struct osplay_usb_watcher osplay_usb_watcher;

/* `callbacks` is copied; its context must outlive the watcher. */
osplay_result osplay_usb_watcher_create(const osplay_usb_callbacks* callbacks,
                                        osplay_usb_watcher** out_watcher);

/* Stops the watcher; no callback runs after it returns. Not from a callback. NULL is ignored. */
void osplay_usb_watcher_destroy(osplay_usb_watcher* watcher);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* OSPLAY_OSPLAY_H */
