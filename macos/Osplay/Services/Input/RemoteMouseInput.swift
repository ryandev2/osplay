import AppKit
import CoreBridge
import CoreGraphics

struct MouseInputTarget: Sendable {
    let displayID: CGDirectDisplayID
    let visibleHeight: Int
    let fullHeight: Int
    var visibleWidth: Int? = nil
    var fullWidth: Int? = nil
    var builtInLocation: CGPoint? = nil

    static func builtInDisplay() -> Self? {
        var count: UInt32 = 0
        guard CGGetActiveDisplayList(0, nil, &count) == .success, count > 0 else { return nil }
        var active = [CGDirectDisplayID](repeating: 0, count: Int(count))
        guard CGGetActiveDisplayList(count, &active, &count) == .success,
            let id = active.prefix(Int(count)).first(where: { CGDisplayIsBuiltin($0) != 0 }),
            CGDisplayIsInMirrorSet(id) == 0
        else { return nil }
        let height = Int(CGDisplayBounds(id).height)
        guard height > 0 else { return nil }
        return Self(displayID: id, visibleHeight: height, fullHeight: height)
    }

    func viewerPosition(of point: CGPoint, in bounds: CGRect) -> CGPoint? {
        guard bounds.contains(point), visibleHeight > 0, fullHeight >= visibleHeight else { return nil }
        let x: CGFloat
        if let visibleWidth, let fullWidth {
            let frameX = min(CGFloat(visibleWidth - 1), (point.x - bounds.minX) * CGFloat(visibleWidth) / bounds.width)
            x = frameX / CGFloat(max(1, fullWidth - 1))
        } else {
            x = (point.x - bounds.minX) / max(1, bounds.width - 1)
        }
        let frameY = min(CGFloat(visibleHeight - 1), (point.y - bounds.minY) * CGFloat(visibleHeight) / bounds.height)
        let y = frameY / CGFloat(max(1, fullHeight - 1))
        let maximum = CGFloat(UInt16.max)
        return CGPoint(x: (min(x, 1) * maximum).rounded(), y: (y * maximum).rounded())
    }

    func location(x: UInt16, y: UInt16, in bounds: CGRect) -> CGPoint? {
        guard !bounds.isEmpty, visibleHeight > 0, fullHeight >= visibleHeight else { return nil }
        if let position = builtInLocation {
            // The panel may have been resized or rearranged between receiving and applying the event.
            return bounds.contains(position) ? position : nil
        }
        let range = CGFloat(UInt16.max)
        let frameY = CGFloat(y) / range * CGFloat(fullHeight - 1)
        guard frameY < CGFloat(visibleHeight) else { return nil }
        let offsetX: CGFloat
        if let visibleWidth, let fullWidth {
            let frameX = CGFloat(x) / range * CGFloat(fullWidth - 1)
            guard frameX < CGFloat(visibleWidth) else { return nil }
            offsetX = min(bounds.width - 1, frameX / CGFloat(visibleWidth) * bounds.width)
        } else {
            offsetX = CGFloat(x) / range * (bounds.width - 1)
        }
        return CGPoint(
            x: bounds.minX + offsetX,
            y: bounds.minY + min(bounds.height - 1, frameY / CGFloat(visibleHeight) * bounds.height))
    }
}

/// Pointer-event construction adapted from Akinalp Fidan's Osdrop (MIT), v0.2.0,
/// `macos/Osdrop/Services/Input/EventFactory.swift`. See docs/THIRD_PARTY.md.
@MainActor
final class RemoteMouseInput {
    static let eventTag: Int64 = 0x4F53_504D
    private static let middleButton = UInt8(CGMouseButton.center.rawValue)
    private let source: CGEventSource? = {
        let source = CGEventSource(stateID: .privateState)
        // A forwarded Windows event must not suppress the Mac's physical trackpad.
        source?.localEventsSuppressionInterval = 0
        return source
    }()
    private var held: [UInt8: Int64] = [:]
    private var clicks: (button: UInt8, point: CGPoint, time: TimeInterval, count: Int64)?
    private var lastPoint: CGPoint?
    private var middlePress: (anchor: CGPoint, displayID: CGDirectDisplayID)?
    private var middleScrollStarted = false
    private var middleScrollTask: Task<Void, Never>?

    var hasPermission: Bool { AXIsProcessTrusted() }

    func apply(_ input: ViewerMouseEvent, target: MouseInputTarget) {
        guard hasPermission else { return }
        let point =
            CGDisplayIsActive(target.displayID) != 0
                && (target.builtInLocation == nil || CGDisplayIsBuiltin(target.displayID) != 0)
            ? target.location(x: input.x, y: input.y, in: CGDisplayBounds(target.displayID)) : nil
        if input.kind == .buttonUp {
            if input.button == Self.middleButton, let middlePress {
                let click = !middleScrollStarted && point != nil && target.displayID == middlePress.displayID
                stopMiddlePress()
                if click {
                    press(input.button, at: middlePress.anchor)
                    release(input.button, at: middlePress.anchor)
                }
            } else {
                release(input.button, at: point ?? lastPoint)
            }
            if let point { lastPoint = point }
            return
        }
        guard let point else { return }
        switch input.kind {
        case .move, .enterBuiltIn:
            if let middlePress, target.displayID != middlePress.displayID { stopMiddlePress() }
            move(to: point)
        case .buttonDown:
            if input.button == Self.middleButton, held.isEmpty {
                startMiddlePress(at: point, on: target.displayID)
            } else {
                // A chord uses the real buttons, including a pending middle press.
                if let middlePress {
                    if !middleScrollStarted { press(Self.middleButton, at: middlePress.anchor) }
                    stopMiddlePress()
                }
                press(input.button, at: point)
            }
        case .scroll:
            if lastPoint != point { move(to: point) }
            post(Self.scrollEvent(source: source, at: point, wheelX: input.wheelX, wheelY: input.wheelY))
        case .buttonUp:
            break
        }
        lastPoint = point
    }

    private func startMiddlePress(at point: CGPoint, on displayID: CGDirectDisplayID) {
        guard middlePress == nil else { return }
        // A short release sends a regular middle click. A held press can start scrolling before
        // either button event is posted, so a link under the anchor never opens by accident.
        middlePress = (point, displayID)
        middleScrollTask = Task { [weak self] in
            do {
                try await Task.sleep(for: .milliseconds(260))
                while !Task.isCancelled {
                    guard self?.scrollFromMiddlePress() == true else { return }
                    try await Task.sleep(for: .milliseconds(32))
                }
            } catch {
                // Release and session shutdown cancel the gesture.
            }
        }
    }

    private func scrollFromMiddlePress() -> Bool {
        guard let middlePress, let lastPoint, hasPermission else { return false }
        let delta = Self.autoscrollDelta(from: middlePress.anchor, to: lastPoint)
        guard delta != .zero else { return true }
        middleScrollStarted = true
        let event = CGEvent(
            scrollWheelEvent2Source: source, units: .pixel, wheelCount: 2,
            wheel1: -Int32(delta.y), wheel2: -Int32(delta.x), wheel3: 0)
        event?.location = middlePress.anchor
        event?.setIntegerValueField(.scrollWheelEventIsContinuous, value: 1)
        post(event)
        return true
    }

    private func stopMiddlePress() {
        middleScrollTask?.cancel()
        middleScrollTask = nil
        middlePress = nil
        middleScrollStarted = false
    }

    static func autoscrollDelta(from anchor: CGPoint, to pointer: CGPoint) -> CGPoint {
        func pixels(_ offset: CGFloat) -> CGFloat {
            let distance = abs(offset) - 9
            guard distance > 0 else { return 0 }
            let speed = min(50, max(1, (distance / 4).rounded()))
            return offset < 0 ? -speed : speed
        }
        return CGPoint(x: pixels(pointer.x - anchor.x), y: pixels(pointer.y - anchor.y))
    }

    static func scrollEvent(source: CGEventSource?, at point: CGPoint, wheelX: Int16, wheelY: Int16) -> CGEvent? {
        // A wheel notch normally covers three lines. The protocol carries notches, so apply this
        // here and keep events from older viewers compatible.
        let linesPerNotch: Int32 = 3
        let event = CGEvent(
            scrollWheelEvent2Source: source, units: .line, wheelCount: 2,
            wheel1: Int32(wheelY) * linesPerNotch, wheel2: -Int32(wheelX) * linesPerNotch, wheel3: 0)
        event?.location = point
        return event
    }

    func releaseAll() {
        stopMiddlePress()
        for button in held.keys.sorted() { release(button, at: lastPoint) }
        held.removeAll()
        clicks = nil
        lastPoint = nil
    }

    private func move(to point: CGPoint) {
        let button = held.keys.min()
        let type: CGEventType
        switch button {
        case nil: type = .mouseMoved
        case 0: type = .leftMouseDragged
        case 1: type = .rightMouseDragged
        default: type = .otherMouseDragged
        }
        let cgButton = CGMouseButton(rawValue: UInt32(button ?? 0)) ?? .left
        let event = CGEvent(
            mouseEventSource: source, mouseType: type, mouseCursorPosition: point, mouseButton: cgButton)
        if let lastPoint {
            event?.setDoubleValueField(.mouseEventDeltaX, value: point.x - lastPoint.x)
            event?.setDoubleValueField(.mouseEventDeltaY, value: point.y - lastPoint.y)
        }
        post(event)
    }

    private func press(_ button: UInt8, at point: CGPoint) {
        guard button <= 4, held[button] == nil else { return }
        let now = ProcessInfo.processInfo.systemUptime
        let isContinuation =
            clicks.map {
                $0.button == button && now - $0.time <= NSEvent.doubleClickInterval
                    && abs($0.point.x - point.x) <= 4 && abs($0.point.y - point.y) <= 4
            } ?? false
        let count = isContinuation ? min((clicks?.count ?? 0) + 1, 3) : 1
        clicks = (button, point, now, count)
        held[button] = count
        post(Self.buttonEvent(source: source, button: button, down: true, at: point, count: count))
    }

    private func release(_ button: UInt8, at point: CGPoint?) {
        guard let count = held.removeValue(forKey: button), let point else { return }
        post(Self.buttonEvent(source: source, button: button, down: false, at: point, count: count))
    }

    static func buttonEvent(
        source: CGEventSource?, button: UInt8, down: Bool, at point: CGPoint, count: Int64
    )
        -> CGEvent?
    {
        guard button <= 4, let cgButton = CGMouseButton(rawValue: UInt32(button)) else { return nil }
        let type: CGEventType
        switch button {
        case 0: type = down ? .leftMouseDown : .leftMouseUp
        case 1: type = down ? .rightMouseDown : .rightMouseUp
        default: type = down ? .otherMouseDown : .otherMouseUp
        }
        let event = CGEvent(
            mouseEventSource: source, mouseType: type, mouseCursorPosition: point, mouseButton: cgButton)
        event?.setIntegerValueField(.mouseEventButtonNumber, value: Int64(button))
        event?.setIntegerValueField(.mouseEventClickState, value: count)
        return event
    }

    private func post(_ event: CGEvent?) {
        event?.flags = CGEventSource.flagsState(.combinedSessionState)
        event?.setIntegerValueField(.eventSourceUserData, value: Self.eventTag)
        event?.post(tap: .cghidEventTap)
    }
}
