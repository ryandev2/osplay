# Osplay wire protocol

Version 1.7. This document is authoritative: `core/src/protocol/` implements it, and
`protocol/tools/generate_fixtures.py` independently encodes the binary fixtures in
`protocol/fixtures/` from it. Both implementations must agree byte for byte.

## Conventions

- All integers are **little-endian**, unsigned unless written `i16` or `i32`.
- `bytes[N]` is exactly N bytes; `string` is `u8 length` followed by that many bytes of UTF-8.
- Strings are at most **64 bytes**, valid UTF-8 (no overlong forms or surrogates) and contain no
  control characters (U+0000–U+001F, U+007F–U+009F).
- Fields marked *reserved* are written as 0 and must be 0 when read.
- Decoders are strict: a message must be exactly as long as its fields; trailing bytes, unknown
  enum values and out-of-range values are errors. An encoder refuses to produce anything a decoder
  would reject.
- Times are microseconds on the sender's monotonic clock (`*_us`).

## Layers

```
Discovery      Bonjour / DNS-SD  _osplay._tcp
Control (TCP)  frame = u32 length | payload
               payload = control message           (before the handshake completes)
               payload = AEAD(control message)     (after)
Media (UDP)    datagram = media header (12 bytes, in clear) | AEAD(media body)
Stream link    record = u8 kind | u16 length | control frame or media datagram   (USB, no UDP)
```

The messages and packets below are defined in plaintext; "Encryption" specifies how they are
protected on the wire. The protocol fixtures are plaintext.

### Common prefix

Every control message and every media packet starts with the same three bytes:

| Offset | Field | Type | Value |
|-------:|-------|------|-------|
| 0 | magic | bytes[2] | `4F 50` ("OP") |
| 2 | version | u8 | protocol major version, **1** |

A receiver that reads a different version stops decoding (`UNSUPPORTED_VERSION`) and the session
ends with "update the other device". The prefix never changes across versions, so this check always
works.

## Discovery

Service type `_osplay._tcp`; the SRV record carries the TCP control port. TXT record keys:

| Key | Value |
|-----|-------|
| `pv` | protocol major version, decimal (`1`) |
| `name` | device name (UTF-8) |
| `id` | device ID: lowercase hex of the first 16 bytes of BLAKE2b-256 over the static public key |
| `roles` | `host`, `viewer` or `host,viewer` |
| `os` | `macos`, `windows`, `ipados` or `android` |
| `pm` | protocol minor version, decimal (`4`); added in 1.2, so a record without it comes from Osplay 0.1 |

Osplay 0.1 (protocol 1.1 and older) refuses the `ipados` and `android` platforms in Hello, so a
tablet tells the user to update a computer whose record has no `pm` instead of connecting to it.

A host listens again on the same TCP port after every session (falling back to any free port when
it is taken). Bonjour browsing reports instances, not changed ports, so a viewer that resolved the
advertisement earlier would otherwise keep connecting to a closed port.

## Control channel (TCP)

Each frame is `u32 length` followed by `length` bytes of payload, 1 ≤ length ≤ 4096 for plaintext
messages (4112 with the 16-byte AEAD tag). A control message is:

| Offset | Field | Type |
|-------:|-------|------|
| 0 | magic | bytes[2] |
| 2 | version | u8 |
| 3 | type | u8 |
| 4 | body | type-specific, to the end of the payload |

| Type | Name | Direction | When |
|-----:|------|-----------|------|
| 0x01 | Hello | both | first message on a connection, plaintext |
| 0x02 | HandshakeMessage | both | Noise XX messages 1–3, plaintext |
| 0x03 | PairingConfirm | both | once per side after the handshake (see "Session flow") |
| 0x04 | Capabilities | both | after the handshake |
| 0x05 | ViewerMonitors | viewer → host | monitors the viewer lends |
| 0x06 | StreamConfig | host → viewer | one per stream |
| 0x07 | StreamStart | host → viewer | stream begins |
| 0x08 | StreamPause | both | viewer hidden / host asleep |
| 0x09 | StreamResume | both | |
| 0x0A | StreamStop | both | |
| 0x0B | KeyframeRequest | viewer → host | |
| 0x0C | Nack | viewer → host | missing fragments |
| 0x0D | ReceiverReport | viewer → host | periodic statistics |
| 0x0E | Ping | both | RTT and clock offset |
| 0x0F | Pong | both | reply to Ping |
| 0x10 | Heartbeat | both | keeps the session alive when idle |
| 0x11 | Error | both | before closing on an error |
| 0x12 | Bye | both | orderly close |
| 0x13 | MediaSetup | host → viewer | UDP port and session token |
| 0x14 | RoleSwap | both | reverse the roles of a running session (minor version 1) |
| 0x15 | AudioConfig | host → viewer | the host sends sound in this format (minor version 3) |
| 0x16 | AudioStop | host → viewer | no more sound (minor version 3) |
| 0x17 | MouseControlRequest | viewer → host | request or cancel mouse control (minor version 4) |
| 0x18 | MouseControlState | host → viewer | grant, refuse or revoke mouse control (minor version 4) |
| 0x19 | MouseEvent | viewer → host | mouse input for a currently shared screen (minor version 4) |
| 0x1A | MouseBuiltinExit | host → viewer | return from the Mac built-in display (minor version 5) |
| 0x1B | MouseTargetVisibleBottom | host → viewer | bottom of usable area on a viewer stream (minor version 5) |

Stream IDs are 0–3. Monitor IDs are 0–255 and chosen by the viewer.

### 0x01 Hello

| Field | Type | Values |
|-------|------|--------|
| role | u8 | 1 host, 2 viewer |
| platform | u8 | 1 macOS, 2 Windows, 3 iPadOS, 4 Android (3 and 4 from minor version 2) |
| protocol_minor | u8 | minor version of the sender (4) |
| reserved | u8 | 0 |
| device_name | string | 1–64 bytes |

### 0x02 HandshakeMessage

| Field | Type | Values |
|-------|------|--------|
| step | u8 | 1, 2 or 3 (Noise XX message number) |
| reserved | u8 | 0 |
| payload_length | u16 | 1–1024 |
| payload | bytes[payload_length] | Noise handshake message |

### 0x03 PairingConfirm

| Field | Type | Values |
|-------|------|--------|
| decision | u8 | 1 accepted, 2 rejected |

### 0x04 Capabilities

| Field | Type | Values |
|-------|------|--------|
| codecs | u32 | bit 0: H.264 Annex B. Other bits reserved. At least one bit set. |
| max_streams | u8 | 1–4 |
| flags | u8 | bit 0: sends a cursor stream; bit 1: renders a cursor stream; bit 2: plays audio (minor version 3); bit 3: mouse control (minor version 4); bit 4: local viewer mouse cursor (minor version 5); bit 5: built-in Mac display mouse target (minor version 5); bit 6: sync the local viewer cursor with Mac pointer motion (minor version 6). Bit 7 is reserved. |
| max_width | u16 | 320–16384 |
| max_height | u16 | 240–16384 |
| max_refresh_hz | u16 | 24–1000 |

A viewer's limits describe its decoder. The viewer sends Capabilities before ViewerMonitors, and
the host fits every stream inside them: the stream's size inside max_width × max_height (with the
monitor's aspect ratio, the longer side against the longer limit, as for the host's own stream-size
setting) and its frame rate at most max_refresh_hz. The virtual display keeps the monitor's
resolution and refresh rate; the viewer scales the stream up. A TV whose decoder stops at 4K30 thus
gets a 4K display streamed at 30 fps.

Peers before minor version 3 refuse a Capabilities message with bit 2 set (Error 5), so a side sets
"plays audio" only when the peer's Hello carried minor version 3 or later.

A Windows viewer and a Mac host may set bit 3 when both peers know minor version 4.
Mouse messages require both flags. The flag offers the capability and grants no input authority.
Peers advertise bits 4 and 5 only when both sides support minor version 5. The local cursor is enabled
when both sides advertise it. The built-in display requires both sides to advertise both bits, plus
a separate host grant. The built-in display never becomes a video stream.
Peers advertise bit 6 only when both sides support minor version 6. Position synchronization
requires bit 6 from both peers and an existing negotiated local cursor with host-sent shapes.

### 0x05 ViewerMonitors

| Field | Type | Values |
|-------|------|--------|
| count | u8 | 1–4 |
| monitors | Monitor × count | monitor IDs are unique |

Monitor:

| Field | Type | Values |
|-------|------|--------|
| monitor_id | u8 | 0–255 |
| width_px | u16 | 320–16384, physical pixels |
| height_px | u16 | 240–16384 |
| refresh_millihertz | u32 | 1000–500000 |
| physical_width_mm | u16 | 0–10000 (0 = unknown) |
| physical_height_mm | u16 | 0–10000 (0 = unknown) |
| scale_percent | u16 | 100–400 (backing scale × 100) |
| name | string | 0–64 bytes |

A TV or a projector may not know its size and sends 0 mm. A host that needs a size (macOS virtual
displays do) uses the size the pixels have at 96 dpi × scale_percent / 100; the starting
resolution follows scale_percent either way.

### 0x06 StreamConfig

| Field | Type | Values |
|-------|------|--------|
| stream_id | u8 | 0–3 |
| monitor_id | u8 | a monitor from ViewerMonitors |
| width | u16 | 320–8192, even |
| height | u16 | 240–8192, even |
| refresh_millihertz | u32 | 1000–240000 |
| codec | u8 | 1 H.264 |
| profile | u8 | 66 Baseline, 77 Main, 100 High |
| cursor_mode | u8 | 0 cursor in the video, 1 separate cursor stream |
| reserved | u8 | 0 |
| bitrate_kbps | u32 | 100–1000000 |

The stream may be smaller than its monitor: hosts fit it inside the user's stream size setting
(`osplay_fit_stream_size`: aspect ratio kept, even sides, never larger than the monitor) while the
virtual display keeps the monitor's mode. Viewers scale the stream to the whole monitor; cursor
positions and shapes are in stream pixels like the image.

### 0x07 StreamStart, 0x08 StreamPause, 0x09 StreamResume, 0x0A StreamStop

| Field | Type | Values |
|-------|------|--------|
| stream_id | u8 | 0–3 |

### 0x0B KeyframeRequest

| Field | Type | Values |
|-------|------|--------|
| stream_id | u8 | 0–3 |
| reason | u8 | 1 decoder error, 2 frame lost, 3 stream start, 4 stream resume |

### 0x0C Nack

| Field | Type | Values |
|-------|------|--------|
| stream_id | u8 | 0–3 |
| frame_id | u32 | |
| range_count | u8 | 1–32 |
| ranges | Range × range_count | |

Range: `first_fragment u16`, `count u16`; count ≥ 1 and first_fragment + count ≤ 4096.

### 0x0D ReceiverReport

| Field | Type | Values |
|-------|------|--------|
| stream_id | u8 | 0–3 |
| reserved | u8 | 0 |
| loss_permille | u16 | 0–1000, over the report interval |
| frames_received | u32 | cumulative |
| frames_dropped | u32 | cumulative |
| decode_time_us | u32 | mean over the report interval |
| jitter_us | u32 | inter-arrival jitter over the report interval |

### 0x0E Ping

| Field | Type |
|-------|------|
| ping_id | u32 |
| send_time_us | u64 |

### 0x0F Pong

| Field | Type | Meaning |
|-------|------|---------|
| ping_id | u32 | copied from the Ping |
| ping_send_time_us | u64 | copied from the Ping (requester's clock) |
| receive_time_us | u64 | when the Ping arrived (responder's clock) |
| reply_time_us | u64 | when the Pong was sent (responder's clock) |

### 0x10 Heartbeat

Empty body.

### 0x11 Error

| Field | Type | Values |
|-------|------|--------|
| code | u16 | see the table below; unknown codes are accepted and shown generically |

| Code | Meaning |
|-----:|---------|
| 1 | incompatible protocol version |
| 2 | pairing rejected by the user |
| 3 | peer is not trusted |
| 4 | device is busy: a host with no virtual display left for this viewer (its other viewers use them all) sends it, also before pairing |
| 5 | malformed or unexpected message |
| 6 | stream configuration not supported |
| 7 | internal error |

### 0x12 Bye

| Field | Type | Values |
|-------|------|--------|
| reason | u8 | 1 user disconnected, 2 application quit, 3 going to sleep, 4 error, 5 role swap |

### 0x13 MediaSetup

| Field | Type | Values |
|-------|------|--------|
| udp_port | u16 | 1–65535, the host's media socket |
| session_token | bytes[16] | random per session |

### 0x14 RoleSwap

| Field | Type | Values |
|-------|------|--------|
| step | u8 | 1 request, 2 accept, 3 refuse |
| refusal | u8 | 0 for a request or an acceptance; when refusing: 1 cannot host (a permission, driver or service is missing), 2 busy |

See "Role swap" under "Session flow".

### 0x15 AudioConfig

| Field | Type | Values |
|-------|------|--------|
| codec | u8 | 1 Opus |
| channels | u8 | 1 or 2 |
| frame_duration_us | u16 | 2500, 5000, 10000, 20000, 40000 or 60000 |
| sample_rate_hz | u32 | 48000 |
| bitrate_kbps | u16 | 6–510 |

Sent only to a viewer whose Capabilities set "plays audio"; such a viewer receiving it otherwise
ends the session with Error 5. Sent again when the format changes: the viewer then starts over with
a new decoder and AudioPacket numbering starts again at 0. See "Audio" under "Session flow".

### 0x16 AudioStop

No fields. The host sends no sound until its next AudioConfig.

### 0x17 MouseControlRequest and 0x18 MouseControlState

| Field | Type | Values |
|-------|------|--------|
| request_id | u32 | Nonzero ID picked by the viewer for this request |
| state | u8 | 0 cancel/refuse/revoke, 1 request/grant for shared displays, 3 grant including the built-in Mac display (MouseControlState only, with the capability negotiated) |

A paired Windows viewer requests control only after a stream starts. The Mac host asks its local
user before granting that request. The host can revoke at any time. A pause, a stopped stream or
a closed session releases held buttons. Repeated grants for a cancelled request and events from
prior requests are ignored.

### 0x19 MouseEvent

| Field | Type | Values |
|-------|------|--------|
| request_id | u32 | The current granted request ID |
| stream_id | u8 | An active stream of this viewer, or 255 for the built-in Mac display |
| kind | u8 | 0 motion, 1 button down, 2 button up, 3 scroll, 4 enter the built-in Mac display |
| x | u16 | Normalized horizontal cursor coordinate in the full presented frame |
| y | u16 | Normalized vertical cursor coordinate in the full presented frame, from top to bottom |
| button | u8 | Left, right, middle, extra 1 or extra 2 (0–4) for a button event, otherwise 0 |
| wheel_x | i16 | Horizontal scroll notches, -120–120, 0 outside scroll events |
| wheel_y | i16 | Vertical scroll notches, -120–120, 0 outside scroll events |

At least one scroll axis is nonzero for a scroll event. The host discards events outside the
active grant and revokes it if it receives more than 500 mouse events within its rate window.
The host maps screen positions to its virtual displays and enforces the visible area.

Target 255 requires the built-in scope for the active grant. The viewer enters it with kind 4:
`x` is the normalized horizontal entry position. The `y`, button and wheel fields are 0. While this
target is active, only events targeting 255 are processed. A move uses `x` and `y` as signed
16-bit relative deltas bounded to ±4096 per axis. A button or scroll uses `x = y = 0`. The
viewer captures input only while its Osplay window is active.

### 0x1A MouseBuiltinExit

| Field | Type | Values |
|-------|------|--------|
| request_id | u32 | The current granted request ID |

The host ends the active built-in handoff. Relative events in flight are ignored. The viewer
restores ordinary absolute cursor routing on the shared displays. The scoped grant stays in effect,
so the viewer may enter the built-in target again.

When both peers advertise protocol minor 7 or higher, a normal exit preserves held buttons.
The viewer keeps capture for a continuing drag, sends a move on the shared display, and repeats
any button releases that might still have been in flight on the built-in target. Focus loss,
capture loss, or grant revocation still ends the drag. With an earlier peer, both sides clear their
held buttons at the exit. The message's wire format is unchanged.

### 0x1B MouseTargetVisibleBottom

| Field | Type | Values |
|-------|------|--------|
| stream_id | u8 | A configured viewer stream (0–3) |
| y | u16 | Last usable normalized Y coordinate (1–65535), default 65535 |

After stream configuration, the host may publish the last usable Y coordinate before granting
mouse control. A viewer can then place the built-in-display handoff edge above an unusable
bottom strip while keeping its absolute coordinate mapping based on the full displayed frame.
This message requires the negotiated built-in capability and grants no input authority.

When the Windows viewer uses a local pointer for an active mouse grant, a host with
`sends a cursor stream` and a viewer with `renders a cursor stream` can also negotiate its
appearance. The Mac omits the pointer from the captured picture and sends CursorShape and
CursorPosition over one active stream. In this mode Windows uses the bitmap, hotspot and visibility
for its local hardware pointer. By default, its hotspot coordinates come from the local mouse. A viewer waits
for the initial cursor metadata before displaying a local pointer. A host without cursor-shape
support keeps the legacy local-arrow behavior.

When position synchronization is negotiated, CursorPosition uses the shared stream containing the
Mac's pointer. Both coordinates are normalized to 0–65535 across the full displayed stream,
including any unusable strip. The host can send `(-1, -1)` to update appearance and visibility
without moving the Windows pointer. The host only sends position updates for local Mac motion
during an active mouse grant, and the viewer applies them only within its visible viewer windows.
Position updates are ignored during built-in-display handoff. A viewer must not forward a move
generated by applying a synchronized position back to the Mac.

## Media channel (UDP)

A datagram is at most **1200 bytes**. It consists of a header that travels in clear (it is the
AEAD's associated data and its sequence number forms the nonce) followed by the body, which is
encrypted and followed by a 16-byte tag on the wire.

Media header (12 bytes):

| Offset | Field | Type | Values |
|-------:|-------|------|--------|
| 0 | magic | bytes[2] | `4F 50` |
| 2 | version | u8 | 1 |
| 3 | type | u8 | see below |
| 4 | sequence | u64 | per sender and direction, starts at 0, +1 per datagram |

| Type | Name | Direction |
|-----:|------|-----------|
| 0x01 | UdpHello | viewer → host |
| 0x02 | VideoFragment | host → viewer |
| 0x03 | CursorPosition | host → viewer |
| 0x04 | CursorShapeFragment | host → viewer |
| 0x05 | AudioPacket | host → viewer (minor version 3) |

### 0x01 UdpHello

| Field | Type |
|-------|------|
| session_token | bytes[16], from MediaSetup |

The host learns the viewer's UDP endpoint from the first valid UdpHello.

### 0x02 VideoFragment

| Field | Type | Values |
|-------|------|--------|
| stream_id | u8 | 0–3 |
| flags | u8 | bit 0 keyframe (IDR); bit 1 codec configuration (SPS/PPS) present, only with bit 0. Other bits reserved. |
| frame_id | u32 | per stream, +1 per encoded frame |
| fragment_index | u16 | < fragment_count |
| fragment_count | u16 | 1–4096 |
| capture_time_us | u64 | host monotonic clock at capture (µs, keeps counting during sleep) |
| payload | bytes | 1–1154 bytes of the frame's H.264 Annex B access unit, to the end of the body |

Fragments of one frame carry consecutive slices of the access unit in order. Every fragment but the
last carries exactly 1154 bytes (12 header + 18 fields + 1154 payload + 16 tag = 1200). Every
keyframe access unit contains SPS and PPS in-band.

### 0x03 CursorPosition

| Field | Type | Values |
|-------|------|--------|
| stream_id | u8 | 0–3 |
| visible | u8 | 0 or 1 |
| shape_id | u32 | the shape to draw |
| x | i32 | hotspot in signed stream pixels, or a normalized position under negotiated mouse cursor synchronization |
| y | i32 | |
| capture_time_us | u64 | |

Sent at most at the stream's refresh rate; the newest position wins.

### 0x04 CursorShapeFragment

| Field | Type | Values |
|-------|------|--------|
| stream_id | u8 | 0–3 |
| shape_id | u32 | changes whenever the shape changes |
| width | u16 | 1–256 |
| height | u16 | 1–256 |
| hotspot_x | u16 | < width |
| hotspot_y | u16 | < height |
| fragment_index | u16 | < fragment_count |
| fragment_count | u16 | = ceil(width × height × 4 / 1155) |
| payload | bytes | slice of the BGRA image (premultiplied alpha, rows top to bottom, no padding) |

Every fragment but the last carries exactly 1155 bytes; the last carries the remainder. A shape is
sent when it changes and again with every keyframe, so a viewer that joined late recovers. Shapes
are not retransmitted: a viewer that keeps receiving visible positions naming a shape it lacks for
100 ms sends KeyframeRequest (reason 2), which brings the shape again. A shape already delivered
is not delivered again.

### 0x05 AudioPacket

| Field | Type | Values |
|-------|------|--------|
| audio_sequence | u32 | 0 for the first frame after AudioConfig, +1 per frame (wraps) |
| capture_time_us | u64 | the frame's first sample, on the host's clock |
| payload | bytes | one Opus packet, 1–1160 bytes |

One encoded frame of the AudioConfig's duration. Audio is never retransmitted; see "Audio" under
"Session flow".

## Stream links

Where there is no UDP path, as on a USB cable to an iPad, the control frames and the media
datagrams share one byte stream. Each is wrapped in a record:

| Offset | Field | Type | Values |
|-------:|-------|------|--------|
| 0 | kind | u8 | 1 = control, 2 = media |
| 1 | length | u16 | 1–4116 for control, 1–1200 for media |
| 3 | payload | bytes[length] | a control frame with its u32 length (control), or a datagram (media) |

An unknown kind or a length out of range ends the link. A record holds exactly one frame or one
datagram; everything inside is unchanged, encryption and the replay window included. A sender
drops media rather than queue more than 1 MiB of it, as a full UDP socket would, so a slow link
shows up as loss (which NACKs and bitrate adaptation handle) instead of delay; control records
are sent before queued media.

Nothing is negotiated: the connection decides. A host reaches an iPad only through usbmuxd, and the
iPad's USB listener only takes those connections:

- The iPad's Osplay listens on TCP port **41847** on its loopback interface while the user waits for
  a computer on the cable. usbmuxd (part of macOS; on Windows the Apple Mobile Device Service, at
  127.0.0.1:27015, installed with Apple Devices or iTunes) delivers the host's connection there.
- The host follows attached devices with a usbmuxd `Listen` request and connects with `Connect`
  (DeviceID, PortNumber in network byte order). Result 3 means nothing listens there yet.
- The host opens the connection, but the session roles do not change: the viewer is still the Noise
  initiator. MediaSetup carries udp_port 1, which the viewer ignores; UdpHello travels as a media
  record and associates nothing.

## Android accessory links

An Android device on a USB cable runs the same stream link records over Android Open Accessory
(AOA): the computer is the USB host and switches the device into accessory mode; nothing else is
needed on either side (no network, tethering or USB debugging).

- **Switching.** On endpoint 0 the host sends GET_PROTOCOL (vendor IN request 51, 2-byte answer: the
  AOA version, 0 without AOA), then SEND_STRING (vendor OUT request 52, wIndex 0–5) with Osplay's
  identity, each string zero-terminated, then START (53). The identity is manufacturer `Osplay`,
  model `Osplay Display`, a description, version `1`, the project URI and serial `1`; Android starts
  the app whose accessory filter names that manufacturer and model.
- **The link.** The device comes back as vendor 0x18D1, product 0x2D00 (0x2D01 with USB debugging
  on). Interface 0 has one bulk IN and one bulk OUT endpoint; the records flow over them, at most
  16 KiB per transfer. A zero-length packet carries nothing and is not the end of the stream.
- **Who starts.** The viewer speaks first. A host keeps a read waiting on the IN endpoint and its
  session starts with the viewer's first bytes, so it waits without a time limit and the handshake
  timeout runs from there. As on usbmuxd links, MediaSetup carries udp_port 1.
- **Ending.** Unplugging ends both sides with NETWORK. Android's accessory driver drops zero-length
  packets, and a read blocked in it returns neither when the cable goes nor for anything a host
  can send without data; the app interrupts its own read with a signal when its session ends, so
  the accessory is free to be opened again.

## Session flow

1. The viewer connects to the host's control port; a host that does not accept within **5 s** (asleep,
   gone, an old advertisement) ends the attempt with TIMED_OUT. Both sides send **Hello**; a different
   major version ends the connection with Error 1.
2. **Noise XX** (viewer = initiator) in three HandshakeMessages. Everything after it is encrypted.
   The handshake must finish within 10 s.
3. **Pairing.** Each side checks the peer's static key against its own trust store:
   - trusted: it sends PairingConfirm(accepted) at once;
   - unknown: it shows the pairing code and sends PairingConfirm once the user decides;
   - blocked: it sends Error 3 and closes.

   Each side sends exactly one PairingConfirm. The session continues only when both accepted; a
   rejection ends it with Error 2. A first pairing stores the key on both sides.
4. **Negotiation.** Both send Capabilities; the viewer sends ViewerMonitors. The host answers with
   MediaSetup followed by one StreamConfig per stream.
5. **UDP association.** The viewer sends UdpHello to the MediaSetup port on the host's address
   every 250 ms until media flows, then once per second as a keepalive. The host sends media to the
   source of the latest valid UdpHello (so it follows a viewer whose address changes). On the first
   one it sends StreamStart for every stream and starts with a keyframe.
6. **Streaming.** Every second each side sends Ping (RTT and clock offset) and the viewer sends a
   ReceiverReport per stream. A side that has sent nothing for 1 s sends Heartbeat. A side that has
   received nothing for **10 s** closes with a timeout, so shorter network interruptions are survived
   without user action.
7. **Close.** Bye, then the TCP connection closes after the queued data.

### Role swap

Either side may ask to reverse the roles while streaming or paused, so the computer used as a
display becomes the host and the other one its display.

1. The asking side sends RoleSwap(request). It has at most one request outstanding; one without an
   answer after **10 s** is given up locally.
2. The other side checks that it can host and answers RoleSwap(accept) followed by **Bye(5)**, or
   RoleSwap(refuse, reason); a refusal leaves the session running. A request, acceptance or refusal
   that arrives when none is expected ends the session with Error 5.
3. If both sides ask at once, they agree: the host answers with accept and Bye(5), the viewer waits
   for it.
4. After an accepted swap the former viewer starts a host session and advertises it; the former host
   browses and connects to the advertisement whose `id` matches the peer's static key (Discovery).
   The keys are already trusted, so no pairing code is shown.

A peer with protocol minor 0 does not know RoleSwap and ends the session with Error 5 when it
arrives; Hello tells each side the other's minor version, so the request is not sent to such peers.

### Audio

From minor version 3 the host may send its computer's sound to a viewer that announced "plays
audio" in Capabilities, once streaming.

1. The host sends **AudioConfig**, then one **AudioPacket** per frame, encoded with Opus from 48 kHz
   PCM. The reference host sends stereo 10 ms frames at 128 kbps with Opus in its restricted
   low-delay mode (CELT only).
2. Audio packets are not retransmitted and not acknowledged: a resent frame would arrive after its
   turn to play. The viewer conceals a lost frame with the decoder's own loss concealment.
3. The viewer plays packets in audio_sequence order from a jitter buffer that holds a reserve before
   it starts: **30 ms** by default. It adds 20 ms after an underrun or after at least three late
   arrivals in a 10 s window, up to 200 ms. Every 10 s of stable playback it lowers the reserve towards the
   smallest one it needed. A packet older than the one being played is dropped as late.
4. The viewer's audio device runs on its own clock, so the viewer holds the reserve by playing up
   to 0.2 % faster or slower (resampling) and drops a burst that exceeds the reserve by more than
   100 ms.
5. capture_time_us and the clock offset from Ping/Pong give the viewer the capture-to-playback
   delay of its sound, comparable with that of the picture.
6. **AudioStop** ends the sound; a new AudioConfig starts it again.

### Loss recovery

- The viewer delivers frames of a stream in frame_id order.
- Timing restarts whenever a frame makes progress: a new fragment arrives, or a later frame shows
  that it is missing entirely. So a large keyframe that is still arriving is not given up. A frame
  that makes no progress for half a frame interval is NACKed once; a frame of which nothing
  arrived is NACKed as the range (0, 4096).
- The host keeps the last 16 frames (at most 8 MiB) for retransmission.
- The host paces large frames: a frame of more than 4 fragments goes out evenly over half its
  stream's frame interval (divided among the streams) instead of in one burst, which Wi-Fi queues
  drop, and never faster than 2.5 × the bitrate targets of all streams together, so a large
  keyframe is spread over tens of milliseconds. Once 100 ms are queued, frames go at the
  frame-interval window again so the queue drains. Smaller frames and retransmissions leave at
  once.
- A loss is only visible when a later fragment arrives, so a stream whose last frame was lost
  entirely would never recover once the screen stops changing. The host therefore sends the last
  fragment of a stream's newest frame again 50 ms, 200 ms and 700 ms after that frame, unless a
  newer frame went out. A viewer that already has the frame ignores it; one that lost the frame
  learns of it and NACKs the rest. No new message is involved.
- When the viewer's own I/O thread did not run (its timer ticks more than 8 ms apart), the time
  beyond those 8 ms is not counted towards these deadlines: after such a stall the rest of a frame
  may still be waiting in the socket. A coarse timer only slows the deadlines down.
- A frame without progress for a frame interval plus max(RTT, 2 ms) is dropped. The viewer then
  discards frames until the next keyframe and sends KeyframeRequest (reason 2), at most every
  250 ms per stream. More than 8 frames in flight has the same effect.
- The host turns requests closer together than 100 ms into a single keyframe.

### Bitrate adaptation

The host adapts each stream's encoder bitrate from the viewer's ReceiverReports (once per second).
An interval is congested when the viewer lost at least 1% of its frames or the host resent at least
20% of the fragments it sent; the target then drops to 85%. After three clean intervals in a row it
rises by 8%. It never exceeds the bitrate in StreamConfig and never drops below a quarter of it
(at least 1 Mbit/s). Changes under 5% are not passed to the encoder. Nothing on the wire changes:
StreamConfig keeps the configured bitrate.

## Encryption

### Handshake

Noise Protocol Framework revision 34, pattern **`Noise_XX_25519_ChaChaPoly_BLAKE2b`**, prologue
empty. The viewer connects and is the **initiator**; the host is the **responder**. The three Noise
messages travel as HandshakeMessage (0x02) payloads, steps 1–3, after both Hello messages. The
implementation is validated against the published XX vectors of cacophony and noise-c
(`core/tests/data/`).

- Static keys are the devices' identities. A DH result of all zeros (low-order peer key) aborts
  the handshake.
- The handshake payloads are empty in version 1.
- Any failure (authentication, order, size) ends the handshake; it is never resumed.

### Pairing code

Both devices show the same six-digit code after the handshake:

```
digest = BLAKE2b-256("Osplay pairing code v1" || handshake_hash)
code   = (first 8 bytes of digest as u64 little-endian) mod 1000000, shown with leading zeros
```

`handshake_hash` is the final Noise `h` (64 bytes). Any change to the transcript changes the code.

### Session keys

From the final chaining key `ck`, using Noise's HKDF (HMAC-BLAKE2b, two outputs; each truncated to
32 bytes):

| Keys | Derivation | Use |
|------|------------|-----|
| control i→r, control r→i | Noise `Split()`: HKDF(ck, empty) | control channel, as Noise transport messages |
| media i→r, media r→i | HKDF(ck, "Osplay media keys v1") | media channel |

First output: initiator to responder; second: responder to initiator. The four keys differ.

### Control channel after the handshake

Each frame payload is a Noise transport message: `ChaCha20-Poly1305(key, nonce, ad = empty,
control message) || tag`. The nonce is the CipherState counter (0, 1, 2, … per direction), encoded
as 32 zero bits followed by the 64-bit counter little-endian. TCP delivers in order, so a replayed,
reordered or altered frame fails authentication and ends the session.

### Media channel

```
datagram = media header (12 bytes, clear)
         | ChaCha20-Poly1305(media key of the sender's direction,
                             nonce = 32 zero bits || sequence (u64 LE),
                             ad = media header, plaintext = media body)
         | tag (16 bytes)
```

A sender never repeats a sequence number. A receiver keeps a sliding window of the last 1024
sequence numbers: datagrams older than the window or already seen are dropped (`REPLAYED`); others
may arrive in any order. The window only moves after a datagram authenticates.

## Error codes

Decoding and encoding report these codes, which are also the values of `osplay_result` in
`core/include/osplay/osplay.h` (values never change; new codes are appended):

| Code | Name | Meaning |
|-----:|------|---------|
| 0 | OK | |
| 1 | INVALID_ARGUMENT | null pointer or unknown enum passed to the API |
| 2 | BUFFER_TOO_SMALL | the output buffer cannot hold the result |
| 3 | TRUNCATED | input ends before a field |
| 4 | BAD_MAGIC | the first two bytes are not "OP" |
| 5 | UNSUPPORTED_VERSION | the version byte is not 1 |
| 6 | UNKNOWN_TYPE | unknown message or packet type |
| 7 | TRAILING_BYTES | input continues after the last field |
| 8 | VALUE_OUT_OF_RANGE | a field violates its documented range, a reserved field is not 0, or a size limit is exceeded |
| 9 | INVALID_STRING | a string is not valid UTF-8, contains control characters or is too long |
| 10 | TOO_LARGE | input is larger than the largest valid message or datagram |
| 11 | DECRYPTION_FAILED | authentication failed: wrong key, altered or forged data |
| 12 | HANDSHAKE_OUT_OF_ORDER | a handshake step was used out of order, or after a failure |
| 13 | REPLAYED | a media datagram was already received or is older than the replay window |
| 14 | NONCE_EXHAUSTED | a cipher reached its last nonce |
| 15 | INVALID_KEY | an all-zero secret key, or a peer key producing an all-zero shared secret |
| 16 | RANDOM_UNAVAILABLE | the platform's random source failed |
| 17 | TIMED_OUT | the handshake or the peer stopped responding (see "Session flow") |
| 18 | CONNECTION_CLOSED | the peer ended the session (Bye) or the connection closed |
| 19 | PEER_ERROR | the peer sent an Error message |
| 20 | UNEXPECTED_MESSAGE | a valid message arrived in a state where it is not allowed |
| 21 | NOT_TRUSTED | the peer's key is blocked locally |
| 22 | PAIRING_REJECTED | a user rejected the pairing code |
| 23 | PEER_BUSY | the peer is in another session |
| 24 | INVALID_STATE | the command is not valid in the session's current state |
| 25 | NETWORK | a socket could not be opened, connected or used |
| 26 | INTERNAL | the core could not allocate memory or start its I/O thread |
| 27 | PEER_SLEEPING | the peer closed the session with Bye 3 (going to sleep); it is expected back |

## Fixtures

`protocol/fixtures/manifest.tsv` lists every fixture: file, kind (`control` or `media`), expected
outcome (`valid` with the message type, or `error` with the error code) and a description.
`protocol/tools/generate_fixtures.py` writes the binary files; CI fails if they differ from what the
generator produces. The C++ and Swift test suites both read the manifest and must reach the same
outcome for every file; valid fixtures must also re-encode to identical bytes.
