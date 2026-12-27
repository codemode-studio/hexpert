import CoreGraphics
import Foundation
import ImageIO

@MainActor package final class PointerContact {
    private let drag: (CGPoint) throws -> Void
    private var lift: (() -> Void)?

    package init(drag: @escaping (CGPoint) throws -> Void, lift: @escaping () -> Void) {
        self.drag = drag
        self.lift = lift
    }

    func move(to point: CGPoint) throws {
        guard lift != nil else { throw CancellationError() }
        try drag(point)
    }

    func release() {
        let finish = lift
        lift = nil
        finish?()
    }
}

struct WindowGesture {
    static let maxWaypoints = 128

    let start: CGPoint
    let via: [CGPoint]
    let end: CGPoint
    let durationMs: Int?
    let steps: Int
    let button: String
    let modifiers: [String]

    var bounds: CGRect {
        via.reduce(CGRect(origin: start, size: .zero).union(CGRect(origin: end, size: .zero))) {
            $0.union(CGRect(origin: $1, size: .zero))
        }
    }

    func samples(in size: CGSize) throws -> [CGPoint] {
        let points = [start] + via + [end]
        guard points.allSatisfy({ CGRect(origin: .zero, size: size).contains($0) }) else {
            throw ToolError("The path leaves the captured window. Check the screenshot coordinates.")
        }
        let distances = zip(points, points.dropFirst()).map { hypot($0.x - $1.x, $0.y - $1.y) }
        let length = distances.reduce(0, +)
        guard length > 0 else { throw ToolError("Use a path with at least two different points.") }
        let count = max(steps, min(200, Int(ceil(length / 6))))
        let closed = start == end
        var samples: [CGPoint] = []
        for (index, distance) in distances.enumerated() where distance > 0 {
            let p0 = index == 0 ? (closed ? points[points.count - 2] : start) : points[index - 1]
            let p1 = points[index]
            let p2 = points[index + 1]
            let p3 = index + 2 < points.count ? points[index + 2] : (closed ? points[1] : end)
            let segments = max(1, Int((Double(count) * distance / length).rounded()))
            for step in 1...segments {
                let t = Double(step) / Double(segments)
                func coordinate(_ a: CGFloat, _ b: CGFloat, _ c: CGFloat, _ d: CGFloat) -> CGFloat {
                    let tangent1 = (c - a) * 0.5
                    let tangent2 = (d - b) * 0.5
                    let position = b + (c - b) * t * t * (3 - 2 * t)
                        + t * (1 - t) * ((1 - t) * tangent1 - t * tangent2)
                    return min(max(b, c), max(min(b, c), position))
                }
                samples.append(CGPoint(x: coordinate(p0.x, p1.x, p2.x, p3.x), y: coordinate(p0.y, p1.y, p2.y, p3.y)))
            }
        }
        return samples
    }
}

enum WindowPixels {
    static func dimensions(of data: Data) -> String? {
        guard let size = size(of: data) else { return nil }
        return "\(Int(size.width)) × \(Int(size.height)) pixels"
    }

    /// The same picture at another size, or nil when its shape differs, so it can't be the same view of the window.
    static func resized(_ data: Data, to size: CGSize) -> Data? {
        guard let source = CGImageSourceCreateWithData(data as CFData, nil), let image = CGImageSourceCreateImageAtIndex(source, 0, nil),
            size.width >= 1, size.height >= 1,
            abs(size.width / size.height * CGFloat(image.height) / CGFloat(image.width) - 1) < 0.02,
            let context = CGContext(
                data: nil, width: Int(size.width), height: Int(size.height), bitsPerComponent: 8, bytesPerRow: 0,
                space: CGColorSpaceCreateDeviceRGB(), bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue)
        else { return nil }
        context.interpolationQuality = .high
        context.draw(image, in: CGRect(origin: .zero, size: size))
        return context.makeImage().flatMap(jpeg)
    }

    /// The part of a picture inside `region`, which is measured in a view of the same window that is `size` large.
    static func cropped(_ data: Data, to region: CGRect, in size: CGSize) -> Data? {
        let visible = region.intersection(CGRect(origin: .zero, size: size))
        guard !visible.isEmpty, let source = CGImageSourceCreateWithData(data as CFData, nil),
            let image = CGImageSourceCreateImageAtIndex(source, 0, nil)
        else { return nil }
        let scale = CGAffineTransform(scaleX: CGFloat(image.width) / size.width, y: CGFloat(image.height) / size.height)
        return image.cropping(to: visible.applying(scale).integral).flatMap(jpeg)
    }

    private static func jpeg(_ image: CGImage) -> Data? {
        let output = NSMutableData()
        guard let destination = CGImageDestinationCreateWithData(output, "public.jpeg" as CFString, 1, nil) else { return nil }
        CGImageDestinationAddImage(destination, image, [kCGImageDestinationLossyCompressionQuality: 0.8] as CFDictionary)
        return CGImageDestinationFinalize(destination) ? output as Data : nil
    }

    static func size(of data: Data) -> CGSize? {
        guard let source = CGImageSourceCreateWithData(data as CFData, nil),
            let properties = CGImageSourceCopyPropertiesAtIndex(source, 0, nil) as? [CFString: Any],
            let width = properties[kCGImagePropertyPixelWidth] as? Int,
            let height = properties[kCGImagePropertyPixelHeight] as? Int, width > 0, height > 0
        else { return nil }
        return CGSize(width: width, height: height)
    }

    @concurrent static func changed(from before: Data, to after: Data, for gesture: WindowGesture, size: CGSize) async -> Bool {
        guard before != after, size.width > 0, size.height > 0 else { return false }
        let bounds = gesture.bounds
        let region = bounds.insetBy(dx: -6, dy: -6).intersection(CGRect(origin: .zero, size: size))
        guard !region.isEmpty else { return false }
        let scale = min(1, 480 / max(region.width, region.height))
        let width = Int(ceil(region.width * scale))
        let height = Int(ceil(region.height * scale))
        func pixels(_ data: Data) -> [UInt8]? {
            guard let source = CGImageSourceCreateWithData(data as CFData, nil),
                let image = CGImageSourceCreateImageAtIndex(source, 0, nil),
                let crop = image.cropping(to: region.applying(CGAffineTransform(
                    scaleX: CGFloat(image.width) / size.width, y: CGFloat(image.height) / size.height)))
            else { return nil }
            var pixels = [UInt8](repeating: 0, count: width * height * 4)
            let ok = pixels.withUnsafeMutableBytes { buffer in
                guard let ctx = CGContext(data: buffer.baseAddress, width: width, height: height,
                    bitsPerComponent: 8, bytesPerRow: width * 4, space: CGColorSpaceCreateDeviceRGB(),
                    bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue) else { return false }
                ctx.draw(crop, in: CGRect(x: 0, y: 0, width: width, height: height))
                return true
            }
            return ok ? pixels : nil
        }
        guard let a = pixels(before), let b = pixels(after) else { return false }
        let span = gesture.via.isEmpty ? 0 : Int(max(bounds.width, bounds.height) * scale / 3)
        var first = max(width, height), last = 0, changes = 0
        for index in stride(from: 0, to: a.count, by: 4) {
            if (index..<(index + 3)).contains(where: { abs(Int(a[$0]) - Int(b[$0])) >= 24 }) {
                changes += 1
                let position = bounds.width > bounds.height ? (index / 4) % width : (index / 4) / width
                first = min(first, position)
                last = max(last, position)
                if changes >= 4, last - first >= span { return true }
            }
        }
        return false
    }
}
