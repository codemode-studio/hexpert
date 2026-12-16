import AppKit
import ApplicationServices
import HexpertCore

enum ComputerAccess: String, CaseIterable, LocalizedError {
    case accessibility = "Accessibility"
    case recording = "Screen Recording"

    static let helper = Bundle.main.bundleURL.appending(path: "Contents/Helpers/cua-driver")

    nonisolated var errorDescription: String? {
        "Allow \(rawValue) for Hexpert in Settings › Computer Use."
    }

    var granted: Bool {
        switch self {
        case .accessibility: AXIsProcessTrusted()
        case .recording: CGPreflightScreenCaptureAccess()
        }
    }

    func request() {
        switch self {
        case .accessibility:
            _ = AXIsProcessTrustedWithOptions(["AXTrustedCheckOptionPrompt": true] as CFDictionary)
        case .recording: _ = CGRequestScreenCaptureAccess()
        }
    }

    func openSettings() {
        let pane = self == .accessibility ? "Accessibility" : "ScreenCapture"
        if let url = URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_\(pane)") {
            NSWorkspace.shared.open(url)
        }
    }

    static func focused(in allowed: [String]) -> Task<ComputerWindow?, Never>? {
        guard let app = NSWorkspace.shared.frontmostApplication, let id = app.bundleIdentifier,
            allowed.contains(id), ComputerUseSettings.canAdd(id) else { return nil }
        let pid = app.processIdentifier
        return Task {
            let window = try? await windows(in: [id], screenshot: false).first { $0.pid == pid }
            guard !Task.isCancelled, NSWorkspace.shared.frontmostApplication?.processIdentifier == pid else { return nil }
            return window
        }
    }

    @concurrent static func windows(in allowed: [String], screenshot: Bool) async throws -> [ComputerWindow] {
        guard AXIsProcessTrusted() else { throw Self.accessibility }
        if screenshot, !CGPreflightScreenCaptureAccess() { throw Self.recording }
        let ids = Set(allowed.filter(ComputerUseSettings.canAdd))
        var apps: [pid_t: NSRunningApplication] = [:]
        for app in NSWorkspace.shared.runningApplications {
            guard let id = app.bundleIdentifier, ids.contains(id), id != Bundle.main.bundleIdentifier,
                app.activationPolicy == .regular, !app.isTerminated, app.processIdentifier != getpid()
            else { continue }
            apps[app.processIdentifier] = app
        }
        guard !apps.isEmpty, let windows = CGWindowListCopyWindowInfo(
            [.optionOnScreenOnly, .excludeDesktopElements], kCGNullWindowID) as? [[String: Any]]
        else { return [] }
        return windows.compactMap { item in
            guard let pid = item[kCGWindowOwnerPID as String] as? pid_t, let app = apps[pid],
                let bundleID = app.bundleIdentifier, let id = item[kCGWindowNumber as String] as? CGWindowID,
                item[kCGWindowLayer as String] as? Int == 0, let name = app.localizedName
            else { return nil }
            return ComputerWindow(
                id: id, pid: pid, bundleID: bundleID, app: name, title: item[kCGWindowName as String] as? String ?? "",
                isElectron: app.isElectron)
        }
    }
}

extension NSRunningApplication {
    nonisolated var isElectron: Bool {
        guard let framework = bundleURL?.appending(path: "Contents/Frameworks/Electron Framework.framework") else { return false }
        return FileManager.default.fileExists(atPath: framework.path)
    }
}
