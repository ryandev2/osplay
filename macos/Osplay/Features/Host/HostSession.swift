import CoreBridge
import CoreGraphics
import Foundation
import OSLog

/// The part of a core session the host uses; `CoreSession` in the app, a fake in tests.
protocol HostCoreSession: AnyObject, Sendable {
    var events: AsyncStream<SessionEvent> { get }
    func confirmPairing(_ accepted: Bool) throws(CoreError)
    func requestRoleSwap() throws(CoreError)
    func answerRoleSwap(_ answer: RoleSwapAnswer) throws(CoreError)
    func setMouseControl(_ enabled: Bool, allowsBuiltInDisplay: Bool) throws(CoreError)
    var usesLocalMouseCursor: Bool { get }
    var usesMouseCursorShapes: Bool { get }
    var usesMouseCursorPosition: Bool { get }
    func push(_ shape: CursorShape) throws(CoreError)
    func push(_ position: CursorPosition) throws(CoreError)
    var supportsBuiltInMouseTarget: Bool { get }
    func setMouseTargetVisibleBottom(streamID: UInt8, y: UInt16) throws(CoreError)
    func leaveBuiltInMouseTarget() throws(CoreError)
    func configureStreams(_ streams: [StreamConfiguration]) throws(CoreError)
    func push(_ unit: AccessUnit) throws(CoreError)
    func startAudio(_ format: AudioFormat) throws(CoreError)
    func pushAudio(
        _ samples: UnsafeBufferPointer<Float>, channels: Int, captureTimeMicroseconds: UInt64) throws(CoreError)
    func stopAudio() throws(CoreError)
    func close()
    func closeForSleep()
    func refuseBusy()
}

extension CoreSession: HostCoreSession {}

/// What the host applies when a viewer's monitors arrive; read then, so settings changed while
/// waiting for a viewer take effect.
struct HostDisplayPolicy: Sendable {
    /// The viewer's identity; virtual displays derive theirs from it so macOS remembers the
    /// arrangement per viewer.
    var peerID: Data
    var hiDPI: HiDPIChoice = .automatic
    /// The last arrangement of this viewer's monitors (empty: a row to the right).
    var arrangement: [ArrangedMonitor] = []
    var quality: QualityPreset = .high
    /// The developer tools stream at the monitor's size; the app passes the user's setting.
    var streamSize: StreamSizePreset = .native
    /// Physical pixels reserved at the bottom of the third Windows monitor.
    var rightDisplayInset: Int = 0
}

/// Why a host session ended other than by an orderly close.
enum HostSessionError: Error, Equatable, Sendable {
    /// Screen Recording is not allowed; nothing was started.
    case screenRecordingPermissionMissing
    case display(VirtualDisplayError)
    case stream(StreamFailure)
    case session(CoreError)
}

/// Why the Mac's sound could not go to the viewer; the session itself goes on.
enum HostSoundError: Error, Equatable, Sendable {
    /// The viewer plays no sound (an older Osplay, or a device without audio output).
    case viewerPlaysNoSound
    case capture(AudioCaptureError)
    case session(CoreError)
}

/// Owns one host session: the core session, the virtual displays standing in for the viewer's
/// monitors, and a capture → encode pipeline per display (DEVPLAN Architecture, `Features/Host`).
actor HostSession {
    enum Event: Sendable {
        case state(SessionState)
        /// The viewer introduced itself.
        case peer(PeerInfo)
        /// First contact: show the code; answer with `confirmPairing`.
        case pairingCode(UInt32, peerPublicKey: [UInt8])
        /// Both users accepted: store the key as trusted.
        case paired(peerPublicKey: [UInt8])
        /// Streams are configured; each runs on the virtual display with the given ID.
        case streaming([LentDisplay])
        case statistics(SessionStatistics)
        case mouseControlRequested(Bool, supportsBuiltInDisplay: Bool)
        case mouseControlChanged(Bool)
        case mouseBuiltInExited(preservesButtons: Bool)
        case mouseInput(ViewerMouseEvent, MouseInputTarget)
        /// The other computer asks to reverse the roles; answer with `answerRoleSwap`.
        case roleSwapRequested(peerPublicKey: [UInt8])
        /// The answer to `requestRoleSwap`; after `.accepted` the session closes.
        case roleSwapAnswered(RoleSwapAnswer, peerPublicKey: [UInt8])
        /// Whether the viewer can play this Mac's sound; known with its monitors.
        case viewerPlaysAudio(Bool)
        /// The Mac's sound goes to this viewer (true) or stays on the Mac (false).
        case sound(Bool)
    }

    nonisolated let events: AsyncStream<Event>
    private let eventSink: AsyncStream<Event>.Continuation
    private let core: any HostCoreSession
    private let displays: any DisplayLending
    private let captures: any ScreenCaptureMaking
    private let encoders: any VideoEncoderMaking
    private let permissions: any PermissionChecking
    private let audioCaptures: any SystemAudioCaptureMaking
    private var audioCapture: (any SystemAudioCapturing)?
    private var viewerPlaysAudio = false
    private var viewerPlatform: PeerPlatform?
    private var viewerProtocolMinor: UInt8 = 0
    private let policy: @Sendable () async -> HostDisplayPolicy
    private let budget: DisplayBudget
    private let dump: StreamDump?
    private let nativeCursorLocation: @MainActor @Sendable () -> NativeCursorLocation?
    private var pipelines: [UInt8: StreamPipeline] = [:]
    private var mouseTargets: [UInt8: MouseInputTarget] = [:]
    private var builtInMouseTarget: MouseInputTarget?
    private var captureUsesWindowsCursor = false
    private var cursorUpdates: Task<Void, Never>?
    private var lastCursorImage: SystemCursorImage?
    private var cursorShapeID: UInt32 = 0
    private var lastCursorSend: UInt64?
    private var cursorResendInterval: UInt64 = 0
    private var lastCursorStream: UInt8?
    private var lastPublishedLocalPoint: CGPoint?
    private var lastPositionSend: UInt64 = 0
    private var viewerInputAt: UInt64 = 0
    /// Taken from `budget` for this viewer; given back as its displays go.
    private var heldDisplays = 0
    private var failure: HostSessionError?

    init(
        core: any HostCoreSession, policy: @escaping @Sendable () async -> HostDisplayPolicy,
        displays: any DisplayLending, budget: DisplayBudget = DisplayBudget(),
        captures: any ScreenCaptureMaking, encoders: any VideoEncoderMaking, permissions: any PermissionChecking,
        audioCaptures: any SystemAudioCaptureMaking = ProcessTapCaptureFactory(), dumpDirectory: URL? = nil,
        nativeCursorLocation: @escaping @MainActor @Sendable () -> NativeCursorLocation? = { nil }
    ) {
        self.audioCaptures = audioCaptures
        self.nativeCursorLocation = nativeCursorLocation
        self.core = core
        self.policy = policy
        self.displays = displays
        self.budget = budget
        self.captures = captures
        self.encoders = encoders
        self.permissions = permissions
        dump = dumpDirectory.map { StreamDump(directory: $0) }
        (events, eventSink) = AsyncStream.makeStream(of: Event.self)
    }

    /// Runs until the session closes. Returns `nil` for an orderly close (Bye from either side).
    func run() async -> HostSessionError? {
        defer { eventSink.finish() }
        guard permissions.hasScreenRecordingAccess else {
            core.close()
            return .screenRecordingPermissionMissing
        }
        for await event in core.events {
            switch event {
            case .viewerMonitors(let monitors, let viewer):
                viewerPlaysAudio = viewer.playsAudio
                eventSink.yield(.viewerPlaysAudio(viewer.playsAudio))
                await startStreams(for: monitors, viewer: viewer)
            case .keyframeRequested(let streamID):
                pipelines[streamID]?.requestKeyframe()
            case .bitrateTarget(let streamID, let kbps):
                pipelines[streamID]?.setBitrate(kbps: kbps)
            case .audioConfiguration, .audioStopped:
                break  // viewer-only
            case .streamStopped(let streamID):
                await stopStream(streamID)
            case .state(let state, let reason):
                eventSink.yield(.state(state))
                if state == .closed {
                    stopSound()
                    await stopStreams()
                    core.close()  // releases the core session also after closeForSleep
                    // A viewer leaving or going to sleep is a normal end for a host.
                    if failure == nil, let reason, reason != .connectionClosed, reason != .peerSleeping {
                        failure = .session(reason)
                    }
                    return failure
                }
            case .mouseControlRequested(let enabled):
                eventSink.yield(
                    .mouseControlRequested(
                        enabled,
                        supportsBuiltInDisplay: core.supportsBuiltInMouseTarget
                            && MouseInputTarget.builtInDisplay() != nil))
            case .mouseControlChanged(let enabled):
                if !enabled { builtInMouseTarget = nil }
                eventSink.yield(.mouseControlChanged(enabled))
                await updateCursorCapture(enabled && core.usesLocalMouseCursor)
            case .mouseEvent(let mouse):
                viewerInputAt = CoreClock.microseconds
                if mouse.streamID == CoreSession.builtInMouseTarget {
                    handleBuiltInMouse(mouse)
                } else if let target = mouseTargets[mouse.streamID] {
                    eventSink.yield(.mouseInput(mouse, target))
                }
            case .statistics(let statistics):
                eventSink.yield(.statistics(statistics))
            case .log(let level, let message):
                log(level, message)
            case .peer(let peer):
                // With every display taken the viewer is turned away before it pairs.
                if budget.isExhausted {
                    refuseBusy()
                } else {
                    viewerPlatform = peer.platform
                    viewerProtocolMinor = peer.protocolMinor
                    eventSink.yield(.peer(peer))
                }
            case .pairingCode(let code, let key):
                eventSink.yield(.pairingCode(code, peerPublicKey: key))
            case .paired(let key):
                eventSink.yield(.paired(peerPublicKey: key))
            case .roleSwapRequested(let key):
                eventSink.yield(.roleSwapRequested(peerPublicKey: key))
            case .roleSwapAnswered(let answer, let key):
                eventSink.yield(.roleSwapAnswered(answer, peerPublicKey: key))
            case .streamConfiguration, .accessUnit, .cursorShape, .cursorPosition:
                break  // viewer-only
            }
        }
        stopSound()
        await stopStreams()
        return failure
    }

    /// Sends this Mac's sound to the viewer, muted on the Mac (true), or plays it on the Mac again
    /// (false). The session must be streaming.
    func setSound(_ on: Bool) throws(HostSoundError) {
        guard on else {
            guard audioCapture != nil else { return }
            stopSound()
            do throws(CoreError) {
                try core.stopAudio()
            } catch {
                Log.audio.info("Audio stop not sent: \(String(describing: error), privacy: .public)")
            }
            eventSink.yield(.sound(false))
            return
        }
        guard audioCapture == nil else { return }
        guard viewerPlaysAudio else { throw .viewerPlaysNoSound }
        do throws(CoreError) {
            try core.startAudio(Tunables.Audio.format)
        } catch {
            throw .session(error)
        }
        let core = core
        let capture = audioCaptures.makeCapture { samples, captureTime in
            // Fails only once the session is closing; the sound is then of no use.
            try? core.pushAudio(samples, channels: Tunables.Audio.channels, captureTimeMicroseconds: captureTime)
        }
        do throws(AudioCaptureError) {
            try capture.start()
        } catch {
            try? core.stopAudio()  // best effort: the viewer then closes its audio device
            throw .capture(error)
        }
        audioCapture = capture
        eventSink.yield(.sound(true))
    }

    private func stopSound() {
        audioCapture?.stop()
        audioCapture = nil
    }

    /// Ends the session with Bye; `run` returns once the core reports `.closed`.
    func stop() {
        core.close()
    }

    /// Ends the session telling the other computer this Mac is going to sleep (it waits for it).
    func stopForSleep() {
        core.closeForSleep()
    }

    /// Answers `.pairingCode` with the local user's decision.
    func confirmPairing(_ accepted: Bool) {
        do throws(CoreError) {
            try core.confirmPairing(accepted)
        } catch {
            Log.host.error("Pairing answer failed: \(String(describing: error), privacy: .public)")
        }
    }

    /// Asks the other computer to reverse the roles; throws when it cannot be asked now.
    func requestRoleSwap() throws(CoreError) {
        try core.requestRoleSwap()
    }

    /// Answers `.roleSwapRequested`; `.accepted` closes the session.
    func answerRoleSwap(_ answer: RoleSwapAnswer) {
        do throws(CoreError) {
            try core.answerRoleSwap(answer)
        } catch {
            Log.host.error("Role swap answer failed: \(String(describing: error), privacy: .public)")
        }
    }

    func setMouseControl(_ enabled: Bool, allowsBuiltInDisplay: Bool = false) throws(CoreError) {
        let target = enabled && allowsBuiltInDisplay ? MouseInputTarget.builtInDisplay() : nil
        if enabled, allowsBuiltInDisplay, target == nil { throw .invalidState }
        if target != nil {
            for (streamID, mouseTarget) in mouseTargets where mouseTarget.visibleHeight < mouseTarget.fullHeight {
                let bottom = UInt16((mouseTarget.visibleHeight - 1) * Int(UInt16.max) / (mouseTarget.fullHeight - 1))
                try core.setMouseTargetVisibleBottom(streamID: streamID, y: bottom)
            }
        }
        try core.setMouseControl(enabled, allowsBuiltInDisplay: target != nil)
        builtInMouseTarget = target
    }

    private func updateCursorCapture(_ useWindowsCursor: Bool) async {
        guard captureUsesWindowsCursor != useWindowsCursor else { return }
        cursorUpdates?.cancel()
        cursorUpdates = nil
        captureUsesWindowsCursor = useWindowsCursor
        let livePipelines = Array(pipelines.values)
        var updatedAll = true
        for pipeline in livePipelines {
            if !(await pipeline.setCursorVisible(!useWindowsCursor)) { updatedAll = false }
        }
        guard useWindowsCursor, core.usesMouseCursorShapes else { return }
        if !updatedAll {
            // The new viewer waits for cursor metadata. Keep the captured Mac cursor as the
            // fallback if ScreenCaptureKit cannot disable it on all displays.
            for pipeline in livePipelines { _ = await pipeline.setCursorVisible(true) }
            return
        }

        lastCursorImage = nil
        lastCursorSend = nil
        lastCursorStream = nil
        lastPublishedLocalPoint = nil
        lastPositionSend = 0
        viewerInputAt = CoreClock.microseconds
        cursorUpdates = Task { [weak self] in
            // Let the first clean frames from the updated capture reach Windows before showing
            // the native pointer over the previously presented frame.
            do { try await Task.sleep(for: .milliseconds(90)) } catch { return }
            while !Task.isCancelled {
                guard await self?.publishCursorImage() == true else { return }
                do { try await Task.sleep(for: .milliseconds(25)) } catch { return }
            }
        }
    }

    private func publishCursorImage() async -> Bool {
        guard captureUsesWindowsCursor, let fallbackStream = mouseTargets.keys.min() else { return false }
        let followsHost = core.usesMouseCursorPosition
        let local = followsHost ? await nativeCursorLocation() : nil
        let bounds = mouseTargets.values.map { CGDisplayBounds($0.displayID) }
        let image = await SystemCursorImage.sample(in: bounds)
        guard !Task.isCancelled, captureUsesWindowsCursor, mouseTargets[fallbackStream] != nil else { return false }

        var streamID = fallbackStream
        var localPoint: CGPoint?
        if let local, local.time > viewerInputAt, image != nil {
            for (id, target) in mouseTargets {
                if let point = target.viewerPosition(of: local.point, in: CGDisplayBounds(target.displayID)) {
                    streamID = id
                    localPoint = point
                    break
                }
            }
        }
        if localPoint != nil, builtInMouseTarget?.builtInLocation != nil {
            // The trackpad crossed into a shared display while Windows owned the physical panel.
            // End the relative handoff before telling the viewer where the Mac cursor is now.
            guard (try? core.leaveBuiltInMouseTarget()) != nil else { return true }
            builtInMouseTarget?.builtInLocation = nil
            publishBuiltInExit()
        }

        let now = CoreClock.microseconds
        let imageChanged = lastCursorSend == nil || image != lastCursorImage
        let shapeChanged = imageChanged || streamID != lastCursorStream
        let resendShape = shapeChanged || lastCursorSend.map { now - $0 >= cursorResendInterval } != false
        let sendPosition =
            resendShape || localPoint != lastPublishedLocalPoint
            || (localPoint != nil && now - lastPositionSend >= 120_000)
        guard sendPosition else { return true }
        let nextShapeID = imageChanged ? max(1, cursorShapeID &+ 1) : cursorShapeID
        let metadataOnly = followsHost ? -1 : 0
        do throws(CoreError) {
            if resendShape, let image { try core.push(image.shape(streamID: streamID, id: nextShapeID)) }
            try core.push(
                CursorPosition(
                    streamID: streamID, isVisible: image != nil, shapeID: nextShapeID,
                    x: Int32(localPoint.map(\.x) ?? CGFloat(metadataOnly)),
                    y: Int32(localPoint.map(\.y) ?? CGFloat(metadataOnly)), captureTimeMicroseconds: now))
            if resendShape {
                cursorShapeID = nextShapeID
                lastCursorImage = image
                lastCursorSend = now
                lastCursorStream = streamID
                // Retry lost shape fragments promptly once, then keep updates infrequent while idle.
                cursorResendInterval = shapeChanged ? 120_000 : 3_000_000
            }
            lastPublishedLocalPoint = localPoint
            lastPositionSend = now
        } catch {
            // Mouse ownership or the stream can change while this update is in flight.
            // Try again on the next tick as long as the cursor task still owns the grant.
            return true
        }
        return true
    }

    private func handleBuiltInMouse(_ mouse: ViewerMouseEvent) {
        guard var target = builtInMouseTarget,
            CGDisplayIsBuiltin(target.displayID) != 0,
            CGDisplayIsActive(target.displayID) != 0,
            CGDisplayIsInMirrorSet(target.displayID) == 0
        else {
            try? setMouseControl(false)
            eventSink.yield(.mouseControlChanged(false))
            return
        }
        let bounds = CGDisplayBounds(target.displayID)
        if mouse.kind == .enterBuiltIn {
            target.builtInLocation = CGPoint(
                x: bounds.minX + CGFloat(mouse.x) / CGFloat(UInt16.max) * (bounds.width - 1),
                y: bounds.minY + min(8, bounds.height - 1))
        } else if let current = target.builtInLocation, mouse.kind == .move {
            let x = current.x + CGFloat(Int16(bitPattern: mouse.x))
            let y = current.y + CGFloat(Int16(bitPattern: mouse.y))
            if y < bounds.minY {
                target.builtInLocation = nil
                builtInMouseTarget = target
                do throws(CoreError) {
                    try core.leaveBuiltInMouseTarget()
                    publishBuiltInExit()
                } catch {
                    try? setMouseControl(false)
                    eventSink.yield(.mouseControlChanged(false))
                }
                return
            }
            target.builtInLocation = CGPoint(
                x: min(bounds.maxX - 1, max(bounds.minX, x)),
                y: min(bounds.maxY - 1, y))
        }
        guard target.builtInLocation != nil else { return }
        builtInMouseTarget = target
        eventSink.yield(.mouseInput(mouse, target))
    }

    private func publishBuiltInExit() {
        eventSink.yield(.mouseBuiltInExited(
            preservesButtons: viewerProtocolMinor >= Advertisement.mouseDragHandoffProtocolMinor))
    }

    /// Frames captured so far per stream, for diagnostics.
    func capturedFrameCounts() -> [UInt8: UInt64] {
        pipelines.mapValues(\.capturedFrameCount)
    }

    /// Files written by the debug dump, once the session has ended.
    func dumpFiles() -> [URL] {
        dump?.finish() ?? []
    }

    private func startStreams(for monitors: [MonitorDescription], viewer: SessionCapabilities) async {
        let granted = budget.take(upTo: min(monitors.count, Tunables.VirtualDisplay.maximumDisplayCount))
        guard granted > 0 else {
            refuseBusy()
            return
        }
        heldDisplays = granted
        let offered = monitors.prefix(granted).map(Self.capped)
        let policy = await policy()
        let virtualMonitors = Self.insetRightDisplay(
            offered, by: viewerPlatform == .windows && monitors.count == 3 ? policy.rightDisplayInset : 0)
        let lent: [LentDisplay]
        do {
            lent = try await displays.lend(
                virtualMonitors, peerID: policy.peerID, hiDPI: policy.hiDPI, arrangement: policy.arrangement)
        } catch {
            end(with: .display(error))
            return
        }
        var streams: [StreamConfiguration] = []
        for (index, pair) in zip(offered, lent).enumerated() {
            let (monitor, display) = pair
            let stream = Self.streamConfiguration(
                id: UInt8(index), for: monitor, quality: policy.quality, streamSize: policy.streamSize,
                viewer: viewer)
            streams.append(stream)
            // The viewer still receives a full-monitor frame with the damaged edge black.
            let contentHeight = Self.contentLength(stream.height, visible: display.monitor.heightPixels,
                                                   full: monitor.heightPixels)
            let contentWidth = Self.contentLength(stream.width, visible: display.monitor.widthPixels,
                                                  full: monitor.widthPixels)
            mouseTargets[stream.streamID] = MouseInputTarget(
                displayID: display.displayID, visibleHeight: contentHeight ?? stream.height, fullHeight: stream.height,
                visibleWidth: contentWidth, fullWidth: contentWidth.map { _ in stream.width })
            dump?.prepare(stream)
            pipelines[stream.streamID] = makePipeline(
                stream, displayID: display.displayID, contentHeight: contentHeight, contentWidth: contentWidth)
        }
        do {
            try core.configureStreams(streams)
            for streamID in pipelines.keys.sorted() {
                try await pipelines[streamID]?.start()
            }
        } catch let error as CoreError {
            end(with: .session(error))
            return
        } catch let error as StreamFailure {
            end(with: .stream(error))
            return
        } catch {
            end(with: .session(.internalFailure))
            return
        }
        eventSink.yield(.streaming(lent))
    }

    private static func contentLength(_ length: Int, visible: Int, full: Int) -> Int? {
        visible < full ? max(2, (length * visible / full) & ~1) : nil
    }

    private func makePipeline(
        _ stream: StreamConfiguration, displayID: CGDirectDisplayID, contentHeight: Int?, contentWidth: Int?
    ) -> StreamPipeline {
        let core = core
        let dump = dump
        return StreamPipeline(
            stream: stream, displayID: displayID, captures: captures, encoders: encoders, contentHeight: contentHeight,
            contentWidth: contentWidth,
            sink: { unit in
                // Fails only once the session is closing; the frame is then of no use.
                try? core.push(unit)
                dump?.write(unit)
            },
            onFailure: { [weak self] failure in
                Task { await self?.end(with: .stream(failure)) }
            })
    }

    /// Other viewers use every display this Mac can lend: an orderly end for this session.
    private func refuseBusy() {
        Log.host.info("Turned a viewer away: no virtual display left")
        core.refuseBusy()
    }

    /// Records the first failure and closes the session; `run` finishes the teardown.
    private func end(with error: HostSessionError) {
        guard failure == nil else { return }
        failure = error
        Log.host.error("Host session failed: \(String(describing: error), privacy: .public)")
        core.close()
    }

    /// The viewer dropped one stream (e.g. its monitor was unplugged): only that display goes.
    private func stopStream(_ streamID: UInt8) async {
        guard let pipeline = pipelines.removeValue(forKey: streamID) else { return }
        mouseTargets.removeValue(forKey: streamID)
        try? setMouseControl(false)
        eventSink.yield(.mouseControlChanged(false))
        await pipeline.stop()
        await displays.returnDisplay(pipeline.displayID)
        heldDisplays -= 1
        budget.giveBack(1)
    }

    private func stopStreams() async {
        cursorUpdates?.cancel()
        cursorUpdates = nil
        let running = pipelines.keys.sorted().compactMap { pipelines[$0] }
        pipelines.removeAll()
        mouseTargets.removeAll()
        builtInMouseTarget = nil
        for pipeline in running {
            await pipeline.stop()
        }
        await displays.returnAll()
        budget.giveBack(heldDisplays)
        heldDisplays = 0
    }

    /// Keep the viewer monitor’s native refresh rate up to the Mac host’s stream limit.
    static func capped(_ monitor: MonitorDescription) -> MonitorDescription {
        MonitorDescription(
            id: monitor.id, widthPixels: monitor.widthPixels, heightPixels: monitor.heightPixels,
            refreshMillihertz: min(monitor.refreshMillihertz, Tunables.Host.maximumRefreshMillihertz),
            physicalWidthMillimeters: monitor.physicalWidthMillimeters,
            physicalHeightMillimeters: monitor.physicalHeightMillimeters, scalePercent: monitor.scalePercent,
            name: monitor.name)
    }

    /// Reserve the third monitor's bottom in landscape and its right edge in portrait.
    private static func insetRightDisplay(_ monitors: [MonitorDescription], by inset: Int) -> [MonitorDescription] {
        guard monitors.count == 3, inset > 0 else { return monitors }
        let right = monitors[2]
        let portrait = right.heightPixels > right.widthPixels
        let width = portrait ? (right.widthPixels - inset) & ~1 : right.widthPixels
        let height = portrait ? right.heightPixels : (right.heightPixels - inset) & ~1
        guard Tunables.VirtualDisplay.pixelWidthRange.contains(width),
            Tunables.VirtualDisplay.pixelHeightRange.contains(height)
        else { return monitors }
        let shortened = MonitorDescription(
            id: right.id, widthPixels: width, heightPixels: height, refreshMillihertz: right.refreshMillihertz,
            physicalWidthMillimeters: Self.physicalLength(right.physicalWidthMillimeters, visible: width,
                                                          full: right.widthPixels),
            physicalHeightMillimeters: Self.physicalLength(right.physicalHeightMillimeters, visible: height,
                                                           full: right.heightPixels),
            scalePercent: right.scalePercent, name: right.name)
        return [monitors[0], monitors[1], shortened]
    }

    private static func physicalLength(_ millimeters: Int, visible: Int, full: Int) -> Int {
        millimeters == 0 ? 0 : max(1, (millimeters * visible + full / 2) / full)
    }

    /// Fit the offered monitor's full size into the chosen stream preset and the viewer's decoder
    /// limits (a TV decoder may stop at 4K30). Bitrate follows the encoded pixels and frame rate.
    static func streamConfiguration(
        id: UInt8, for monitor: MonitorDescription, quality: QualityPreset, streamSize: StreamSizePreset,
        viewer: SessionCapabilities = .unlimited
    )
        -> StreamConfiguration
    {
        let setting = streamSize.streamSize(width: monitor.widthPixels, height: monitor.heightPixels)
        let size = StreamSizing.fit(width: setting.width, height: setting.height, inside: viewer.decodingBox)
        let refresh = min(monitor.refreshMillihertz, viewer.maximumRefreshMillihertz ?? .max)
        return StreamConfiguration(
            streamID: id, monitorID: monitor.id, width: size.width, height: size.height,
            refreshMillihertz: refresh, profile: Tunables.Encoding.profile, cursorMode: .inVideo,
            bitrateKbps: quality.bitrateKbps(
                width: size.width, height: size.height, frameRate: Double(refresh) / 1000))
    }

    private func log(_ level: SessionLogLevel, _ message: String) {
        switch level {
        case .debug: Log.host.debug("core: \(message, privacy: .public)")
        case .info: Log.host.info("core: \(message, privacy: .public)")
        case .warning: Log.host.warning("core: \(message, privacy: .public)")
        case .error: Log.host.error("core: \(message, privacy: .public)")
        }
    }
}
