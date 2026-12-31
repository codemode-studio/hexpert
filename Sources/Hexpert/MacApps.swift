import AppKit
import HexpertCore
import UniformTypeIdentifiers

enum MacApps {
    /// The app macOS opens command-line programs with. Terminals set themselves as the default through it.
    static var defaultTerminal: String {
        NSWorkspace.shared.urlForApplication(toOpen: .unixExecutable)?.deletingPathExtension().lastPathComponent ?? "Terminal"
    }

    /// Lists currently running user/background apps plus installed apps so the local router can resolve names accurately.
    static func list(reusing cached: [DecisionApp]? = nil) -> [DecisionApp] {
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
            // Electron apps run helpers named after themselves, which makes the app's own name ambiguous.
            if app.bundleURL?.path.contains(".app/Contents/Frameworks/") == true { continue }
            guard seen.insert(id).inserted else { continue }
            result.append(DecisionApp(
                id: id,
                name: name,
                running: true,
                background: app.activationPolicy != .regular || app.isHidden
            ))
        }

        if let cached,
            result.elementsEqual(cached.prefix(while: { $0.running }), by: {
                $0.id == $1.id && $0.name == $1.name && $0.running == $1.running && $0.background == $1.background
            })
        {
            return cached
        }
        let roots = [
            URL(fileURLWithPath: "/Applications"),
            URL(fileURLWithPath: "/System/Applications"),
            URL(fileURLWithPath: "/System/Applications/Utilities"),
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
        try Task.checkCancellation()
        let candidates = NSRunningApplication.runningApplications(withBundleIdentifier: bundleID)
            .filter { !$0.isTerminated && $0.activationPolicy == .regular }
        if let running = candidates.first(where: \.isActive)
            ?? candidates.first(where: { ComputerAccess.hasOnScreenWindow(pid: $0.processIdentifier) })
            ?? candidates.first
        {
            let pid = running.processIdentifier
            let hasVisible = ComputerAccess.hasOnScreenWindow(pid: pid)
            if hasVisible {
                if running.isActive { return }
                if running.isHidden { running.unhide() }
                ComputerAccess.activatePreservingFrontWindow(running)
                for _ in 0..<6 {
                    if running.isActive { return }
                    try await Task.sleep(for: .milliseconds(25))
                }
                if running.isActive { return }
            } else if running.isHidden {
                running.unhide()
                ComputerAccess.activatePreservingFrontWindow(running)
                for _ in 0..<6 {
                    if running.isActive && ComputerAccess.hasOnScreenWindow(pid: pid) { return }
                    try await Task.sleep(for: .milliseconds(25))
                }
            }
        }
        guard let url = NSWorkspace.shared.urlForApplication(withBundleIdentifier: bundleID) else {
            throw HexEngineError(message: "Couldn’t find that app on this Mac.")
        }
        let configuration = NSWorkspace.OpenConfiguration()
        configuration.activates = true
        if ProcessInfo.processInfo.environment["ELECTRON_RUN_AS_NODE"] != nil {
            var env = ProcessInfo.processInfo.environment
            env.removeValue(forKey: "ELECTRON_RUN_AS_NODE")
            configuration.environment = env
        }
        try Task.checkCancellation()
        _ = try await NSWorkspace.shared.openApplication(at: url, configuration: configuration)
    }

    static func resolve(
        named query: String, decider: DecisionEngine?, aliases: [LearnedAppAlias] = [], allows: (String) -> Bool
    ) async throws -> DecisionApp {
        let trimmed = query.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else { throw HexEngineError(message: "Pass an app name to focus or open.") }
        let apps = SpeechVocabularyStore.attachAliases(aliases, to: list())
        var match = apps.first(where: { $0.id.caseInsensitiveCompare(trimmed) == .orderedSame })
            ?? apps.first(where: { $0.name.caseInsensitiveCompare(trimmed) == .orderedSame })
        if match == nil, let decider {
            switch await decider.resolveApp(trimmed, apps: apps) {
            case .app(let id): match = apps.first { $0.id == id }
            case .ambiguous(let names):
                throw HexEngineError(message: "“\(trimmed)” could be \(names.formatted(.list(type: .or))). Use the exact app name.")
            case .none: break
            }
        }
        if match == nil {
            let normalized = normalize(trimmed)
            match = onlyMatch(apps.filter { normalize($0.name).hasPrefix(normalized) })
        }
        guard let match else {
            throw HexEngineError(message: "Couldn’t find an app named “\(trimmed)” on this Mac.")
        }
        guard allows(match.id) else {
            throw HexEngineError(message: "\(match.name) isn’t allowed for Computer Use.")
        }
        return match
    }

    /// The one app whose name starts with what was asked, like “T3 Code (Nightly)” for “T3 Code”, preferring a running copy.
    private static func onlyMatch(_ candidates: [DecisionApp]) -> DecisionApp? {
        if candidates.count == 1 { return candidates[0] }
        let running = candidates.filter(\.running)
        return running.count == 1 ? running[0] : nil
    }

    private static func normalize(_ text: String) -> String {
        text.lowercased().filter { $0.isLetter || $0.isNumber }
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
