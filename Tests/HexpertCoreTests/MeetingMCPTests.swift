import Foundation
import Synchronization
import Testing

@testable import HexpertCore

final class MeetingMCPTests {
    let folder = FileManager.default.temporaryDirectory.appending(path: "m-\(UUID().uuidString.prefix(8))")
    var store: ConfigStore { ConfigStore(url: folder.appending(path: "config.json")) }
    var archive: MeetingArchive { MeetingArchive(folder: folder.appending(path: "meetings")) }

    deinit { try? FileManager.default.removeItem(at: folder) }

    @Test func `the CLI and MCP use the same desktop listener and disabling meetings revokes access`() async throws {
        var config = OverlayConfig.defaults(name: "Test")
        try store.save(config)
        let received = Mutex<[MeetingCommand]>([])
        let listener = try MeetingListener(store: store) { command in
            received.withLock { $0.append(command) }
            if case .record = command { throw ToolError("Declined.") }
            return ["state": "idle"]
        }
        defer { listener.stop() }
        let server = MeetingMCP(store: store, version: "test", access: .controls, archive: archive)
        let settings = SettingsMCP(store: store, version: "test")
        #expect(try await server.runCLI(["status"])["state"] == "idle")
        #expect(try await server.call("list_meetings", arguments: [:]) == nil)
        let id = UUID()
        _ = try await server.runCLI(["stop", "--id", id.uuidString])
        await #expect(throws: ToolError.self) { try await server.runCLI(["stop", "--id", "bad"]) }
        await #expect(throws: ToolError.self) { try await settings.call("record_meeting", arguments: ["title": "Review"]) }
        await #expect(throws: ToolError.self) { try await server.call("record_meeting", arguments: ["title": "Review", "request": "second"]) }
        config.meetingsEnabled = false
        try store.save(config)
        #expect(server.tools.isEmpty)
        await #expect(throws: ToolError.self) { try await server.call("record_meeting", arguments: [:]) }
        #expect(received.withLock { $0 } == [
            .status, .stop(id: id), .record(title: "Review"), .record(title: "Review", fromAssistant: true, requestID: "second"),
        ])
    }

    @Test func `providers get read-only local transcripts and search honors a changed setting`() async throws {
        var config = OverlayConfig.defaults(name: "Test")
        try store.save(config)
        let server = MeetingMCP(store: store, version: "test", access: .transcripts, archive: archive)
        let meeting = MeetingRecording(title: "Review")
        let writer = try MeetingRecorder(archive: archive, recording: meeting)
        let (audio, input) = MeetingRecorder.Input.makeStream()
        input.yield(MeetingAudio(source: .system, startSample: 0, samples: [Float](repeating: 0.2, count: 8_000)))
        input.finish()
        _ = try await writer.record(
            audio, transcribe: { _ in "How is the project?" }, onLine: { _ in },
            onWarning: { Issue.record("\($0)") }, onCaptureFailure: { Issue.record("\($0)") })
        #expect(try await server.call("record_meeting", arguments: [:]) == nil)
        #expect(try await server.runCLI(["list"]).arrayValue?.first?["id"]?.stringValue == meeting.id.uuidString)
        #expect(try await server.runCLI(["search", "PROJECT"]).arrayValue?.first?["title"] == "Review")
        #expect(try await server.runCLI(["transcript", meeting.id.uuidString]) == "[00:00] Them: How is the project?")
        await #expect(throws: ToolError.self) { try await server.runCLI(["transcript", "../../config"]) }
        config.searchMeetings = false
        try store.save(config)
        #expect(server.tools.isEmpty)
        await #expect(throws: ToolError.self) { try await server.runCLI(["list"]) }
    }
}
