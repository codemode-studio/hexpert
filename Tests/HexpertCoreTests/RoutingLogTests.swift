import Foundation
import Testing

@testable import HexpertCore

struct RoutingLogTests {
    let folder = FileManager.default.temporaryDirectory.appending(path: "routing-\(UUID())")
    let request: JSONValue = ["text": "open Safari", "apps": [], "focusedApp": .null, "continuousMode": true]
    let raw: JSONValue = ["action": "ignore", "source": "systemone", "confidence": .number(0.9), "latencyMs": .number(212.5)]

    func lines(in log: RoutingLog, on date: Date) throws -> [JSONValue] {
        try String(contentsOf: log.url(for: date), encoding: .utf8).split(separator: "\n").map { try JSONValue.decode(Data($0.utf8)) }
    }

    @Test func `a decision and its outcome append replayable lines to the day's file`() throws {
        defer { try? FileManager.default.removeItem(at: folder) }
        let log = RoutingLog(folder: folder)
        var config = OverlayConfig.defaults(name: "Donald")
        config.routingLog = true
        let id = UUID()
        let date = try #require(Calendar.current.date(from: DateComponents(year: 2026, month: 12, day: 19, hour: 23, minute: 30)))

        try log.decision(DecisionResult.parse(raw, request: request), id: id, mode: .continuous, config: config, at: date)
        try log.outcome(.done, detail: "Opened Safari.", id: id, config: config, at: date)

        #expect(log.url(for: date).lastPathComponent == "2026-12-19.jsonl")
        let logged = try lines(in: log, on: date)
        #expect(logged.count == 2)
        #expect(logged[0]["id"] == .string(id.uuidString))
        #expect(logged[0]["mode"] == "continuous")
        #expect(logged[0]["request"] == request)
        #expect(logged[0]["decision"] == raw)
        #expect(logged[0]["at"]?.stringValue.flatMap { try? Date($0, strategy: .iso8601) } == date)
        #expect(logged[1] == ["at": logged[0]["at"] ?? .null, "id": .string(id.uuidString), "outcome": "done", "detail": "Opened Safari."])
    }

    @Test(arguments: [(false, false), (true, true)])
    func `nothing is written while the log is off or private mode is on`(routingLog: Bool, privateMode: Bool) throws {
        defer { try? FileManager.default.removeItem(at: folder) }
        var config = OverlayConfig.defaults(name: "Donald")
        config.routingLog = routingLog
        config.privateMode = privateMode
        let log = RoutingLog(folder: folder)

        try log.decision(DecisionResult.parse(raw, request: request), id: UUID(), mode: .held, config: config)
        try log.outcome(.failed, detail: "No", id: UUID(), config: config)

        #expect(!FileManager.default.fileExists(atPath: folder.path))
    }

    @Test func `a saved clip is the audio the model heard and only the newest are kept`() throws {
        defer { try? FileManager.default.removeItem(at: folder) }
        let log = RoutingLog(folder: folder)
        var config = OverlayConfig.defaults(name: "Donald")
        config.routingLog = true
        config.routingAudio = true
        let samples: [Float] = [0, 0.5, -0.5, 1]
        let date = Date(timeIntervalSince1970: 1_800_000_000)

        for index in 0...RoutingLog.maxClips {
            try log.speech(
                samples, heard: "clip \(index)", model: "parakeet_v3", language: "auto", config: config, at: date + Double(index) / 100)
        }

        let logged = try lines(in: log, on: date)
        let kept = try FileManager.default.contentsOfDirectory(atPath: log.audioFolder.path)
        #expect(kept.count == RoutingLog.maxClips)
        #expect(logged.first?["heard"] == "clip 0" && !kept.contains { logged.first?["audio"]?.stringValue == "audio/\($0)" })
        let newest = try #require(logged.last?["audio"]?.stringValue)
        #expect(try Data(contentsOf: folder.appending(path: newest)) == WAV.encode(samples))
    }

    @Test(arguments: [(true, false, false), (false, true, false), (true, true, true)])
    func `no audio is saved unless both switches are on and private mode is off`(
        routingLog: Bool, routingAudio: Bool, privateMode: Bool
    ) throws {
        defer { try? FileManager.default.removeItem(at: folder) }
        var config = OverlayConfig.defaults(name: "Donald")
        config.routingLog = routingLog
        config.routingAudio = routingAudio
        config.privateMode = privateMode

        try RoutingLog(folder: folder).speech([0.5], heard: "Hi", model: "parakeet_v3", language: "auto", config: config)

        #expect(!FileManager.default.fileExists(atPath: folder.path))
    }

    @Test func `delete removes every log file`() throws {
        var config = OverlayConfig.defaults(name: "Donald")
        config.routingLog = true
        let log = RoutingLog(folder: folder)
        try log.decision(DecisionResult.parse(raw, request: request), id: UUID(), mode: .typed, config: config)
        #expect(FileManager.default.fileExists(atPath: folder.path))

        try log.delete()
        try log.delete()

        #expect(!FileManager.default.fileExists(atPath: folder.path))
    }
}
