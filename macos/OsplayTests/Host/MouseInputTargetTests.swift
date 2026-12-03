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

    @Test("The whole panel maps inside a display without a reserved area")
    func includesLastPixel() {
        let target = MouseInputTarget(displayID: 1, visibleHeight: 1080, fullHeight: 1080)
        #expect(target.location(x: UInt16.max, y: UInt16.max, in: bounds) == CGPoint(x: 3779, y: -191))
    }
}
