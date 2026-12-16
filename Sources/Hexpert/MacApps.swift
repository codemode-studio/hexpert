import AppKit
import HexpertCore

enum MacApps {
    /// Lists currently running user/background apps plus installed apps so the local router can resolve names accurately.
    static func list() -> [DecisionApp] {
        let selfID = Bundle.main.bundleIdentifier
        var seen: Set<String> = []
        var result: [DecisionApp] = []

        for app in NSWorkspace.shared.runningApplications {
            guard !app.isTerminated,
                let id = app.bundleIdentifier, id != selfID,
                app.activationPolicy == .regular || app.activationPolicy == .accessory,
                let name = app.localizedName, !name.isEmpty
            else { continue }
            if let path = app.bundleURL?.path, path.hasPrefix("/System/Library/CoreServices/"), id != "com.apple.finder" {
                continue
            }
            guard seen.insert(id).inserted else { continue }
            result.append(DecisionApp(
                id: id,
                name: name,
                running: true,
                background: app.activationPolicy != .regular || app.isHidden
            ))
        }

        let roots = [
            URL(fileURLWithPath: "/Applications"),
            URL(fileURLWithPath: "/System/Applications"),
            FileManager.default.homeDirectoryForCurrentUser.appending(path: "Applications"),
        ]
        for root in roots {
            guard let items = try? FileManager.default.contentsOfDirectory(
                at: root, includingPropertiesForKeys: nil, options: [.skipsHiddenFiles])
            else { continue }
            for url in items where url.pathExtension == "app" {
                guard let bundle = Bundle(url: url),
                    let id = bundle.bundleIdentifier, id != selfID,
                    seen.insert(id).inserted
                else { continue }
                let display = FileManager.default.displayName(atPath: url.path)
                let name = display.hasSuffix(".app") ? String(display.dropLast(4)) : display
                result.append(DecisionApp(id: id, name: name, running: false, background: false))
            }
        }
        return result
    }

    static func open(bundleID: String) async throws {
        if let running = NSRunningApplication.runningApplications(withBundleIdentifier: bundleID).first(where: { !$0.isTerminated }),
            running.activationPolicy == .regular
        {
            running.activate(options: [.activateAllWindows])
        }
        guard let url = NSWorkspace.shared.urlForApplication(withBundleIdentifier: bundleID) else {
            throw HexEngineError(message: "Couldn’t find that app on this Mac.")
        }
        let configuration = NSWorkspace.OpenConfiguration()
        configuration.activates = true
        _ = try await NSWorkspace.shared.openApplication(at: url, configuration: configuration)
    }

    /// Terminates all running instances of `bundleID`, escalating to force-terminate if a background app ignores polite quit.
    static func quit(bundleID: String, force: Bool) async throws -> Bool {
        let targets = NSRunningApplication.runningApplications(withBundleIdentifier: bundleID).filter { !$0.isTerminated }
        guard !targets.isEmpty else { return false }
        for app in targets {
            _ = force ? app.forceTerminate() : app.terminate()
        }
        for _ in 0..<15 {
            if targets.allSatisfy(\.isTerminated) { return true }
            try await Task.sleep(for: .milliseconds(100))
        }
        for app in targets where !app.isTerminated {
            _ = app.forceTerminate()
        }
        for _ in 0..<5 {
            if targets.allSatisfy(\.isTerminated) { return true }
            try await Task.sleep(for: .milliseconds(100))
        }
        return targets.allSatisfy(\.isTerminated)
    }
}
