import CoreGraphics
import Testing

@testable import Osplay

struct WindowPlacementTests {
    @Test
    func restoresRelativeToTheSameMonitorAtANewOriginAndScale() {
        let oldArea = CGRect(x: -1600, y: -900, width: 1600, height: 900)
        let oldWindow = CGRect(x: -1500, y: -800, width: 800, height: 450)
        let placement = WindowPlacement(
            windowKey: nil, monitorID: 0, frame: WindowPlacement.relativeFrame(oldWindow, in: oldArea))
        let newArea = CGRect(x: 0, y: -1800, width: 3200, height: 1800)
        #expect(placement.restoredFrame(in: newArea) == CGRect(x: 200, y: -1600, width: 1600, height: 900))
    }

    @Test
    func clampsOffscreenGeometryAndSkipsAmbiguousWindows() {
        let placement = WindowPlacement(
            windowKey: "spotify", monitorID: 0, frame: CGRect(x: -0.5, y: 1, width: 1.5, height: 0.5))
        let area = CGRect(x: -1200, y: 20, width: 1200, height: 800)
        #expect(placement.restoredFrame(in: area) == CGRect(x: -1200, y: 420, width: 1200, height: 400))
        #expect(placement.matchingWindow(in: [nil, "spotify"]) == 1)
        #expect(placement.matchingWindow(in: ["spotify", "spotify"]) == nil)
        let single = WindowPlacement(windowKey: nil, monitorID: 0, frame: .zero)
        #expect(single.matchingWindow(in: ["title changed"]) == 0)
        #expect(single.matchingWindow(in: ["one", "two"]) == nil)
    }
}
