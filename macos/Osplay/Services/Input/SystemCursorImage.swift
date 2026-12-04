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
            displayBounds.contains(where: { $0.contains(point) })
        else { return nil }

        return render(NSCursor.currentSystem) ?? render(.arrow)
    }

    @MainActor
    private static func render(_ cursor: NSCursor?) -> SystemCursorImage? {
        guard let cursor, let image = cursor.image.cgImage(forProposedRect: nil, context: nil, hints: nil)
        else { return nil }
        let size = cursor.image.size
        guard size.width > 0, size.height > 0 else { return nil }
        return Self(image: image, hotspot: cursor.hotSpot, logicalSize: size)
    }

    init?(image: CGImage, hotspot: CGPoint, logicalSize: CGSize? = nil) {
        let size = logicalSize ?? CGSize(width: image.width, height: image.height)
        guard image.width > 0, image.height > 0, size.width > 0, size.height > 0,
            size.width.isFinite, size.height.isFinite, hotspot.x.isFinite, hotspot.y.isFinite
        else { return nil }
        // WindowServer can return a Retina bitmap for a cursor whose logical size is smaller.
        let scale = min(1, 256 / max(size.width, size.height))
        let width = max(1, Int((size.width * scale).rounded()))
        let height = max(1, Int((size.height * scale).rounded()))
        self.width = width
        self.height = height
        let scaledX = (hotspot.x * CGFloat(width) / size.width).rounded()
        let scaledY = (hotspot.y * CGFloat(height) / size.height).rounded()
        hotspotX = Int(min(CGFloat(width - 1), max(0, scaledX)))
        hotspotY = Int(min(CGFloat(height - 1), max(0, scaledY)))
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
            context.interpolationQuality = .high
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
