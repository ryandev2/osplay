import CoreGraphics
import Testing

@testable import Osplay

@Suite("Three-screen cursor routing")
struct ThreeScreenCursorRouterTests {
    private let mac = CGRect(x: 0, y: 0, width: 900, height: 600)
    private let left = CGRect(x: -1050, y: -640, width: 1000, height: 640)
    private let middle = CGRect(x: -50, y: -700, width: 1000, height: 700)
    private let right = CGRect(x: 950, y: -640, width: 1000, height: 640)

    @Test("The outside displays drop to the corresponding part of the Mac")
    func outsideDisplaysDropToMac() throws {
        let layout = try #require(ThreeScreenCursorLayout(mac: mac, windows: [right, left, middle]))
        let down = CGVector(dx: 0, dy: 3)
        #expect(
            layout.destination(from: CGPoint(x: -550, y: -4), at: CGPoint(x: -550, y: -1), movement: down)
                == CGPoint(x: 150, y: 3))
        #expect(
            layout.destination(from: CGPoint(x: 1450, y: -4), at: CGPoint(x: 1450, y: -1), movement: down)
                == CGPoint(x: 750, y: 3))
    }

    @Test("The shortened right display still crosses from its visible bottom edge")
    func shortenedRightDisplay() throws {
        let shortened = CGRect(x: 950, y: -700, width: 1000, height: 510)
        let layout = try #require(ThreeScreenCursorLayout(mac: mac, windows: [left, middle, shortened]))
        let current = CGPoint(x: 1450, y: -191)
        let down = CGVector(dx: 0, dy: 3)
        #expect(
            layout.destination(from: CGPoint(x: 1450, y: -194), at: current, movement: down) == CGPoint(x: 750, y: 3))
        #expect(layout.pointPastEdge(at: current, movement: down) == CGPoint(x: 1450, y: -189))
    }

    @Test("The Mac's sides cross to the corresponding monitor at the same relative height")
    func macSidesGoToOuterMonitors() throws {
        let shortened = CGRect(x: 950, y: -700, width: 1000, height: 510)
        let layout = try #require(ThreeScreenCursorLayout(mac: mac, windows: [left, middle, shortened]))
        let leftEdge = CGPoint(x: 0, y: 300)
        let rightEdge = CGPoint(x: 899, y: 300)
        let goLeft = CGVector(dx: -3, dy: 1)
        let goRight = CGVector(dx: 3, dy: 1)
        #expect(
            layout.destination(from: CGPoint(x: 3, y: 299), at: leftEdge, movement: goLeft) == CGPoint(x: -53, y: -320))
        #expect(
            layout.destination(from: CGPoint(x: 896, y: 299), at: rightEdge, movement: goRight)
                == CGPoint(x: 953, y: -445))
        #expect(layout.pointPastEdge(at: leftEdge, movement: goLeft) == CGPoint(x: -1, y: 300))
        #expect(layout.pointPastEdge(at: rightEdge, movement: goRight) == CGPoint(x: 901, y: 300))
        #expect(layout.destination(from: nil, at: CGPoint(x: 4, y: 300), movement: goLeft) == nil)
        #expect(layout.destination(from: nil, at: leftEdge, movement: goRight) == nil)
    }

    @Test("Native crossings and sideways movement stay with Quartz")
    func preservesNativeCrossings() throws {
        let layout = try #require(ThreeScreenCursorLayout(mac: mac, windows: [left, middle, right]))
        #expect(
            layout.destination(
                from: CGPoint(x: 450, y: -4), at: CGPoint(x: 450, y: -1),
                movement: CGVector(dx: 0, dy: 3)) == nil)
        #expect(
            layout.destination(
                from: CGPoint(x: 450, y: 4), at: CGPoint(x: 450, y: 0),
                movement: CGVector(dx: 0, dy: -4)) == nil)
        #expect(
            layout.destination(
                from: CGPoint(x: 940, y: -3), at: CGPoint(x: 955, y: -1),
                movement: CGVector(dx: 15, dy: 2)) == nil)
        #expect(
            layout.destination(
                from: CGPoint(x: 949, y: -4), at: CGPoint(x: 950, y: -1),
                movement: CGVector(dx: 1, dy: 3)) == nil)
    }

    @Test("The Mac top goes to the center even when a side screen overlaps horizontally")
    func macTopGoesToCenter() throws {
        let left = CGRect(x: -730, y: -640, width: 1000, height: 640)
        let middle = CGRect(x: 270, y: -400, width: 360, height: 400)
        let right = CGRect(x: 630, y: -640, width: 1000, height: 640)
        let layout = try #require(ThreeScreenCursorLayout(mac: mac, windows: [left, middle, right]))
        let up = CGVector(dx: 0, dy: -3)
        #expect(
            layout.destination(from: CGPoint(x: 120, y: 2), at: CGPoint(x: 120, y: -1), movement: up)
                == CGPoint(x: 273, y: -3))
        #expect(
            layout.destination(from: CGPoint(x: 800, y: 3), at: CGPoint(x: 800, y: 0), movement: up)
                == CGPoint(x: 627, y: -3))
    }

    @Test("Other arrangements and approaches short of an edge are not routed")
    func otherGeometry() throws {
        #expect(ThreeScreenCursorLayout(mac: mac, windows: [left, middle]) == nil)
        #expect(ThreeScreenCursorLayout(mac: mac, windows: [left, middle, right.offsetBy(dx: 30, dy: 0)]) == nil)
        #expect(ThreeScreenCursorLayout(mac: mac, windows: [left, middle, right.offsetBy(dx: 0, dy: 30)]) == nil)
        let layout = try #require(ThreeScreenCursorLayout(mac: mac, windows: [left, middle, right]))
        #expect(
            layout.destination(
                from: CGPoint(x: -550, y: -30), at: CGPoint(x: -550, y: -8),
                movement: CGVector(dx: 0, dy: 22)) == nil)
    }
}
