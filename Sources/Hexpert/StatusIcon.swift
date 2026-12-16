import AppKit

/// The menu bar glyph: an outlined hex bubble when idle, filled with the waveform cut out while listening.
enum StatusIcon {
    static let idle = template { svg("status-idle")?.draw(in: $0) }

    static let listening = template { rect in
        svg("status-listening")?.draw(in: rect)
        svg("status-bars")?.draw(in: rect, from: .zero, operation: .destinationOut, fraction: 1)
    }

    private static func template(_ draw: @escaping (NSRect) -> Void) -> NSImage {
        let image = NSImage(size: NSSize(width: 18, height: 18), flipped: false) { rect in
            draw(rect)
            return true
        }
        image.isTemplate = true
        return image
    }

    private static func svg(_ name: String) -> NSImage? {
        Bundle.main.url(forResource: name, withExtension: "svg").flatMap(NSImage.init(contentsOf:))
    }
}
