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

extension HistoryTests {
    @Test func `a new session gets earlier work back without private requests, until the user erases it`() async throws {
        let folder = FileManager.default.temporaryDirectory.appending(path: "history-\(UUID())")
        defer { try? FileManager.default.removeItem(at: folder) }
        let log = HistoryLog(folder: folder)
        let monday = Date(timeIntervalSince1970: 1_800_000_000)
        func ask(_ text: String, _ outcome: HistoryEvent.Attempt.Outcome?, _ reply: String = "", agent: String = "codex", prompt: String = "PROMPT", at date: Date, privately: Bool = false) throws {
            let id = UUID()
            let day = HistoryLog.assistantID(for: date)
            try log.append(.request(.init(id: id, request: .task(text), reasons: [], agents: [agent])), meeting: day, at: date, privateMode: privately)
            guard let outcome else { return }
            try log.append(
                .attempt(.init(
                    request: id, agent: agent, options: [:], prompt: prompt, outcome: outcome, text: reply, error: nil,
                    firstWords: nil, duration: .seconds(1))),
                meeting: day, at: date, privateMode: privately)
        }
        try ask("The bike is a Silver Comet with a blue frame", .answered, "Noted.", at: monday)
        try ask("Order 12 bagels for Tuesday", .answered, "Drafted the order.", at: monday + 60)
        try ask("Text my landlord", .answered, "Sent it to them", at: monday + 90, privately: true)
        try ask("Actually make the frame green", .answered, "Green it is.", at: monday + 86_400)
        try ask("Which city should I book?", .abstained, "Boston or Austin?", at: monday + 86_460)
        try ask("Run the tests", .stopped, at: monday + 86_520)
        try ask("Open Mail", .answered, "Opened Mail.", agent: "local", at: monday + 86_580)
        try ask("Rename the file", nil, at: monday + 86_640)
        try log.append(.request(.init(id: UUID(), request: .task("From a meeting"), reasons: [], agents: ["codex"])), meeting: "standup", at: monday)

        let requests = await log.assistantRequests(limit: 100)
        let section = try #require(EarlierWork.section(name: "Sam", requests: requests))
        let expected = [
            "“The bike is a Silver Comet with a blue frame”\n  You replied: Noted.", "12 bagels for Tuesday",
            "“Actually make the frame green”", "You asked: Boston or Austin?", "“Run the tests”\n  Stopped or replaced before it finished.",
            "“Rename the file”\n  No result was recorded.",
        ]
        let positions = try expected.map { try #require(section.range(of: $0)?.lowerBound, "\($0)") }
        #expect(positions == positions.sorted())
        for hidden in ["Private request", "landlord", "Sent it", "PROMPT", "From a meeting", "Open Mail"] { #expect(!section.contains(hidden)) }

        #expect(EarlierWork.shared(requests).map(\.request) == [
            .task("The bike is a Silver Comet with a blue frame"), .task("Order 12 bagels for Tuesday"), .task("Actually make the frame green"),
            .task("Which city should I book?"), .task("Run the tests"), .task("Rename the file"),
        ])

        func saved() throws -> String {
            try FileManager.default.contentsOfDirectory(at: folder, includingPropertiesForKeys: nil)
                .map { try String(contentsOf: $0, encoding: .utf8) }.joined()
        }
        try ask("What's left?", .answered, "The bagels.", prompt: "Still working on: “Order 12 bagels for Tuesday”", at: monday + 86_700)
        let future = folder.appending(path: "\(HistoryLog.assistantID(for: monday)).jsonl")
        try (String(contentsOf: future, encoding: .utf8) + "{\"type\":\"from a newer version\"}\n").write(to: future, atomically: true, encoding: .utf8)
        let bagels = try #require(requests.first { $0.request == .task("Order 12 bagels for Tuesday") }).id
        #expect(try log.eraseAssistantRequests { $0 == bagels } == [bagels])
        #expect(try !saved().contains("12 bagels") && !saved().contains("Drafted the order"))
        #expect(try saved().contains("from a newer version"))
        #expect(await log.assistantRequests(limit: 100).map(\.id) == requests.map(\.id).filter { $0 != bagels } + [log.assistantRequests(limit: 1)[0].id])

        try ask("Austin", .answered, "Booked.", prompt: "You asked: “Boston or Austin?”\nTheir answer: Austin", at: monday + 86_760)
        let city = try #require(requests.first { $0.request == .task("Which city should I book?") }).id
        _ = try log.eraseAssistantRequests { $0 == city }
        #expect(try !saved().contains("Boston or Austin"))

        let running = try #require(await log.assistantRequests(limit: 1).first).id
        _ = try log.eraseAssistantRequests { $0 != running }
        #expect(await log.assistantRequests(limit: 100).map(\.id) == [running])
        _ = try log.eraseAssistantRequests { _ in true }
        #expect(await log.meetings().flatMap(\.requests).map(\.request) == [.task("From a meeting")])
    }

    @Test func `having to say send it again is counted, only right after a reply left something unsent`() {
        func entry(_ asked: String, _ reply: String, minutesAgo: Double) -> MeetingHistory.Entry {
            let id = UUID()
            return .init(id: id, at: .now - minutesAgo * 60, request: .task(asked), attempts: [.init(
                request: id, agent: "codex", options: [:], prompt: "", outcome: .answered, text: reply, error: nil, firstWords: nil,
                duration: .seconds(1))])
        }
        let before = [
            entry("Write a reply to Ana", "Drafted the reply and left it **unsent**.", minutesAgo: 90),
            entry("Send it.", "Sent.", minutesAgo: 89), entry("Tell Ana I'm late", "Sent.", minutesAgo: 60),
        ]
        let again = before + [entry("And write one about the restart", "It's in the box, unsent.", minutesAgo: 1)]
        func count(_ text: String, _ requests: [MeetingHistory.Entry], since start: Date? = nil) -> Int {
            Prompts.sendReminders(text, after: requests, since: start)
        }
        for text in ["Send it.", "Yeah, just send it", "Pode mandar"] { #expect(count(text, again) == 2, "\(text)") }
        for text in [
            "Don't send it yet, make it shorter", "Não manda ainda", "Tell me if the tone is right", "Tell Ana I'm late", "Make it shorter",
            "Send it to me first, let me see", "Wait, send it later",
        ] { #expect(count(text, again) == 0, "\(text)") }
        #expect(count("Send it.", before) == 0)
        #expect(count("Send it.", [entry("Write a reply to Ana", "Left it unsent.", minutesAgo: 30)]) == 0)
        #expect(count("Send it.", again, since: .now - 600) == 1)

        // Asking for a draft and then sending it is a review, not a correction.
        let reviewed = [
            entry("Draft an email to Mia", "Drafted it, unsent.", minutesAgo: 90), entry("Send it.", "Sent.", minutesAgo: 89),
            entry("Draft one to Ana too", "Drafted it, unsent.", minutesAgo: 1),
        ]
        #expect(count("Send it.", reviewed) == 0)
    }

    @Test func `a long day keeps recent replies and older requests within the budget`() throws {
        let start = Date(timeIntervalSince1970: 1_800_000_000)
        let requests = (0..<400).map { index in
            let id = UUID()
            return MeetingHistory.Entry(
                id: id, at: start + Double(index) * 60, request: .task("Request number \(index) with some detail about the work"),
                attempts: [.init(
                    request: id, agent: "codex", options: [:], prompt: "", outcome: .answered, text: "Reply \(index). " + String(repeating: "Done. ", count: 30),
                    error: nil, firstWords: nil, duration: .seconds(1))])
        }
        let section = try #require(EarlierWork.section(name: "Sam", requests: requests))
        #expect(section.count < 26_000)
        #expect(section.contains("Reply 399."))
        let oldest = try #require(requests.indices.first { section.contains("Request number \($0) ") })
        #expect((200..<330).contains(oldest))
        #expect(!section.contains("Reply \(oldest)."))
    }
}
