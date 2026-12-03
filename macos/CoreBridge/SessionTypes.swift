import Foundation
import OsplayCore

/// Lifecycle of a core session (docs/PROTOCOL.md "Session flow").
public enum SessionState: Sendable, Equatable {
    case connecting
    case handshaking
    case awaitingPairing
    case negotiating
    case streaming
    case paused
    case closed

    init(_ raw: osplay_session_state) {
        switch raw {
        case OSPLAY_SESSION_CONNECTING: self = .connecting
        case OSPLAY_SESSION_HANDSHAKING: self = .handshaking
        case OSPLAY_SESSION_AWAITING_PAIRING: self = .awaitingPairing
        case OSPLAY_SESSION_NEGOTIATING: self = .negotiating
        case OSPLAY_SESSION_STREAMING: self = .streaming
        case OSPLAY_SESSION_PAUSED: self = .paused
        default: self = .closed
        }
    }
}

/// What the local trust store says about a peer's static key.
public enum TrustDecision: Sendable {
    /// Known key: no pairing code.
    case trusted
    /// First contact: show the pairing code.
    case unknown
    /// Refuse the session.
    case blocked

    var raw: osplay_trust {
        switch self {
        case .trusted: OSPLAY_TRUST_TRUSTED
        case .unknown: OSPLAY_TRUST_UNKNOWN
        case .blocked: OSPLAY_TRUST_BLOCKED
        }
    }
}

public enum PeerPlatform: Sendable, Equatable {
    case macOS
    case windows
    case iPadOS
    case android

    /// The platform this app runs on.
    public static var current: PeerPlatform {
        #if os(macOS)
            .macOS
        #else
            .iPadOS
        #endif
    }

    init(_ raw: osplay_platform) {
        switch raw {
        case OSPLAY_PLATFORM_WINDOWS: self = .windows
        case OSPLAY_PLATFORM_IPADOS: self = .iPadOS
        case OSPLAY_PLATFORM_ANDROID: self = .android
        default: self = .macOS
        }
    }

    var raw: osplay_platform {
        switch self {
        case .macOS: OSPLAY_PLATFORM_MACOS
        case .windows: OSPLAY_PLATFORM_WINDOWS
        case .iPadOS: OSPLAY_PLATFORM_IPADOS
        case .android: OSPLAY_PLATFORM_ANDROID
        }
    }
}

public struct PeerInfo: Sendable, Equatable {
    public let platform: PeerPlatform
    public let protocolMinor: UInt8
    public let deviceName: String

    public init(platform: PeerPlatform, protocolMinor: UInt8, deviceName: String) {
        self.platform = platform
        self.protocolMinor = protocolMinor
        self.deviceName = deviceName
    }
}

/// A monitor the viewer lends to the host (ViewerMonitors).
public struct MonitorDescription: Sendable, Hashable {
    public let id: UInt8
    public let widthPixels: Int
    public let heightPixels: Int
    public let refreshMillihertz: UInt32
    public let physicalWidthMillimeters: Int
    public let physicalHeightMillimeters: Int
    public let scalePercent: Int
    public let name: String

    public init(
        id: UInt8, widthPixels: Int, heightPixels: Int, refreshMillihertz: UInt32,
        physicalWidthMillimeters: Int, physicalHeightMillimeters: Int, scalePercent: Int, name: String
    ) {
        self.id = id
        self.widthPixels = widthPixels
        self.heightPixels = heightPixels
        self.refreshMillihertz = refreshMillihertz
        self.physicalWidthMillimeters = physicalWidthMillimeters
        self.physicalHeightMillimeters = physicalHeightMillimeters
        self.scalePercent = scalePercent
        self.name = name
    }

    public var refreshRate: Double { Double(refreshMillihertz) / 1000 }

    init(_ raw: osplay_monitor) {
        self.init(
            id: raw.monitor_id, widthPixels: Int(raw.width_px), heightPixels: Int(raw.height_px),
            refreshMillihertz: raw.refresh_millihertz, physicalWidthMillimeters: Int(raw.physical_width_mm),
            physicalHeightMillimeters: Int(raw.physical_height_mm), scalePercent: Int(raw.scale_percent),
            name: raw.name.map { String(cString: $0) } ?? "")
    }
}

/// What a device can encode or decode (Capabilities).
public struct SessionCapabilities: Sendable, Equatable {
    public let maximumStreams: Int
    public let maximumWidth: Int
    public let maximumHeight: Int
    public let maximumRefreshHz: Int
    /// A viewer that plays the host's sound (protocol 1.3; the core tells only peers that know it).
    public let playsAudio: Bool
    public let rendersCursor: Bool

    public init(
        maximumStreams: Int, maximumWidth: Int, maximumHeight: Int, maximumRefreshHz: Int, playsAudio: Bool = false,
        rendersCursor: Bool = false
    ) {
        self.maximumStreams = maximumStreams
        self.maximumWidth = maximumWidth
        self.maximumHeight = maximumHeight
        self.maximumRefreshHz = maximumRefreshHz
        self.playsAudio = playsAudio
        self.rendersCursor = rendersCursor
    }

    /// A peer that sent no limits (the protocol's 0 means none).
    public static let unlimited = SessionCapabilities(
        maximumStreams: 0, maximumWidth: 0, maximumHeight: 0, maximumRefreshHz: 0)

    /// The largest stream it decodes, as a box for `StreamSizing.fit`; nil without a limit.
    public var decodingBox: (width: Int, height: Int)? {
        maximumWidth > 0 && maximumHeight > 0 ? (maximumWidth, maximumHeight) : nil
    }

    /// The highest frame rate it decodes in millihertz; nil without a limit.
    public var maximumRefreshMillihertz: UInt32? {
        maximumRefreshHz > 0 ? UInt32(maximumRefreshHz) * 1000 : nil
    }

    init(_ raw: osplay_capabilities) {
        self.init(
            maximumStreams: Int(raw.max_streams), maximumWidth: Int(raw.max_width),
            maximumHeight: Int(raw.max_height), maximumRefreshHz: Int(raw.max_refresh_hz),
            playsAudio: raw.flags & UInt8(OSPLAY_CAPABILITY_PLAYS_AUDIO) != 0,
            rendersCursor: raw.flags & UInt8(OSPLAY_CAPABILITY_RENDERS_CURSOR) != 0)
    }

    var raw: osplay_capabilities {
        var flags = playsAudio ? UInt8(OSPLAY_CAPABILITY_PLAYS_AUDIO) : 0
        if rendersCursor { flags |= UInt8(OSPLAY_CAPABILITY_RENDERS_CURSOR) }
        #if os(macOS)
            flags |= UInt8(
                OSPLAY_CAPABILITY_LOCAL_MOUSE_CURSOR | OSPLAY_CAPABILITY_BUILTIN_MOUSE_TARGET
                    | OSPLAY_CAPABILITY_SENDS_CURSOR | OSPLAY_CAPABILITY_MOUSE_CURSOR_POSITION)
        #endif
        return osplay_capabilities(
            codecs: OSPLAY_CODEC_H264_ANNEX_B, max_streams: UInt8(clamping: maximumStreams), flags: flags,
            max_width: UInt16(clamping: maximumWidth), max_height: UInt16(clamping: maximumHeight),
            max_refresh_hz: UInt16(clamping: maximumRefreshHz))
    }
}

public enum H264Profile: Sendable, Hashable {
    case baseline
    case main
    case high

    init(_ raw: osplay_h264_profile) {
        switch raw {
        case OSPLAY_H264_BASELINE: self = .baseline
        case OSPLAY_H264_MAIN: self = .main
        default: self = .high
        }
    }

    var raw: osplay_h264_profile {
        switch self {
        case .baseline: OSPLAY_H264_BASELINE
        case .main: OSPLAY_H264_MAIN
        case .high: OSPLAY_H264_HIGH
        }
    }
}

public enum CursorMode: Sendable, Hashable {
    /// The cursor is composited into the video.
    case inVideo
    /// The cursor travels as separate cursor packets.
    case separate

    init(_ raw: osplay_cursor_mode) {
        self = raw == OSPLAY_CURSOR_SEPARATE ? .separate : .inVideo
    }

    var raw: osplay_cursor_mode {
        switch self {
        case .inVideo: OSPLAY_CURSOR_IN_VIDEO
        case .separate: OSPLAY_CURSOR_SEPARATE
        }
    }
}

/// One video stream (StreamConfig); H.264 Annex B in protocol v1.
public struct StreamConfiguration: Sendable, Hashable {
    public let streamID: UInt8
    public let monitorID: UInt8
    public let width: Int
    public let height: Int
    public let refreshMillihertz: UInt32
    public let profile: H264Profile
    public let cursorMode: CursorMode
    public let bitrateKbps: Int

    public init(
        streamID: UInt8, monitorID: UInt8, width: Int, height: Int, refreshMillihertz: UInt32,
        profile: H264Profile, cursorMode: CursorMode, bitrateKbps: Int
    ) {
        self.streamID = streamID
        self.monitorID = monitorID
        self.width = width
        self.height = height
        self.refreshMillihertz = refreshMillihertz
        self.profile = profile
        self.cursorMode = cursorMode
        self.bitrateKbps = bitrateKbps
    }

    public var refreshRate: Double { Double(refreshMillihertz) / 1000 }

    init(_ raw: osplay_stream_config) {
        self.init(
            streamID: raw.stream_id, monitorID: raw.monitor_id, width: Int(raw.width), height: Int(raw.height),
            refreshMillihertz: raw.refresh_millihertz, profile: H264Profile(raw.profile),
            cursorMode: CursorMode(raw.cursor_mode), bitrateKbps: Int(raw.bitrate_kbps))
    }

    var raw: osplay_stream_config {
        osplay_stream_config(
            stream_id: streamID, monitor_id: monitorID, width: UInt16(clamping: width),
            height: UInt16(clamping: height), refresh_millihertz: refreshMillihertz, profile: profile.raw,
            cursor_mode: cursorMode.raw, bitrate_kbps: UInt32(clamping: bitrateKbps))
    }
}

/// One encoded H.264 frame in Annex B format.
public struct AccessUnit: Sendable, Equatable {
    public let streamID: UInt8
    public let isKeyframe: Bool
    /// The unit starts with SPS and PPS; only keyframes may carry them.
    public let carriesParameterSets: Bool
    /// Set by the viewer; ignored when pushing.
    public let frameID: UInt32
    /// Host clock, microseconds.
    public let captureTimeMicroseconds: UInt64
    public let data: Data

    public init(
        streamID: UInt8, isKeyframe: Bool, carriesParameterSets: Bool, frameID: UInt32 = 0,
        captureTimeMicroseconds: UInt64, data: Data
    ) {
        self.streamID = streamID
        self.isKeyframe = isKeyframe
        self.carriesParameterSets = carriesParameterSets
        self.frameID = frameID
        self.captureTimeMicroseconds = captureTimeMicroseconds
        self.data = data
    }
}

/// A cursor image for streams with a separate cursor: premultiplied BGRA, rows top to bottom.
public struct CursorShape: Sendable, Equatable {
    public let streamID: UInt8
    /// Changes whenever the image changes.
    public let shapeID: UInt32
    public let width: Int
    public let height: Int
    public let hotspotX: Int
    public let hotspotY: Int
    public let bgra: Data

    public init(
        streamID: UInt8, shapeID: UInt32, width: Int, height: Int, hotspotX: Int, hotspotY: Int, bgra: Data
    ) {
        self.streamID = streamID
        self.shapeID = shapeID
        self.width = width
        self.height = height
        self.hotspotX = hotspotX
        self.hotspotY = hotspotY
        self.bgra = bgra
    }
}

/// Where the cursor's hotspot is, in stream pixels (may lie outside the stream).
public struct CursorPosition: Sendable, Equatable {
    public let streamID: UInt8
    public let isVisible: Bool
    public let shapeID: UInt32
    public let x: Int32
    public let y: Int32
    /// Core clock, microseconds.
    public let captureTimeMicroseconds: UInt64

    public init(
        streamID: UInt8, isVisible: Bool, shapeID: UInt32, x: Int32, y: Int32, captureTimeMicroseconds: UInt64
    ) {
        self.streamID = streamID
        self.isVisible = isVisible
        self.shapeID = shapeID
        self.x = x
        self.y = y
        self.captureTimeMicroseconds = captureTimeMicroseconds
    }
}

public struct StreamStatistics: Sendable, Equatable {
    public let streamID: UInt8
    public let lossPermille: Int
    public let framesPerSecond: Int
    public let bitrateKbps: Int
    /// Viewer: capture to delivery; 0 if unknown.
    public let latencyMicroseconds: Int
    public let framesDropped: UInt64
    public let retransmittedFragments: UInt64
    public let keyframeRequests: UInt64

    init(_ raw: osplay_stream_stats) {
        streamID = raw.stream_id
        lossPermille = Int(raw.loss_permille)
        framesPerSecond = Int(raw.frames_per_second)
        bitrateKbps = Int(raw.bitrate_kbps)
        latencyMicroseconds = Int(raw.latency_us)
        framesDropped = raw.frames_dropped
        retransmittedFragments = raw.retransmitted_fragments
        keyframeRequests = raw.keyframe_requests
    }
}

/// The sound a host sends (protocol 1.3): Opus at 48 kHz.
public struct AudioFormat: Sendable, Equatable {
    public static let sampleRate = Int(OSPLAY_AUDIO_SAMPLE_RATE)

    public let channels: Int
    public let frameDurationMicroseconds: Int
    public let bitrateKbps: Int

    public init(channels: Int, frameDurationMicroseconds: Int, bitrateKbps: Int) {
        self.channels = channels
        self.frameDurationMicroseconds = frameDurationMicroseconds
        self.bitrateKbps = bitrateKbps
    }

    init(_ raw: osplay_audio_config) {
        self.init(
            channels: Int(raw.channels), frameDurationMicroseconds: Int(raw.frame_duration_us),
            bitrateKbps: Int(raw.bitrate_kbps))
    }

    var raw: osplay_audio_config {
        osplay_audio_config(
            sample_rate_hz: UInt32(OSPLAY_AUDIO_SAMPLE_RATE), channels: UInt8(clamping: channels),
            frame_duration_us: UInt16(clamping: frameDurationMicroseconds), bitrate_kbps: UInt16(clamping: bitrateKbps))
    }
}

public struct AudioStatistics: Sendable, Equatable {
    public let bitrateKbps: Int
    /// Viewer: the reserve held against network jitter, and its target.
    public let bufferedMicroseconds: Int
    public let targetMicroseconds: Int
    /// Viewer: capture to playback, before the device's own latency; 0 if unknown.
    public let latencyMicroseconds: Int
    public let concealedFrames: UInt64
    public let latePackets: UInt64
    public let underruns: UInt64

    public init(
        bitrateKbps: Int, bufferedMicroseconds: Int = 0, targetMicroseconds: Int = 0, latencyMicroseconds: Int = 0,
        concealedFrames: UInt64 = 0, latePackets: UInt64 = 0, underruns: UInt64 = 0
    ) {
        self.bitrateKbps = bitrateKbps
        self.bufferedMicroseconds = bufferedMicroseconds
        self.targetMicroseconds = targetMicroseconds
        self.latencyMicroseconds = latencyMicroseconds
        self.concealedFrames = concealedFrames
        self.latePackets = latePackets
        self.underruns = underruns
    }

    init(_ raw: osplay_audio_stats) {
        self.init(
            bitrateKbps: Int(raw.bitrate_kbps), bufferedMicroseconds: Int(raw.buffered_us),
            targetMicroseconds: Int(raw.target_us), latencyMicroseconds: Int(raw.latency_us),
            concealedFrames: raw.concealed_frames, latePackets: raw.late_packets, underruns: raw.underruns)
    }
}

public struct SessionStatistics: Sendable, Equatable {
    public let roundTripMicroseconds: Int
    /// Peer clock minus local clock.
    public let clockOffsetMicroseconds: Int64
    public let datagramsRejected: UInt64
    public let streams: [StreamStatistics]
    /// Present while the host sends sound.
    public var audio: AudioStatistics? = nil
}

public enum SessionLogLevel: Sendable {
    case debug
    case info
    case warning
    case error

    init(_ raw: osplay_log_level) {
        switch raw {
        case OSPLAY_LOG_DEBUG: self = .debug
        case OSPLAY_LOG_INFO: self = .info
        case OSPLAY_LOG_WARNING: self = .warning
        default: self = .error
        }
    }
}

/// Everything a session reports, in the order the core reported it.
/// Mouse coordinates are normalized over the Windows viewer's presentation surface.
public struct ViewerMouseEvent: Sendable, Equatable {
    public enum Kind: Sendable { case move, buttonDown, buttonUp, scroll, enterBuiltIn }

    public let streamID: UInt8
    public let kind: Kind
    public let x: UInt16
    public let y: UInt16
    public let button: UInt8
    public let wheelX: Int16
    public let wheelY: Int16

    init?(_ raw: osplay_mouse_event) {
        switch raw.kind {
        case OSPLAY_MOUSE_MOVE: kind = .move
        case OSPLAY_MOUSE_BUTTON_DOWN: kind = .buttonDown
        case OSPLAY_MOUSE_BUTTON_UP: kind = .buttonUp
        case OSPLAY_MOUSE_SCROLL: kind = .scroll
        case OSPLAY_MOUSE_ENTER_BUILTIN: kind = .enterBuiltIn
        default: return nil
        }
        streamID = raw.stream_id
        x = raw.x
        y = raw.y
        button = raw.button
        wheelX = raw.wheel_x
        wheelY = raw.wheel_y
    }
}

public enum SessionEvent: Sendable {
    /// `reason` is set when the session closed because of an error.
    case state(SessionState, reason: CoreError?)
    case peer(PeerInfo)
    /// First pairing: show the six-digit code, then call `confirmPairing`.
    case pairingCode(UInt32, peerPublicKey: [UInt8])
    /// Both users accepted: store the key as trusted.
    case paired(peerPublicKey: [UInt8])
    /// Host: the viewer's monitors and what it decodes; answer with `configureStreams`, every
    /// stream within those limits.
    case viewerMonitors([MonitorDescription], viewer: SessionCapabilities = .unlimited)
    /// Viewer: a stream the host is about to send.
    case streamConfiguration(StreamConfiguration)
    /// Host: encode a keyframe for this stream next.
    case keyframeRequested(streamID: UInt8)
    /// The peer stopped a stream for good (e.g. the viewer's monitor was unplugged).
    case streamStopped(streamID: UInt8)
    /// Viewer: a complete frame, in order.
    case accessUnit(AccessUnit)
    /// Viewer: a new cursor image (separate cursor mode).
    case cursorShape(CursorShape)
    /// Viewer: the newest cursor position.
    case cursorPosition(CursorPosition)
    /// A Windows viewer requests or cancels host mouse control.
    case mouseControlRequested(Bool)
    case mouseControlChanged(Bool)
    case mouseEvent(ViewerMouseEvent)
    case statistics(SessionStatistics)
    case log(SessionLogLevel, String)
    /// The peer asks to reverse the roles: answer with `answerRoleSwap` (the key names the peer to
    /// reconnect to after the swap).
    case roleSwapRequested(peerPublicKey: [UInt8])
    /// The answer to `requestRoleSwap`; after `.accepted` the peer closes the session.
    case roleSwapAnswered(RoleSwapAnswer, peerPublicKey: [UInt8])
    /// Host: encode this stream at this bitrate from now on (adapted to the link).
    case bitrateTarget(streamID: UInt8, kbps: Int)
    /// Viewer: the host sends sound in this format from now on; open the audio output and fill it
    /// with `readAudio`. Comes again when the format changes.
    case audioConfiguration(AudioFormat)
    /// Viewer: the host stopped sending sound; close the audio output.
    case audioStopped
}

/// The outcome of a role swap request.
public enum RoleSwapAnswer: Sendable, Equatable {
    case accepted
    /// The other side lacks a permission, driver or service to host.
    case cannotHost
    /// The other side cannot swap right now.
    case busy
    /// No answer within 10 seconds.
    case noAnswer

    init(_ raw: osplay_role_swap_answer) {
        switch raw {
        case OSPLAY_ROLE_SWAP_ACCEPTED: self = .accepted
        case OSPLAY_ROLE_SWAP_CANNOT_HOST: self = .cannotHost
        case OSPLAY_ROLE_SWAP_BUSY: self = .busy
        default: self = .noAnswer
        }
    }

    var raw: osplay_role_swap_answer {
        switch self {
        case .accepted: OSPLAY_ROLE_SWAP_ACCEPTED
        case .cannotHost: OSPLAY_ROLE_SWAP_CANNOT_HOST
        case .busy: OSPLAY_ROLE_SWAP_BUSY
        case .noAnswer: OSPLAY_ROLE_SWAP_NO_ANSWER
        }
    }
}

/// This device as the session presents it to the peer.
public struct SessionDevice: Sendable {
    public let identity: DeviceIdentity
    public let name: String
    public let capabilities: SessionCapabilities

    public init(identity: DeviceIdentity, name: String, capabilities: SessionCapabilities) {
        self.identity = identity
        self.name = name
        self.capabilities = capabilities
    }
}
