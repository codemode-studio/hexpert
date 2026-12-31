import CoreGraphics

/// How much there is to see in each part of a display: text, controls and pictures count, plain areas don't.
/// Points are measured from the display's top left.
package struct ScreenDetail: Sendable {
    /// Up to this share of detail, a place counts as empty.
    static let empty = 0.002
    private static let edge = 10
    private static let step: CGFloat = 12
    private static let margin: CGFloat = 6

    private let width: Int
    private let height: Int
    private let scale: CGFloat
    /// Detail above and to the left of each pixel, so any rectangle takes four lookups.
    private let sums: [Int32]

    /// `gray` holds one byte per pixel, and `scale` is pixels per point.
    package init(gray: [UInt8], width: Int, height: Int, scale: CGFloat) {
        precondition(gray.count == width * height)
        self.width = width
        self.height = height
        self.scale = scale
        var sums = [Int32](repeating: 0, count: (width + 1) * (height + 1))
        for y in 0..<height {
            var row: Int32 = 0
            for x in 0..<width {
                let pixel = Int(gray[y * width + x])
                let right = x + 1 < width ? abs(Int(gray[y * width + x + 1]) - pixel) : 0
                let below = y + 1 < height ? abs(Int(gray[(y + 1) * width + x]) - pixel) : 0
                if max(right, below) > Self.edge { row += 1 }
                sums[(y + 1) * (width + 1) + x + 1] = sums[y * (width + 1) + x + 1] + row
            }
        }
        self.sums = sums
    }

    /// The share of `rect` that shows something, from 0 to 1.
    package func share(in rect: CGRect) -> Double {
        let left = min(width, max(0, Int(rect.minX * scale))), right = min(width, max(0, Int(rect.maxX * scale)))
        let top = min(height, max(0, Int(rect.minY * scale))), bottom = min(height, max(0, Int(rect.maxY * scale)))
        guard right > left, bottom > top else { return 1 }
        func sum(_ x: Int, _ y: Int) -> Int32 { sums[y * (width + 1) + x] }
        let found = sum(right, bottom) - sum(left, bottom) - sum(right, top) + sum(left, top)
        return Double(found) / Double((right - left) * (bottom - top))
    }

    /// A better place for something at `current` that belongs near `home`, or nil to leave it where it is.
    /// The empty place nearest to both wins, so a small shift beats a trip across the screen. On a full screen it moves only to cover less than half as much.
    package func place(for current: CGRect, home: CGRect, in bounds: CGRect, avoiding taken: [CGRect]) -> CGRect? {
        func detail(_ rect: CGRect) -> Double { share(in: rect.insetBy(dx: -Self.margin, dy: -Self.margin)) }
        func distance(_ a: CGRect, _ b: CGRect) -> CGFloat { hypot(a.midX - b.midX, a.midY - b.midY) }
        func isFree(_ rect: CGRect) -> Bool { !taken.contains { $0.intersects(rect) } }
        let covered = detail(current)
        guard covered > Self.empty || !isFree(current), bounds.width >= current.width, bounds.height >= current.height else { return nil }

        let origins = stride(from: bounds.minX, through: bounds.maxX - current.width, by: Self.step).flatMap { x in
            stride(from: bounds.minY, through: bounds.maxY - current.height, by: Self.step).map { CGPoint(x: x, y: $0) }
        }
        let diagonal = hypot(bounds.width, bounds.height)
        let places = ([home] + origins.map { CGRect(origin: $0, size: current.size) }).filter(isFree).map { rect in
            (rect: rect, detail: detail(rect), distance: (distance(rect, home) + distance(rect, current)) / diagonal)
        }
        if let nearest = places.filter({ $0.detail <= Self.empty }).min(by: { $0.distance < $1.distance }) { return nearest.rect }
        guard let clearest = places.min(by: { $0.detail + $0.distance / 20 < $1.detail + $1.distance / 20 }),
            clearest.detail < covered / 2 || !isFree(current) else { return nil }
        return clearest.rect
    }
}
