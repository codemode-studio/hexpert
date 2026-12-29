// Draws the app icon and writes Support/AppIcon.icns and assets/hexpert-1024.png for the README.
// Usage: swift scripts/make-icon.swift
import AppKit

let root = URL(fileURLWithPath: #filePath).deletingLastPathComponent().deletingLastPathComponent()

/// A continuous-corner squircle like the macOS icon mask: the 824-point body on the 1024 grid.
func squircle(origin: Double = 100, size: Double = 824, exponent: Double = 5) -> String {
    let half = size / 2, center = origin + half
    let points = (0...96).map { step -> String in
        let angle = Double(step) / 96 * 2 * .pi
        let (c, s) = (cos(angle), sin(angle))
        let x = center + half * (c < 0 ? -1 : 1) * pow(abs(c), 2 / exponent)
        let y = center + half * (s < 0 ? -1 : 1) * pow(abs(s), 2 / exponent)
        return String(format: "%.1f,%.1f", x, y)
    }
    return "M" + points.joined(separator: "L") + "Z"
}

let body = squircle()

func svg(_ content: String) -> String {
    #"<svg xmlns="http://www.w3.org/2000/svg" width="1024" height="1024" viewBox="0 0 1024 1024">\#(content)</svg>"#
}

let background = svg(#"""
    <defs>
      <linearGradient id="bg" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#14204a"/><stop offset=".55" stop-color="#1f3f8a"/><stop offset="1" stop-color="#1a8fb5"/></linearGradient>
      <radialGradient id="glow" cx=".72" cy=".2" r=".8"><stop offset="0" stop-color="#5ee0ff" stop-opacity=".45"/><stop offset="1" stop-color="#5ee0ff" stop-opacity="0"/></radialGradient>
      <linearGradient id="sheen" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#fff" stop-opacity=".3"/><stop offset=".45" stop-color="#fff" stop-opacity="0"/></linearGradient>
    </defs>
    <path d="\#(body)" fill="url(#bg)"/>
    <path d="\#(body)" fill="url(#glow)"/>
    <path d="\#(body)" fill="url(#sheen)"/>
    <path d="\#(body)" fill="none" stroke="#fff" stroke-opacity=".28" stroke-width="5"/>
    """#)

let hexagon = "M512 196C524 196 536 199 546 205L768 333C789 345 802 367 802 392V632C802 657 789 679 768 691L546 819C525 831 499 831 478 819L256 691C235 679 222 657 222 632V392C222 367 235 345 256 333L478 205C488 199 500 196 512 196Z"

let rim = stride(from: 72, to: 0, by: -4).map {
    ##"<path d="\##(hexagon)" fill="none" stroke="#fff" stroke-opacity=".08" stroke-width="\##($0)"/>"##
}.joined()

let bubble = svg(#"""
    <defs>
      <clipPath id="edge"><path d="\#(hexagon)"/></clipPath>
      <linearGradient id="glass" gradientUnits="userSpaceOnUse" x1="400" y1="196" x2="624" y2="831"><stop offset="0" stop-color="#fff"/><stop offset="1" stop-color="#e6e2ff"/></linearGradient>
      <radialGradient id="violet" gradientUnits="userSpaceOnUse" cx="691" cy="721" r="430"><stop offset="0" stop-color="#8f7dff" stop-opacity=".92"/><stop offset=".45" stop-color="#8f7dff" stop-opacity=".55"/><stop offset="1" stop-color="#8f7dff" stop-opacity="0"/></radialGradient>
      <radialGradient id="cyan" gradientUnits="userSpaceOnUse" cx="322" cy="314" r="360"><stop offset="0" stop-color="#7de8ff" stop-opacity=".85"/><stop offset=".45" stop-color="#7de8ff" stop-opacity=".51"/><stop offset="1" stop-color="#7de8ff" stop-opacity="0"/></radialGradient>
    </defs>
    <path d="\#(hexagon)" fill="url(#glass)"/>
    <path d="\#(hexagon)" fill="url(#violet)"/>
    <path d="\#(hexagon)" fill="url(#cyan)"/>
    <g clip-path="url(#edge)">
      \#(rim)
      <path d="M276 436V404C276 382 286 368 304 358L470 262" fill="none" stroke="#fff" stroke-opacity=".95" stroke-width="22" stroke-linecap="round"/>
    </g>
    """#)

let bars = svg(#"""
    <defs><linearGradient id="bar" gradientUnits="userSpaceOnUse" x1="0" y1="370" x2="0" y2="656"><stop offset="0" stop-color="#2eb5eb"/><stop offset="1" stop-color="#6b54f0"/></linearGradient></defs>
    <g stroke="url(#bar)" stroke-width="62" stroke-linecap="round"><path d="M396 454v118"/><path d="M512 392v242"/><path d="M628 454v118"/></g>
    """#)

func image(_ source: String) -> NSImage {
    guard let image = NSImage(data: Data(source.utf8)) else { fatalError("Couldn't read an icon layer") }
    return image
}

let layers: [(NSImage, NSShadow?)] = [
    (image(background), shadow(color: .black.withAlphaComponent(0.3), offset: -12, blur: 28)),
    (image(bubble), shadow(color: NSColor(red: 0.02, green: 0.04, blue: 0.14, alpha: 0.5), offset: -20, blur: 48)),
    (image(bars), nil),
]

func shadow(color: NSColor, offset: Double, blur: Double) -> NSShadow {
    let shadow = NSShadow()
    shadow.shadowColor = color
    shadow.shadowOffset = NSSize(width: 0, height: offset)
    shadow.shadowBlurRadius = blur
    return shadow
}

func render(pixels: Int) -> Data {
    let rep = NSBitmapImageRep(
        bitmapDataPlanes: nil, pixelsWide: pixels, pixelsHigh: pixels, bitsPerSample: 8, samplesPerPixel: 4,
        hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
    rep.size = NSSize(width: 1024, height: 1024)
    NSGraphicsContext.saveGraphicsState()
    NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: rep)
    NSGraphicsContext.current?.imageInterpolation = .high
    for (layer, layerShadow) in layers {
        NSGraphicsContext.saveGraphicsState()
        layerShadow?.set()
        layer.draw(in: NSRect(x: 0, y: 0, width: 1024, height: 1024))
        NSGraphicsContext.restoreGraphicsState()
    }
    NSGraphicsContext.restoreGraphicsState()
    return rep.representation(using: .png, properties: [:])!
}

let iconset = root.appending(path: "build/AppIcon.iconset")
try? FileManager.default.removeItem(at: iconset)
try FileManager.default.createDirectory(at: iconset, withIntermediateDirectories: true)
for points in [16, 32, 128, 256, 512] {
    try render(pixels: points).write(to: iconset.appending(path: "icon_\(points)x\(points).png"))
    try render(pixels: points * 2).write(to: iconset.appending(path: "icon_\(points)x\(points)@2x.png"))
}
let iconutil = Process()
iconutil.executableURL = URL(fileURLWithPath: "/usr/bin/iconutil")
iconutil.arguments = ["-c", "icns", iconset.path, "-o", root.appending(path: "Support/AppIcon.icns").path]
try iconutil.run()
iconutil.waitUntilExit()
try FileManager.default.removeItem(at: iconset)
print(iconutil.terminationStatus == 0 ? "Wrote Support/AppIcon.icns" : "iconutil failed")
try render(pixels: 1024).write(to: root.appending(path: "assets/hexpert-1024.png"))
print("Wrote assets/hexpert-1024.png")
