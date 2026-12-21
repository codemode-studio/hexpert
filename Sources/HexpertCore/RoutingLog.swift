import Foundation

/// Every local routing decision, appended one JSON object per line to a file per local day, when the user turns it on.
public struct RoutingLog: Sendable {
    public enum Mode: String, Sendable {
        case held, typed, continuous
    }

    public enum Outcome: String, Sendable {
        case done, failed, stopped
    }

    public static let maxClips = 500

    public let folder: URL
    public var audioFolder: URL { folder.appending(path: "audio") }

    public init(folder: URL) {
        self.folder = folder
    }

    public static func isEnabled(_ config: OverlayConfig) -> Bool {
        config.routingLog && !config.privateMode
    }

    public func url(for date: Date) -> URL {
        let day = Calendar.current.dateComponents([.year, .month, .day], from: date)
        let name = String(format: "%04d-%02d-%02d", day.year ?? 0, day.month ?? 0, day.day ?? 0)
        return folder.appending(path: "\(name).jsonl")
    }

    public func decision(_ result: DecisionResult, id: UUID, mode: Mode, config: OverlayConfig, at date: Date = .now) throws {
        try append(["id": .string(id.uuidString), "mode": .string(mode.rawValue), "request": result.request, "decision": result.raw], config: config, at: date)
    }

    public func outcome(_ outcome: Outcome, detail: String, id: UUID, config: OverlayConfig, at date: Date = .now) throws {
        try append(["id": .string(id.uuidString), "outcome": .string(outcome.rawValue), "detail": .string(detail)], config: config, at: date)
    }

    /// Saves the audio the speech model heard beside the text it produced, dropping the oldest clips past the limit.
    public func speech(
        _ samples: [Float], heard: String, model: String, language: String, config: OverlayConfig, at date: Date = .now
    ) throws {
        guard Self.isEnabled(config), config.routingAudio else { return }
        let name = "\(Int(date.timeIntervalSince1970 * 1000))-\(UUID().uuidString.prefix(8)).wav"
        let files = FileManager.default
        try files.createDirectory(at: audioFolder, withIntermediateDirectories: true)
        try WAV.encode(samples).write(to: audioFolder.appending(path: name), options: .atomic)
        try append(
            ["audio": .string("audio/\(name)"), "heard": .string(heard), "model": .string(model), "language": .string(language)],
            config: config, at: date)
        let clips = try files.contentsOfDirectory(atPath: audioFolder.path).filter { $0.hasSuffix(".wav") }.sorted()
        for clip in clips.dropLast(Self.maxClips) {
            try files.removeItem(at: audioFolder.appending(path: clip))
        }
    }

    public func delete() throws {
        guard FileManager.default.fileExists(atPath: folder.path) else { return }
        try FileManager.default.removeItem(at: folder)
    }

    private func append(_ fields: [String: JSONValue], config: OverlayConfig, at date: Date) throws {
        guard Self.isEnabled(config) else { return }
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.sortedKeys, .withoutEscapingSlashes]
        var fields = fields
        fields["at"] = .string(date.formatted(.iso8601))
        var line = try encoder.encode(JSONValue.object(fields))
        line.append(0x0A)

        let url = url(for: date)
        if !FileManager.default.fileExists(atPath: url.path) {
            try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
            try Data().write(to: url)
        }
        let handle = try FileHandle(forWritingTo: url)
        defer { try? handle.close() }
        try handle.seekToEnd()
        try handle.write(contentsOf: line)
    }
}
