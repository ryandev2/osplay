import AppKit
import CoreBridge
import CoreGraphics

/// The WindowServer's current pointer, sampled separately from the captured desktop.
struct SystemCursorImage: Sendable, Equatable {
    let width: Int
    let height: Int
    let hotspotX: Int
    let hotspotY: Int
    let bgra: Data

    @MainActor
    static func sample(in displayBounds: [CGRect]) -> SystemCursorImage? {
        guard let point = CGEvent(source: nil)?.location,
            displayBounds.contains(where: { $0.contains(point) }),
            let cursor = NSCursor.currentSystem,
            let image = cursor.image.cgImage(forProposedRect: nil, context: nil, hints: nil)
        else { return nil }

        let size = cursor.image.size
        guard size.width > 0, size.height > 0 else { return nil }
        return Self(
            image: image,
            hotspot: CGPoint(
                x: cursor.hotSpot.x * CGFloat(image.width) / size.width,
                y: cursor.hotSpot.y * CGFloat(image.height) / size.height))
    }

    init?(image: CGImage, hotspot: CGPoint) {
        guard image.width > 0, image.height > 0, hotspot.x.isFinite, hotspot.y.isFinite else { return nil }
        let scale = min(1, 256 / CGFloat(max(image.width, image.height)))
        let width = max(1, Int((CGFloat(image.width) * scale).rounded()))
        let height = max(1, Int((CGFloat(image.height) * scale).rounded()))
        self.width = width
        self.height = height
        hotspotX = Int(min(CGFloat(width - 1), max(0, (hotspot.x * scale).rounded())))
        hotspotY = Int(min(CGFloat(height - 1), max(0, (hotspot.y * scale).rounded())))
        let bytesPerRow = width * 4
        let imageBounds = CGRect(x: 0, y: 0, width: width, height: height)
        var pixels = Data(count: bytesPerRow * height)
        let rendered = pixels.withUnsafeMutableBytes { output in
            guard let colorSpace = CGColorSpace(name: CGColorSpace.sRGB),
                let context = CGContext(
                    data: output.baseAddress, width: width, height: height, bitsPerComponent: 8,
                    bytesPerRow: bytesPerRow, space: colorSpace,
                    bitmapInfo: CGImageAlphaInfo.premultipliedFirst.rawValue
                        | CGBitmapInfo.byteOrder32Little.rawValue)
            else { return false }
            context.setBlendMode(.copy)
            context.draw(image, in: imageBounds)
            return true
        }
        guard rendered else { return nil }
        bgra = pixels
    }

    func shape(streamID: UInt8, id: UInt32) -> CursorShape {
        CursorShape(
            streamID: streamID, shapeID: id, width: width, height: height,
            hotspotX: hotspotX, hotspotY: hotspotY, bgra: bgra)
    }
}
