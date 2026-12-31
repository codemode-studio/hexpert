import CoreGraphics
import HexpertCore
import ScreenCaptureKit

enum DisplayGlance {
    /// Measures what a display shows, without Hexpert's own windows. The picture is never saved or shared.
    @concurrent static func detail(of display: CGDirectDisplayID) async -> ScreenDetail? {
        guard CGPreflightScreenCaptureAccess(),
            let content = try? await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: true),
            let target = content.displays.first(where: { $0.displayID == display }), target.width > 0 else { return nil }
        let scale = 0.5
        let width = Int(Double(target.width) * scale), height = Int(Double(target.height) * scale)
        let configuration = SCStreamConfiguration()
        configuration.width = width
        configuration.height = height
        configuration.showsCursor = false
        let own = content.applications.filter { $0.processID == getpid() }
        guard let image = try? await SCScreenshotManager.captureImage(
            contentFilter: SCContentFilter(display: target, excludingApplications: own, exceptingWindows: []), configuration: configuration)
        else { return nil }
        var gray = [UInt8](repeating: 0, count: width * height)
        let drawn = gray.withUnsafeMutableBytes { bytes in
            guard let context = CGContext(
                data: bytes.baseAddress, width: width, height: height, bitsPerComponent: 8, bytesPerRow: width,
                space: CGColorSpaceCreateDeviceGray(), bitmapInfo: CGImageAlphaInfo.none.rawValue) else { return false }
            context.draw(image, in: CGRect(x: 0, y: 0, width: width, height: height))
            return true
        }
        return drawn ? ScreenDetail(gray: gray, width: width, height: height, scale: scale) : nil
    }

    /// What identifies the windows in front, without the parts of a title that keep changing, such as a spinner.
    static func frontWindows() -> [String] {
        let windows = CGWindowListCopyWindowInfo([.optionOnScreenOnly, .excludeDesktopElements], kCGNullWindowID) as? [[String: Any]] ?? []
        return windows.lazy.filter {
            $0[kCGWindowLayer as String] as? Int == 0 && $0[kCGWindowOwnerPID as String] as? pid_t != getpid()
        }.prefix(3).map { window in
            let title = (window[kCGWindowName as String] as? String ?? "").filter(\.isLetter)
            return "\(window[kCGWindowNumber as String] ?? "") \(window[kCGWindowBounds as String] ?? "") \(title)"
        }
    }
}
