import AppKit
import CoreBridge
import CoreGraphics

struct NativeCursorLocation: Sendable {
    let point: CGPoint
    let time: UInt64
}

/// Adds cursor crossings between the Mac and the monitor row where Quartz has no shared edge.
@MainActor
final class ThreeScreenCursorRouter {
    private var displayIDs: [CGDirectDisplayID] = []
    private var localMonitor: Any?
    private var globalMonitor: Any?
    private var previousLocation: CGPoint?
    private var ignoreEventsThrough: CGEventTimestamp = 0
    private var latestNativeLocation: NativeCursorLocation?
    private var hardwareMotionCounts: [UInt32] = []
    private static let hardwareMotion: [CGEventType] = [
        .mouseMoved, .leftMouseDragged, .rightMouseDragged, .otherMouseDragged,
    ]
    private static let motion: NSEvent.EventTypeMask = [
        .mouseMoved, .leftMouseDragged, .rightMouseDragged, .otherMouseDragged,
        .leftMouseDown, .rightMouseDown, .otherMouseDown, .scrollWheel,
    ]

    func update(displays: [CGDirectDisplayID]) {
        guard !displays.isEmpty, Set(displays).count == displays.count else {
            stop()
            return
        }
        if displays != displayIDs {
            displayIDs = displays
            previousLocation = CGEvent(source: nil)?.location
            ignoreEventsThrough = 0
            hardwareMotionCounts = Self.hardwareMotion.map { Self.hardwareCount($0) }
        }
        // The global monitor does not receive events delivered to Osplay's own windows.
        if globalMonitor == nil {
            globalMonitor = NSEvent.addGlobalMonitorForEvents(matching: Self.motion) { [weak self] event in
                MainActor.assumeIsolated { self?.route(event) }
            }
        }
        if localMonitor == nil {
            localMonitor = NSEvent.addLocalMonitorForEvents(matching: Self.motion) { [weak self] event in
                MainActor.assumeIsolated { self?.route(event) }
                return event
            }
        }
    }

    func stop() {
        if let localMonitor { NSEvent.removeMonitor(localMonitor) }
        if let globalMonitor { NSEvent.removeMonitor(globalMonitor) }
        localMonitor = nil
        globalMonitor = nil
        displayIDs = []
        previousLocation = nil
        latestNativeLocation = nil
        hardwareMotionCounts = []
        ignoreEventsThrough = 0
    }

    /// System overlays can receive hardware motion without delivering it to the AppKit monitors.
    func nativeLocation() -> NativeCursorLocation? {
        guard !displayIDs.isEmpty else { return nil }
        let current = Self.hardwareMotion.map { Self.hardwareCount($0) }
        let changed = Self.hardwareMotion.indices.filter { hardwareMotionCounts[$0] != current[$0] }
        hardwareMotionCounts = current
        let age = changed.map {
            CGEventSource.secondsSinceLastEventType(.hidSystemState, eventType: Self.hardwareMotion[$0])
        }.min()
        if let age, age >= 0, age < 1, let point = CGEvent(source: nil)?.location {
            let now = CoreClock.microseconds
            let time = now - min(now, UInt64(age * 1_000_000))
            if latestNativeLocation.map({ $0.time < time }) ?? true {
                latestNativeLocation = NativeCursorLocation(point: point, time: time)
            }
        }
        return latestNativeLocation
    }

    private static func hardwareCount(_ type: CGEventType) -> UInt32 {
        CGEventSource.counterForEventType(.hidSystemState, eventType: type)
    }

    private func route(_ event: NSEvent) {
        guard let mouse = event.cgEvent, mouse.timestamp > ignoreEventsThrough,
            mouse.getIntegerValueField(.eventSourceUserData) != RemoteMouseInput.eventTag
        else { return }
        let current = mouse.location
        let previous = previousLocation
        previousLocation = current
        defer {
            latestNativeLocation = NativeCursorLocation(
                point: previousLocation ?? current, time: CoreClock.microseconds)
        }
        let movement = CGVector(
            dx: CGFloat(mouse.getIntegerValueField(.mouseEventDeltaX)),
            dy: CGFloat(mouse.getIntegerValueField(.mouseEventDeltaY)))
        guard movement.dx != 0 || movement.dy != 0 else { return }

        let mac = CGMainDisplayID()
        guard CGDisplayIsBuiltin(mac) != 0, displayIDs.allSatisfy({ CGDisplayIsActive($0) != 0 }),
            let layout = ThreeScreenCursorLayout(mac: CGDisplayBounds(mac), windows: displayIDs.map(CGDisplayBounds)),
            let destination = layout.destination(from: previous, at: current, movement: movement)
        else { return }

        // Give any other physical display attached along this edge its native transition.
        let justPastEdge = layout.pointPastEdge(at: current, movement: movement)
        var adjacent: CGDirectDisplayID = 0
        var count: UInt32 = 0
        if CGGetDisplaysWithPoint(justPastEdge, 1, &adjacent, &count) == .success, count > 0,
            adjacent != mac, !displayIDs.contains(adjacent)
        {
            return
        }

        guard CGWarpMouseCursorPosition(destination) == .success else { return }
        previousLocation = destination
        // Mouse events already queued before the warp can still refer to the old screen.
        ignoreEventsThrough = DispatchTime.now().uptimeNanoseconds
    }
}

/// All coordinates are Quartz display points (top left origin, y increases downwards).
struct ThreeScreenCursorLayout {
    private static let edgeTolerance: CGFloat = 1
    private static let landingInset: CGFloat = 3

    private let mac: CGRect
    private let windows: [CGRect]

    init?(mac: CGRect, windows: [CGRect]) {
        let row = windows.sorted { $0.minX < $1.minX }
        guard row.count == 3, !mac.isEmpty, !mac.isInfinite,
            row.allSatisfy({ !$0.isEmpty && !$0.isInfinite }),
            abs(row[1].maxY - mac.minY) <= Self.edgeTolerance,
            [row[0], row[2]].allSatisfy({ side in
                abs(side.minY - row[1].minY) <= Self.edgeTolerance
                    || abs(side.maxY - mac.minY) <= Self.edgeTolerance
            }),
            abs(row[0].maxX - row[1].minX) <= Self.edgeTolerance,
            abs(row[1].maxX - row[2].minX) <= Self.edgeTolerance,
            abs(row[1].midX - mac.midX) <= DisplayLayout.alignmentSnap
        else { return nil }
        self.mac = mac
        self.windows = row
    }

    static func isVertical(_ movement: CGVector) -> Bool {
        movement.dy != 0 && abs(movement.dy) >= abs(movement.dx)
    }

    func destination(from previous: CGPoint?, at current: CGPoint, movement: CGVector) -> CGPoint? {
        guard Self.isVertical(movement) else {
            return sideDestination(from: previous, at: current, deltaX: movement.dx)
        }
        let middle = windows[1]
        if movement.dy < 0 {
            if mac.contains(current), current.y - mac.minY <= Self.edgeTolerance,
                !Self.spans(middle, x: current.x)
            {
                return Self.landing(at: current.x, inside: middle, fromTop: false)
            }
            // If the Mac is wider than the middle display, Quartz can cross into a side display.
            if let previous, mac.contains(previous), windows.contains(where: { $0.contains(current) }),
                !middle.contains(current)
            {
                return Self.landing(at: current.x, inside: middle, fromTop: false)
            }
        } else if let index = windows.firstIndex(where: { $0.contains(current) }) {
            let source = windows[index]
            let sharesMacEdge = abs(source.maxY - mac.minY) <= Self.edgeTolerance && Self.spans(mac, x: current.x)
            guard source.maxY - current.y <= Self.edgeTolerance, !sharesMacEdge,
                previous.map(source.contains) ?? true
            else { return nil }

            let fraction = (current.x - source.minX) / source.width
            let macSectionWidth = mac.width / 3
            let x = mac.minX + (CGFloat(index) + fraction) * macSectionWidth
            return Self.landing(at: x, inside: mac, fromTop: true)
        }
        return nil
    }

    /// Checks for other displays immediately beyond the particular edge where the cursor leaves.
    func pointPastEdge(at current: CGPoint, movement: CGVector) -> CGPoint {
        if !Self.isVertical(movement) {
            return CGPoint(x: movement.dx < 0 ? mac.minX - 1 : mac.maxX + 1, y: current.y)
        }
        if movement.dy > 0, let source = windows.first(where: { $0.contains(current) }) {
            return CGPoint(x: current.x, y: source.maxY + 1)
        }
        return CGPoint(x: current.x, y: mac.minY - 1)
    }

    private func sideDestination(from previous: CGPoint?, at current: CGPoint, deltaX: CGFloat) -> CGPoint? {
        guard deltaX != 0, mac.contains(current), previous.map(mac.contains) ?? true else { return nil }
        let goesLeft = deltaX < 0
        let distanceToEdge = goesLeft ? current.x - mac.minX : mac.maxX - current.x
        guard distanceToEdge <= Self.edgeTolerance else { return nil }

        let target = goesLeft ? windows[0] : windows[2]
        let fractionFromTop = (current.y - mac.minY) / mac.height
        let inset = min(Self.landingInset, target.width / 2, target.height / 2)
        let y = min(max(target.minY + fractionFromTop * target.height, target.minY + inset), target.maxY - inset)
        return CGPoint(x: goesLeft ? target.maxX - inset : target.minX + inset, y: y)
    }

    private static func spans(_ display: CGRect, x: CGFloat) -> Bool {
        x >= display.minX && x < display.maxX
    }

    private static func landing(at x: CGFloat, inside display: CGRect, fromTop: Bool) -> CGPoint {
        let inset = min(landingInset, display.width / 2, display.height / 2)
        return CGPoint(
            x: min(max(x, display.minX + inset), display.maxX - inset),
            y: fromTop ? display.minY + inset : display.maxY - inset)
    }
}
