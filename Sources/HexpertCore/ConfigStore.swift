import Foundation

/// The settings file the app and its MCP server share.
public struct ConfigStore: Sendable {
    public let url: URL

    public init(url: URL) {
        self.url = url
    }

    public static let standard = ConfigStore(
        url: FileManager.default.homeDirectoryForCurrentUser.appending(path: ".config/hexpert/config.json"))

    /// Notes agents write for the knowledge base, next to the settings file.
    public var notesFolder: URL { url.deletingLastPathComponent().appending(path: "notes") }

    public var exists: Bool { FileManager.default.fileExists(atPath: url.path) }

    public var modified: Date? {
        (try? FileManager.default.attributesOfItem(atPath: url.path))?[.modificationDate] as? Date
    }

    /// The saved config, or the defaults when there's no file yet.
    public func load() throws -> OverlayConfig {
        guard exists else { return .defaults(name: OverlayConfig.systemFirstName) }
        return try JSONDecoder().decode(OverlayConfig.self, from: Data(contentsOf: url))
    }

    /// A first launch turns on only the providers whose command-line tools have been used on this Mac.
    package func loadForLaunch(home: URL = FileManager.default.homeDirectoryForCurrentUser) throws -> OverlayConfig {
        if exists { return try load() }
        var setup = OverlayConfig.defaults(name: OverlayConfig.systemFirstName)
        setup.computerUse.enabled = true
        setup.computerUse.autonomy = .autonomous
        setup.openAtLogin = true
        for (id, folder) in ["claude": ".claude", "codex": ".codex"] {
            guard let index = setup.agents.firstIndex(where: { $0.id == id }) else { continue }
            setup.agents[index].enabled = FileManager.default.fileExists(atPath: home.appending(path: folder).path)
        }
        try save(setup)
        return setup
    }

    /// Moves in the settings folder an earlier version kept at `legacyFolder`, unless this store's folder
    /// already exists, and repoints knowledge sources that were inside it.
    public func moveIn(from legacyFolder: URL) throws {
        let fileManager = FileManager.default
        let folder = url.deletingLastPathComponent()
        guard !fileManager.fileExists(atPath: folder.path), fileManager.fileExists(atPath: legacyFolder.path) else { return }
        try fileManager.createDirectory(at: folder.deletingLastPathComponent(), withIntermediateDirectories: true)
        try fileManager.moveItem(at: legacyFolder, to: folder)

        guard exists else { return }
        var config = try load()
        let oldPrefix = SettingsMCP.abbreviated(legacyFolder.standardizedFileURL.path) + "/"
        let newPrefix = SettingsMCP.abbreviated(folder.standardizedFileURL.path) + "/"
        let moved = config.knowledge.indices.filter { config.knowledge[$0].path.hasPrefix(oldPrefix) }
        guard !moved.isEmpty else { return }
        for index in moved {
            config.knowledge[index].path = newPrefix + config.knowledge[index].path.dropFirst(oldPrefix.count)
        }
        try save(config)
    }

    public func save(_ config: OverlayConfig) throws {
        try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys, .withoutEscapingSlashes]
        try encoder.encode(config).write(to: url, options: .atomic)
    }
}

extension OverlayConfig {
    public static var systemFirstName: String {
        NSFullUserName().split(separator: " ").first.map(String.init) ?? NSUserName()
    }
}
