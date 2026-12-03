import Carbon.HIToolbox
import CoreBridge
import Foundation

/// The macOS app's tunable values; those the iPad app shares are in `Shared/App/SharedTunables.swift`.
/// Protocol constants live in `core`, not here.
extension Tunables {
    enum VirtualDisplay {
        /// Mac host: up to three displays per viewer, within the shared display budget.
        static let maximumDisplayCount = 3
        /// Mac host: virtual displays across all viewers at once (DECISIONS.md, 2026-10-25).
        static let maximumTotalCount = 4
        static let pixelWidthRange = 640...7680
        static let pixelHeightRange = 480...4320
        static let refreshRateRange = 24.0...240.0
        /// "Looks like" sizes offered as fractions of the remote monitor's native pixel size.
        /// macOS adds its own standard sizes on top of these.
        static let looksLikeScaleFactors: [Double] = [1.0, 0.75, 0.5]
        /// How long to wait for a new display's modes to become visible to the app.
        static let readinessTimeout: Duration = .seconds(3)
        static let readinessPollInterval: Duration = .milliseconds(50)
    }

    enum Encoding {
        /// Bits per pixel per frame per quality preset: High (0.1) gives ~22 Mbit/s for 1440p60.
        static let balancedBitsPerPixel = 0.06
        static let highBitsPerPixel = 0.1
        static let ultraBitsPerPixel = 0.16
        static let bitrateRangeKbps = 2_000...80_000
        /// Rate control may exceed the average by this factor within one second.
        static let peakBitrateFactor = 1.5
        /// Safety-net keyframe interval in seconds; keyframes normally come on request.
        static let maximumKeyframeInterval = 60.0
        static let profile = H264Profile.high
        /// Frames a P-frame may reference, with low-latency rate control. VideoToolbox's default (12)
        /// makes decoders that ignore the stream's "no reordering" hint (TV chips) hold 12 frames
        /// before showing one: about 200 ms at 60 fps, and the last frames of a still screen (the
        /// cursor) never appear.
        static let referenceFrames = 1
        /// The boxes a stream is fitted into for each stream size setting (DEVPLAN Phase 13c).
        static let streamBox720 = (width: 1280, height: 720)
        static let streamBox1080 = (width: 1920, height: 1080)
        static let streamBox1440 = (width: 2560, height: 1440)

    }

    enum Menu {
        /// The menu bar icon appears shortly after launch; opening the menu waits for it this often.
        static let openAttempts = 20
        static let openRetry: Duration = .milliseconds(250)
    }

    enum Onboarding {
        /// How often the permissions window rereads Screen Recording access.
        static let pollInterval: Duration = .seconds(1)
    }

    enum Logs {
        /// Copy diagnostics includes this many of the newest log lines.
        static let diagnosticsLines = 300
        /// How far back an exported log reaches (the current run only: the store is per process).
        static let exportWindow: TimeInterval = 24 * 60 * 60
    }

    enum Updates {
        static let latestReleaseURL = URL(string: "https://api.github.com/repos/akinalpfdn/osplay/releases/latest")
        static let releasesPage = URL(string: "https://github.com/akinalpfdn/osplay/releases")
        /// The automatic check runs at most this often.
        static let interval: TimeInterval = 24 * 60 * 60
        static let timeout: TimeInterval = 15
    }

    enum Connection {
        /// Pause before sharing listens again after a session ended.
        static let relistenDelay: Duration = .seconds(1)
        /// After a role swap, how long viewing waits for the other computer to advertise itself.
        static let swapReconnectTimeout: Duration = .seconds(20)
        /// Pause before a dropped viewer tries its host again (an old advertisement can refuse at
        /// once; this keeps that from becoming a tight loop).
        static let reconnectDelay: Duration = .seconds(2)
        /// While sharing, how often an iPad on the cable is tried; it answers once its user picks
        /// the cable (TAB-03).
        static let usbRetryDelay: Duration = .seconds(2)
        /// Android on the cable (TAB-05): how long after a device appears its interfaces are read,
        /// how many times one device is switched to Osplay's accessory per sharing (Android falls back
        /// to its normal mode when macOS has not allowed the accessory within 10 s), and the time
        /// limit of each switching request.
        static let accessoryProbeDelay: TimeInterval = 0.5
        static let accessorySwitchAttempts = 3
        static let accessoryControlTimeoutMilliseconds: UInt32 = 1000
        /// Capabilities this Mac announces in either role.
        static let maximumWidth = 7680
        static let maximumHeight = 4320
        static let maximumRefreshHz = 240
    }

    enum Host {
        /// Virtual displays offer HiDPI "looks like" sizes; per-peer choice arrives in Phase 11.
        static let defaultHiDPI = true
        /// Viewer monitors scaled at least this much start in the crisp HiDPI resolution; others
        /// start at one point per pixel.
        static let hiDPIMinimumScalePercent = 150
        /// A viewer monitor of unknown size (0 mm: a TV, a projector) is given the size its pixels
        /// have at this density times its scale, as a desktop monitor at 100% has about 96 dpi.
        static let unknownSizeDotsPerInch = 96.0
        /// Upper bound for the requested rate. Capture, encoding and the link may deliver fewer frames.
        static let maximumRefreshMillihertz: UInt32 = 165_000
    }

    enum Capture {
        /// Buffers ScreenCaptureKit may have in flight; one stays with the encoder and one is kept
        /// as the last frame for keyframe re-sends, so this must leave room for both.
        static let queueDepth = 5
        /// Capture may run this much faster than the stream's refresh rate; the display itself
        /// limits it to real changes, so this only absorbs timing jitter.
        static let frameRateHeadroom = 2.0
        /// A new virtual display appears in ScreenCaptureKit's display list shortly after creation.
        static let displayLookupTimeout: Duration = .seconds(3)
        static let displayLookupInterval: Duration = .milliseconds(100)
    }

    /// The sound a Mac host sends (AUD-02): stereo Opus in 10 ms frames, as the core recommends
    /// (DECISIONS.md, 2026-11-20).
    enum Audio {
        static let sampleRate = AudioFormat.sampleRate
        static let channels = 2
        static let frameDurationMicroseconds = 10_000
        static let bitrateKbps = 128
        /// Room for one tap buffer after conversion; taps deliver a few hundred to a few thousand frames.
        static let conversionCapacityFrames: UInt32 = 16_384
        static var format: AudioFormat {
            AudioFormat(
                channels: channels, frameDurationMicroseconds: frameDurationMicroseconds, bitrateKbps: bitrateKbps)
        }
    }

    #if DEBUG
        enum Developer {
            /// Peer ID for test displays, so their arrangement persists between debug sessions.
            static let testPeerID = Data("osplay-developer-test-peer".utf8)
            static let testRefreshRate = 60.0
            /// 27-inch 16:9 panel; only influences which sizes macOS recommends.
            static let testPhysicalSizeMillimeters = CGSize(width: 597, height: 336)
            /// Host media test: the monitor the in-process viewer offers (Phase 6 acceptance size).
            static let hostTestMonitor = (width: 2560, height: 1440, refreshMillihertz: UInt32(60_000))
            static let hostTestDeviceName = "Osplay Host Test"
            /// Viewer loopback: the virtual display it hosts and views.
            static let loopbackMonitor = (width: 1920, height: 1080, refreshMillihertz: UInt32(60_000))
            static let loopbackDeviceName = "Osplay Loopback"
            static let freezeDelay: Duration = .seconds(5)
            /// Simulated TV: a TV's mode and the scale a TV app offers (watched from across a room).
            static let simulatedTVRefreshMillihertz: UInt32 = 60_000
            static let simulatedTVScalePercent = 200
            /// Frame intervals the pacing statistics cover (5 s at 60 fps).
            static let pacingWindow = 300
            static let statisticsRefreshInterval: Duration = .milliseconds(500)
            /// Debug `.h264` dumps go to ~/Movies/Osplay.
            static var dumpDirectory: URL {
                let movies =
                    FileManager.default.urls(for: .moviesDirectory, in: .userDomainMask).first
                    ?? FileManager.default.homeDirectoryForCurrentUser.appending(path: "Movies")
                return movies.appending(path: "Osplay")
            }
            static let testResolutions: [DisplaySize] = [
                DisplaySize(width: 2560, height: 1440),
                DisplaySize(width: 1920, height: 1080),
                DisplaySize(width: 2560, height: 1664),
                DisplaySize(width: 3840, height: 2160),
            ]
        }
    #endif
}

/// The Mac viewer's values on top of the shared ones.
extension Tunables.Viewer {
    /// The local pointer hides after this many seconds without movement over a viewer.
    static let cursorIdleDelay: TimeInterval = 2
    /// The default toggle hotkey (User decision: ⌃⌥⌘V); configurable from Phase 11.
    static let toggleHotkey = Hotkey(keyCode: UInt32(kVK_ANSI_V), modifiers: [.control, .option, .command])
    /// The default role swap hotkey (Phase 12b): ⌃⌥⌘S, next to the toggle.
    static let swapHotkey = Hotkey(keyCode: UInt32(kVK_ANSI_S), modifiers: [.control, .option, .command])
    /// The default stats overlay hotkey (Phase 13): ⌃⌥⌘I.
    static let statsHotkey = Hotkey(keyCode: UInt32(kVK_ANSI_I), modifiers: [.control, .option, .command])

    /// Debug loopback windows open at half the stream's size.
    static func loopbackWindowSize(streamWidth: Int, streamHeight: Int) -> CGSize {
        CGSize(width: streamWidth / 2, height: streamHeight / 2)
    }
}
