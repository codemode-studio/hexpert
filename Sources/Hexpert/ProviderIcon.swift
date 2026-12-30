import AppKit
import SwiftUI

extension Duration {
    var responseTime: String {
        if self < .milliseconds(1) { return "<1 ms" }
        if self < .seconds(1) { return formatted(.units(allowed: [.milliseconds], width: .narrow)) }
        return formatted(.units(allowed: [.seconds], width: .narrow, fractionalPart: .show(length: 1)))
    }
}

/// A provider's logo on its brand-colored tile.
struct ProviderIcon: View {
    let id: String
    var size: CGFloat = 22

    var body: some View {
        let style = Self.style(for: id)
        RoundedRectangle(cornerRadius: size * 0.27, style: .continuous)
            .fill(style.tile)
            .frame(width: size, height: size)
            .overlay {
                if let logo = Self.logo(id) {
                    Image(nsImage: logo).renderingMode(.template).resizable().scaledToFit()
                        .frame(width: size * 0.58, height: size * 0.58)
                } else {
                    Image(systemName: Self.symbol(id)).font(.system(size: size * 0.5, weight: .semibold))
                }
            }
            .foregroundStyle(.white)
    }

    private static func style(for id: String) -> (logo: String?, tile: Color) {
        switch id {
        case "claude": ("claude", Color(red: 0.85, green: 0.47, blue: 0.34))
        case "chatgpt", "codex": ("codex", Color(red: 0.17, green: 0.18, blue: 0.19))
        case "antigravity": ("agy", Color(red: 0.23, green: 0.44, blue: 0.85))
        case "grok": ("grok", .black)
        case "gemini": ("gemini", Color(red: 0.10, green: 0.45, blue: 0.91))
        case "copilot": ("copilot", Color(red: 0.14, green: 0.16, blue: 0.18))
        case "cursor": ("cursor", .black)
        case "local": (nil, .orange)
        case let id where id.hasPrefix("acp-"): (nil, .teal)
        default: (nil, Color(white: 0.28))
        }
    }

    private static func symbol(_ id: String) -> String {
        if id == "local" { return "bolt.fill" }
        return id.hasPrefix("acp-") ? "puzzlepiece.extension" : "terminal"
    }

    private static var logos: [String: NSImage] = [:]

    private static func cachedFile(_ id: String) -> URL? {
        guard id.wholeMatch(of: /acp-[a-z0-9-]{1,64}/) != nil else { return nil }
        return FileManager.default.homeDirectoryForCurrentUser.appending(path: "Library/Caches/Hexpert/icons/\(id).svg")
    }

    static func cacheLogo(_ data: Data, for id: String) -> NSImage? {
        guard let url = cachedFile(id), let image = NSImage(data: data), image.isValid else { return nil }
        image.isTemplate = true
        logos[id] = image
        Task.detached(priority: .utility) {
            try? FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
            try? data.write(to: url, options: .atomic)
        }
        return image
    }

    static func logo(_ id: String) -> NSImage? {
        if let cached = logos[id] { return cached }
        let bundled = style(for: id).logo.flatMap { Bundle.main.url(forResource: $0, withExtension: "svg") }
        guard let file = bundled ?? cachedFile(id), let image = NSImage(contentsOf: file) else { return nil }
        image.isTemplate = true
        logos[id] = image
        return image
    }

    /// The logo sized for a menu item.
    static func menuImage(_ id: String) -> NSImage {
        let source = logo(id) ?? NSImage(systemSymbolName: symbol(id), accessibilityDescription: nil) ?? NSImage()
        let image = NSImage(size: NSSize(width: 16, height: 16), flipped: false) { rect in
            source.draw(in: rect)
            return true
        }
        image.isTemplate = true
        return image
    }
}
