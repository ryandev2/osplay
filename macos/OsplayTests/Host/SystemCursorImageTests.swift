import AppKit
import CoreGraphics
import Foundation
import Testing

@testable import Osplay

@MainActor
@Suite("System cursor images")
struct SystemCursorImageTests {
    @Test("The arrow, link hand and text cursor keep their distinct image and hotspot")
    func preservesMacCursorShapes() throws {
        let images = try [NSCursor.arrow, .pointingHand, .iBeam].map { cursor in
            let bitmap = try #require(cursor.image.cgImage(forProposedRect: nil, context: nil, hints: nil))
            return try #require(SystemCursorImage(image: bitmap, hotspot: cursor.hotSpot))
        }
        #expect(images[0] != images[1])
        #expect(images[1] != images[2])
        for image in images {
            let shape = image.shape(streamID: 2, id: 4)
            #expect(shape.bgra.count == shape.width * shape.height * 4)
            #expect(shape.hotspotX >= 0 && shape.hotspotX < shape.width)
            #expect(shape.hotspotY >= 0 && shape.hotspotY < shape.height)
        }
    }

    @Test("Retina cursor images use the system cursor's logical dimensions")
    func usesLogicalCursorSize() throws {
        let color = try #require(CGColorSpace(name: CGColorSpace.sRGB))
        let context = try #require(
            CGContext(
                data: nil, width: 46, height: 44, bitsPerComponent: 8, bytesPerRow: 46 * 4, space: color,
                bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue))
        let image = try #require(context.makeImage())
        let cursor = try #require(
            SystemCursorImage(
                image: image, hotspot: CGPoint(x: 4, y: 7), logicalSize: CGSize(width: 23, height: 22)))
        #expect(cursor.width == 23 && cursor.height == 22)
        #expect(cursor.hotspotX == 4 && cursor.hotspotY == 7)
        #expect(cursor.bgra.count == 23 * 22 * 4)
    }

    @Test("Cursor pixels have top rows first and use premultiplied BGRA")
    func preservesPixelOrderAndAlpha() throws {
        let rgba = Data([255, 0, 0, 128, 0, 0, 255, 255])
        let source = try #require(CGDataProvider(data: rgba as CFData))
        let color = try #require(CGColorSpace(name: CGColorSpace.sRGB))
        let image = try #require(
            CGImage(
                width: 1, height: 2, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: 4, space: color,
                bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue),
                provider: source, decode: nil, shouldInterpolate: false, intent: .defaultIntent))
        let cursor = try #require(SystemCursorImage(image: image, hotspot: CGPoint(x: 0, y: 1)))
        #expect(cursor.bgra == Data([0, 0, 128, 128, 255, 0, 0, 255]))
        #expect(cursor.hotspotY == 1)
    }
}
