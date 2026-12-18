import Foundation
import Testing

@testable import HexpertCore

struct HistoryTests {
    @Test func `each event appends a typed line to the meeting's file`() throws {
        let folder = FileManager.default.temporaryDirectory.appending(path: "history-\(UUID())")
        defer { try? FileManager.default.removeItem(at: folder) }
        let log = HistoryLog(folder: folder)
        let request = UUID()

        try log.append(
            .request(.init(id: request, request: .question("Why Swift?"), reasons: ["question_mark"], agents: ["claude"])),
            meeting: "m1")
        try log.append(
            .attempt(
                .init(
                    request: request, agent: "claude", options: ["model": "opus"], prompt: "TASK", outcome: .stopped,
                    text: "Because", error: nil, firstWords: .milliseconds(1500), duration: .seconds(3),
                    speech: .init(model: "test", language: "pt", microphoneStart: .milliseconds(50), releaseToText: .milliseconds(80), reusedPreview: true),
                    firstActivity: .milliseconds(250))),
            meeting: "m1")

        let lines = try String(contentsOf: log.url(forMeeting: "m1"), encoding: .utf8).split(separator: "\n")
        let events = try lines.map { try JSONValue.decode(Data($0.utf8)) }
        #expect(events.count == 2)
        #expect(events[0]["type"]?.stringValue == "request")
        #expect(events[0]["text"]?.stringValue == "Why Swift?")
        #expect(events[0]["at"]?.stringValue != nil)
        #expect(events[1]["type"]?.stringValue == "attempt")
        #expect(events[1]["request"]?.stringValue == request.uuidString)
        #expect(events[1]["outcome"]?.stringValue == "stopped")
        #expect(events[1]["firstWordsSeconds"] == .number(1.5))
        #expect(events[1]["firstActivitySeconds"] == .number(0.25))
        #expect(events[1]["speech"]?["releaseToTextSeconds"] == .number(0.08))
        #expect(events[1]["speech"]?["reusedPreview"] == true)
    }

    @Test func `a meeting's file reads back as its requests with each provider's attempts`() async throws {
        let folder = FileManager.default.temporaryDirectory.appending(path: "history-\(UUID())")
        defer { try? FileManager.default.removeItem(at: folder) }
        let log = HistoryLog(folder: folder)
        let started = Date(timeIntervalSince1970: 1_800_000_000)
        let question = UUID()
        let recap = UUID()

        try log.append(.meeting(.init(title: "Acme interview", startedAt: started, transcript: folder)), meeting: "new")
        try log.append(
            .request(.init(id: question, request: .question("Why Swift?"), reasons: [], agents: ["claude", "codex"])),
            meeting: "new")
        try log.append(.request(.init(id: recap, request: .recap, reasons: [], agents: ["claude"])), meeting: "new")
        try log.append(.request(.init(id: UUID(), request: .task("Zip my receipts"), reasons: [], agents: ["claude"])), meeting: "new")
        for (agent, outcome) in [("codex", HistoryEvent.Attempt.Outcome.failed), ("claude", .answered)] {
            try log.append(
                .attempt(
                    .init(
                        request: question, agent: agent, options: [:], prompt: "TASK", outcome: outcome, text: "Because",
                        error: outcome == .failed ? "Not signed in" : nil, firstWords: nil, duration: .seconds(2))),
                meeting: "new")
        }
        try log.append(.meeting(.init(title: "Standup", startedAt: started - 86_400, transcript: folder)), meeting: "old")

        let meetings = await log.meetings()

        #expect(meetings.map(\.title) == ["Acme interview", "Standup"])
        let meeting = try #require(meetings.first)
        #expect(meeting.startedAt == started)
        #expect(meeting.requests.map(\.request) == [.question("Why Swift?"), .recap, .task("Zip my receipts")])
        #expect(meeting.requests[0].attempts.map(\.agent) == ["codex", "claude"])
        #expect(meeting.requests[0].attempts[0].error == "Not signed in")
        #expect(meeting.requests[1].attempts.isEmpty)
    }
}

extension HistoryTests {
    @Test func privateHistoryKeepsTimingsWithoutSavingRawInputOrIncompleteReplies() async throws {
        let folder = FileManager.default.temporaryDirectory.appending(path: "history-\(UUID())")
        defer { try? FileManager.default.removeItem(at: folder) }
        let log = HistoryLog(folder: folder)
        let id = UUID()
        let agent = try #require(OverlayConfig.defaults(name: "Demo").agents.first)
        try log.append(.session(.init(agent: agent, primer: "private primer")), meeting: "m", privateMode: true)
        try log.append(.request(.init(id: id, request: .task("private request text"), reasons: [], agents: [agent.id])),
                       meeting: "m", privateMode: true)
        for outcome in [HistoryEvent.Attempt.Outcome.answered, .stopped, .failed] {
            try log.append(.attempt(.init(
                request: id, agent: agent.id, options: ["source": "rules"], prompt: "private prompt", outcome: outcome,
                text: outcome == .answered ? "Email user@example.org" : "partial@example",
                error: "Failed for +1 202-555-0142", firstWords: nil, duration: .seconds(1))), meeting: "m", privateMode: true)
        }
        let stored = try String(contentsOf: log.url(forMeeting: "m"), encoding: .utf8)
        for raw in ["@", "private primer", "private request text", "private prompt", "555-0142"] {
            #expect(!stored.contains(raw))
        }
        let meetings = await log.meetings()
        let entry = try #require(meetings.first?.requests.first)
        #expect(entry.request == .task("Private request"))
        #expect(entry.attempts.map(\.text) == ["Email ••••", "", ""])
        #expect(entry.attempts.first?.seconds == 1)
    }
}
