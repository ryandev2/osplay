import CoreGraphics
import Testing

@testable import Osplay

@Suite("Window-relative remote mouse coordinates")
struct MouseInputTargetTests {
    private let bounds = CGRect(x: 1860, y: -1080, width: 1920, height: 890)

    @Test("Clicking the reserved strip stays outside the virtual desktop")
    func rejectsReservedPixels() {
        let target = MouseInputTarget(displayID: 1, visibleHeight: 890, fullHeight: 1080)
        #expect(target.location(x: 0, y: UInt16.max, in: bounds) == nil)
        #expect(target.location(x: 0, y: 0, in: bounds) == bounds.origin)
        #expect(target.location(x: UInt16.max, y: 54000, in: bounds)?.x == bounds.maxX - 1)
    }

    @Test("Trackpad coordinates land above the reserved strip in Windows")
    func mapsBackIntoTheFullViewerWindow() throws {
        let target = MouseInputTarget(displayID: 1, visibleHeight: 890, fullHeight: 1080)
        let point = CGPoint(x: bounds.minX + 500, y: bounds.maxY - 1)
        let position = try #require(target.viewerPosition(of: point, in: bounds))
        #expect(position.y < CGFloat(UInt16.max))
        let mapped = try #require(target.location(x: UInt16(position.x), y: UInt16(position.y), in: bounds))
        #expect(abs(mapped.x - point.x) < 1 && abs(mapped.y - point.y) < 1)
        #expect(target.viewerPosition(of: CGPoint(x: bounds.minX, y: bounds.maxY + 1), in: bounds) == nil)
    }

    @Test("The whole panel maps inside a display without a reserved area")
    func includesLastPixel() {
        let target = MouseInputTarget(displayID: 1, visibleHeight: 1080, fullHeight: 1080)
        #expect(target.location(x: UInt16.max, y: UInt16.max, in: bounds) == CGPoint(x: 3779, y: -191))
    }

    @Test("Portrait input skips the damaged right edge and keeps the full height")
    func mapsPortraitInput() throws {
        let bounds = CGRect(x: 1920, y: -1080, width: 890, height: 1920)
        let target = MouseInputTarget(displayID: 1, visibleHeight: 1920, fullHeight: 1920,
                                      visibleWidth: 890, fullWidth: 1080)
        #expect(target.location(x: UInt16.max, y: 0, in: bounds) == nil)
        #expect(target.location(x: 0, y: UInt16.max, in: bounds)?.y == bounds.maxY - 1)
        let point = CGPoint(x: bounds.maxX - 1, y: 0)
        let position = try #require(target.viewerPosition(of: point, in: bounds))
        #expect(position.x < CGFloat(UInt16.max))
        let mapped = try #require(target.location(x: UInt16(position.x), y: UInt16(position.y), in: bounds))
        #expect(abs(mapped.x - point.x) < 1 && abs(mapped.y - point.y) < 1)
    }
}

@MainActor
@Suite("Windows mouse events on macOS")
struct RemoteMouseEventTests {
    @Test("Middle button preserves its number on press and release")
    func preservesMiddleButton() throws {
        for down in [true, false] {
            let event = try #require(
                RemoteMouseInput.buttonEvent(source: nil, button: 2, down: down, at: .zero, count: 1))
            #expect(event.type == (down ? .otherMouseDown : .otherMouseUp))
            #expect(event.getIntegerValueField(.mouseEventButtonNumber) == Int64(CGMouseButton.center.rawValue))
        }
    }

    @Test("Held-wheel scrolling has a dead zone and a bounded speed in both axes")
    func boundsAutoscrollSpeed() {
        let anchor = CGPoint(x: 200, y: 200)
        #expect(RemoteMouseInput.autoscrollDelta(from: anchor, to: CGPoint(x: 205, y: 207)) == .zero)
        #expect(
            RemoteMouseInput.autoscrollDelta(from: anchor, to: CGPoint(x: 221, y: 179)) == CGPoint(x: 3, y: -3))
        #expect(
            RemoteMouseInput.autoscrollDelta(from: anchor, to: CGPoint(x: -1000, y: 1900)) == CGPoint(x: -50, y: 50))
    }

    @Test("Wheel notches become three lines at the remote pointer's exact location")
    func scrollsAtPointer() throws {
        let point = CGPoint(x: 1700, y: -240)
        let event = try #require(RemoteMouseInput.scrollEvent(source: nil, at: point, wheelX: 2, wheelY: -1))
        #expect(event.type == .scrollWheel)
        #expect(event.location == point)
        #expect(event.getIntegerValueField(.scrollWheelEventDeltaAxis1) == -3)
        #expect(event.getIntegerValueField(.scrollWheelEventDeltaAxis2) == -6)
    }
}
