import Foundation
import HexpertCore
import os

enum ConfigFile {
    private static let logger = Logger(subsystem: "dev.donnes.hexpert", category: "config")
    private static let home = FileManager.default.homeDirectoryForCurrentUser

    static let store = ConfigStore.standard
    static let providers = home.appending(path: "Library/Application Support/Hexpert/providers")
    static let workspace = home.appending(path: "Library/Application Support/Hexpert/workspace")
    static let history = home.appending(path: "Library/Application Support/Hexpert/history")
    static let habits = HabitStore(url: home.appending(path: "Library/Application Support/Hexpert/habits.json"))
    static let monitors = MonitorStore(url: home.appending(path: "Library/Application Support/Hexpert/monitors.json"))
    static let routing = home.appending(path: "Library/Application Support/Hexpert/routing")
    static let annotations = home.appending(path: "Library/Application Support/Hexpert/annotations")
    /// Hex's engine keeps its speech models and logs here.
    static let engineFolder = home.appending(path: "Library/Application Support/Hexpert/engine")
    static let hexSettingsURL = home.appending(path: "Library/Application Support/Hex/settings.json")
    static let vocabularyStore = SpeechVocabularyStore(engineFolder: engineFolder, hexSettingsURL: hexSettingsURL)
    static let engineExecutable = Bundle.main.bundleURL.appending(path: "Contents/Helpers/hex")
    /// Managed `llama-server` and local decision model (`d1-2B`) live here.
    static let decisionFolder = home.appending(path: "Library/Application Support/Hexpert/decision")
    static let decisionModels = DecisionModelStore(root: decisionFolder)
    static let decisionExecutable = Bundle.main.bundleURL.appending(path: "Contents/Helpers/hexpert-decide")

    static func logURL(for name: String) -> URL {
        home.appending(path: "Library/Logs/Hexpert/\(name).log")
    }

    /// Hexpert was named Hex Overlay through 0.1.2. Moves that name's settings and history once.
    static func moveHexOverlayData() {
        do {
            try store.moveIn(from: home.appending(path: ".config/hex-overlay"))
            let support = workspace.deletingLastPathComponent()
            let legacySupport = home.appending(path: "Library/Application Support/HexOverlay")
            let fileManager = FileManager.default
            if !fileManager.fileExists(atPath: support.path), fileManager.fileExists(atPath: legacySupport.path) {
                try fileManager.moveItem(at: legacySupport, to: support)
            }
        } catch {
            logger.error("Couldn't move Hex Overlay's data: \(error.localizedDescription, privacy: .public)")
        }
    }

    /// Reads the config, writing the defaults on first launch. A file that doesn't load is left alone.
    static func load() -> OverlayConfig {
        try? FileManager.default.createDirectory(at: workspace, withIntermediateDirectories: true)
        do {
            return try store.loadForLaunch()
        } catch {
            logger.error("Couldn't read \(store.url.path, privacy: .public), using defaults: \(error.localizedDescription, privacy: .public)")
            return OverlayConfig.defaults(name: OverlayConfig.systemFirstName)
        }
    }

    static func save(_ config: OverlayConfig) {
        do {
            try store.save(config)
        } catch {
            logger.error("Couldn't save \(store.url.path, privacy: .public): \(error.localizedDescription, privacy: .public)")
        }
    }
}

/// The options each provider last reported, so Settings can show models without starting the provider.
enum OptionsCache {
    struct Entry: Codable {
        var commandLine: String
        var fetched: Date
        var options: [SessionOption]
        var optionsByModel: [String: [SessionOption]]?
    }

    private static let url = FileManager.default.homeDirectoryForCurrentUser
        .appending(path: "Library/Caches/Hexpert/provider-options.json")

    static func load() -> [String: Entry] {
        guard let data = try? Data(contentsOf: url) else { return [:] }
        return (try? JSONDecoder().decode([String: Entry].self, from: data)) ?? [:]
    }

    static func save(_ entries: [String: Entry]) {
        try? FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        try? JSONEncoder().encode(entries).write(to: url, options: .atomic)
    }
}
