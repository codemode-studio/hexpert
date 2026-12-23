import Foundation

/// Every request and every provider's attempt at it, appended one JSON object per line to a file per meeting.
public struct HistoryLog: Sendable {
    public let folder: URL

    public init(folder: URL) {
        self.folder = folder
    }

    public func url(forMeeting id: String) -> URL {
        folder.appending(path: "\(id).jsonl")
    }

    public func append(_ event: HistoryEvent, meeting: String, at date: Date = .now, privateMode: Bool = false) throws {
        let encoder = JSONEncoder()
        encoder.dateEncodingStrategy = .iso8601
        encoder.outputFormatting = [.withoutEscapingSlashes]
        var line = try encoder.encode(Line(at: date, event: privateMode ? event.masked : event))
        line.append(0x0A)

        let url = url(forMeeting: meeting)
        if !FileManager.default.fileExists(atPath: url.path) {
            try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
            try Data().write(to: url)
        }
        let handle = try FileHandle(forWritingTo: url)
        defer { try? handle.close() }
        try handle.seekToEnd()
        try handle.write(contentsOf: line)
    }

    /// Every meeting with a history file, newest first.
    @concurrent public func meetings() async -> [MeetingHistory] {
        let files = (try? FileManager.default.contentsOfDirectory(at: folder, includingPropertiesForKeys: nil)) ?? []
        return files.filter { $0.pathExtension == "jsonl" }.compactMap(Self.meeting(at:)).sorted { $0.startedAt > $1.startedAt }
    }

    /// The day's file for assistant requests.
    package static func assistantID(for date: Date) -> String {
        "\(assistantPrefix)\(date.formatted(.iso8601.year().month().day()))"
    }

    private static let assistantPrefix = "assistant-"

    /// The assistant's latest requests, oldest first, without those made in Private Mode.
    @concurrent package func assistantRequests(limit: Int) async -> [MeetingHistory.Entry] {
        var entries: [MeetingHistory.Entry] = []
        for file in ((try? assistantFiles()) ?? []).reversed() where entries.count < limit {
            guard let day = Self.meeting(at: file) else { continue }
            entries.insert(contentsOf: day.requests.filter { $0.request != .task(HistoryEvent.privateRequest) }, at: 0)
        }
        return entries.suffix(limit)
    }

    /// Deletes assistant requests with their replies, and saved prompts that quote one. Returns what it deleted.
    package func eraseAssistantRequests(where erases: (UUID) -> Bool) throws -> Set<UUID> {
        let encoder = JSONEncoder()
        encoder.dateEncodingStrategy = .iso8601
        encoder.outputFormatting = [.withoutEscapingSlashes]
        let decoder = JSONDecoder()
        decoder.dateDecodingStrategy = .iso8601
        var erased: Set<UUID> = []
        var quotes: [String] = []
        for file in try assistantFiles() {
            var changed = false
            var hasRequests = false
            var kept = Data()
            for raw in try Data(contentsOf: file).split(separator: 0x0A) {
                var saved = Data(raw)
                if let line = try? decoder.decode(Line.self, from: raw) {
                    switch line.event {
                    case .request(let asked) where erases(asked.id):
                        erased.insert(asked.id)
                        asked.text.map { quotes.append($0) }
                        changed = true
                        continue
                    case .request:
                        hasRequests = true
                    case .attempt(let attempt) where erased.contains(attempt.request):
                        if attempt.outcome == .abstained { quotes.append("You asked: “\(attempt.text)”") }
                        changed = true
                        continue
                    case .attempt(var attempt) where quotes.contains(where: { attempt.prompt.contains($0) }):
                        attempt.prompt = ""
                        saved = try encoder.encode(Line(at: line.at, event: .attempt(attempt)))
                        changed = true
                    default:
                        break
                    }
                }
                kept.append(saved)
                kept.append(0x0A)
            }
            guard changed else { continue }
            if hasRequests { try kept.write(to: file, options: .atomic) } else { try FileManager.default.removeItem(at: file) }
        }
        return erased
    }

    /// Oldest first.
    private func assistantFiles() throws -> [URL] {
        guard FileManager.default.fileExists(atPath: folder.path) else { return [] }
        return try FileManager.default.contentsOfDirectory(at: folder, includingPropertiesForKeys: nil)
            .filter { $0.pathExtension == "jsonl" && $0.lastPathComponent.hasPrefix(Self.assistantPrefix) }
            .sorted { $0.lastPathComponent < $1.lastPathComponent }
    }

    private static func meeting(at url: URL) -> MeetingHistory? {
        guard let data = try? Data(contentsOf: url) else { return nil }
        let decoder = JSONDecoder()
        decoder.dateDecodingStrategy = .iso8601
        let lines = data.split(separator: 0x0A).compactMap { try? decoder.decode(Line.self, from: $0) }
        guard let first = lines.first else { return nil }

        var meeting = MeetingHistory(id: url.deletingPathExtension().lastPathComponent, title: "Meeting", startedAt: first.at)
        for line in lines {
            switch line.event {
            case .meeting(let started):
                meeting.title = started.title
                meeting.startedAt = started.startedAt
            case .session:
                break
            case .request(let asked):
                guard let request = asked.request else { continue }
                meeting.requests.append(.init(id: asked.id, at: line.at, request: request))
            case .attempt(let attempt):
                meeting.requests.lastIndex { $0.id == attempt.request }.map { meeting.requests[$0].attempts.append(attempt) }
            }
        }
        return meeting
    }

    private struct Line: Codable {
        let at: Date
        let event: HistoryEvent

        init(at: Date, event: HistoryEvent) {
            self.at = at
            self.event = event
        }

        init(from decoder: any Decoder) throws {
            at = try decoder.container(keyedBy: CodingKeys.self).decode(Date.self, forKey: .at)
            event = try HistoryEvent(from: decoder)
        }

        func encode(to encoder: any Encoder) throws {
            var container = encoder.container(keyedBy: CodingKeys.self)
            try container.encode(at, forKey: .at)
            try event.encode(to: encoder)
        }

        enum CodingKeys: CodingKey { case at }
    }
}

/// A meeting's requests and every provider's attempt at each, read back from its history file.
public struct MeetingHistory: Identifiable, Sendable {
    public let id: String
    public var title: String
    public var startedAt: Date
    public var requests: [Entry] = []

    public struct Entry: Identifiable, Sendable {
        public let id: UUID
        public let at: Date
        public let request: Request
        public var attempts: [HistoryEvent.Attempt] = []

        /// The answer, or how the last attempt ended without one.
        package var result: HistoryEvent.Attempt? { attempts.last { $0.outcome == .answered } ?? attempts.last }
    }
}

public enum HistoryEvent: Sendable, Codable {
    case meeting(Meeting)
    /// A provider started for the meeting and read its primer.
    case session(Session)
    case request(Asked)
    case attempt(Attempt)

    package static let privateRequest = "Private request"

    public struct Meeting: Sendable, Codable {
        public fileprivate(set) var title: String
        public let startedAt: Date
        public fileprivate(set) var transcript: String

        public init(title: String, startedAt: Date, transcript: URL) {
            self.title = title
            self.startedAt = startedAt
            self.transcript = transcript.path
        }

        /// A day of assistant requests, which has no transcript.
        public init(title: String, startedAt: Date) {
            self.title = title
            self.startedAt = startedAt
            self.transcript = ""
        }
    }

    public struct Session: Sendable, Codable {
        public let agent: String
        public fileprivate(set) var command: String
        public fileprivate(set) var primer: String

        public init(agent: AgentSpec, primer: String) {
            self.agent = agent.id
            self.command = agent.commandLine
            self.primer = primer
        }
    }

    public struct Asked: Sendable, Codable {
        public let id: UUID
        public let kind: String
        public fileprivate(set) var text: String?
        /// Why the question detector fired, when the request came from the transcript.
        public fileprivate(set) var reasons: [String]?
        public let agents: [String]

        public init(id: UUID, request: Request, reasons: [String], agents: [String]) {
            self.id = id
            (kind, text) =
                switch request {
                case .question(let text): ("question", text)
                case .suggest: ("suggest", nil)
                case .followUps: ("followUps", nil)
                case .recap: ("recap", nil)
                case .custom(let text): ("custom", text)
                case .task(let text): ("task", text)
                }
            self.reasons = reasons.isEmpty ? nil : reasons
            self.agents = agents
        }

        public var request: Request? {
            switch (kind, text) {
            case ("question", let text?): .question(text)
            case ("suggest", _): .suggest
            case ("followUps", _): .followUps
            case ("recap", _): .recap
            case ("custom", let text?): .custom(text)
            case ("task", let text?): .task(text)
            default: nil
            }
        }
    }

    public struct Attempt: Sendable, Codable {
        public struct Speech: Sendable, Codable {
            public let model: String
            public let language: String
            public let microphoneStartSeconds: Double
            public let releaseToTextSeconds: Double
            public let reusedPreview: Bool

            package init(model: String, language: String, microphoneStart: Duration, releaseToText: Duration, reusedPreview: Bool) {
                self.model = model
                self.language = language
                self.microphoneStartSeconds = microphoneStart.seconds
                self.releaseToTextSeconds = releaseToText.seconds
                self.reusedPreview = reusedPreview
            }
        }

        public enum Outcome: String, Sendable, Codable {
            case answered
            case abstained
            case failed
            /// A newer request or the end of the meeting cut it off.
            case stopped
        }

        public let request: UUID
        public let agent: String
        public fileprivate(set) var options: [String: String]
        public fileprivate(set) var prompt: String
        public let outcome: Outcome
        public fileprivate(set) var text: String
        public fileprivate(set) var error: String?
        public let speech: Speech?
        public let firstActivitySeconds: Double?
        public let firstWordsSeconds: Double?
        public let seconds: Double

        public init(
            request: UUID, agent: String, options: [String: String], prompt: String, outcome: Outcome, text: String,
            error: String?, firstWords: Duration?, duration: Duration, speech: Speech? = nil, firstActivity: Duration? = nil
        ) {
            self.request = request
            self.agent = agent
            self.options = options
            self.prompt = prompt
            self.outcome = outcome
            self.text = text
            self.error = error
            self.speech = speech
            self.firstActivitySeconds = firstActivity?.seconds
            self.firstWordsSeconds = firstWords.map(\.seconds)
            self.seconds = duration.seconds
        }
    }

    fileprivate var masked: Self {
        switch self {
        case .meeting(var meeting):
            meeting.title = PrivateText(meeting.title).masked
            meeting.transcript = ""
            return .meeting(meeting)
        case .session(var session):
            session.command = ""
            session.primer = ""
            return .session(session)
        case .request(var request):
            request.text = request.text.map { _ in Self.privateRequest }
            request.reasons = nil
            return .request(request)
        case .attempt(var attempt):
            attempt.prompt = ""
            attempt.text = attempt.outcome == .answered ? PrivateText(attempt.text).masked : ""
            attempt.error = attempt.error.map { PrivateText($0).masked }
            attempt.options = attempt.options.mapValues { PrivateText($0).masked }
            return .attempt(attempt)
        }
    }

    public func encode(to encoder: any Encoder) throws {
        var container = encoder.container(keyedBy: CodingKeys.self)
        switch self {
        case .meeting(let meeting):
            try container.encode("meeting", forKey: .type)
            try meeting.encode(to: encoder)
        case .session(let session):
            try container.encode("session", forKey: .type)
            try session.encode(to: encoder)
        case .request(let asked):
            try container.encode("request", forKey: .type)
            try asked.encode(to: encoder)
        case .attempt(let attempt):
            try container.encode("attempt", forKey: .type)
            try attempt.encode(to: encoder)
        }
    }

    public init(from decoder: any Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        let type = try container.decode(String.self, forKey: .type)
        switch type {
        case "meeting": self = .meeting(try Meeting(from: decoder))
        case "session": self = .session(try Session(from: decoder))
        case "request": self = .request(try Asked(from: decoder))
        case "attempt": self = .attempt(try Attempt(from: decoder))
        default:
            throw DecodingError.dataCorruptedError(forKey: .type, in: container, debugDescription: "Unknown event \(type)")
        }
    }

    private enum CodingKeys: CodingKey { case type }
}

extension Duration {
    fileprivate var seconds: Double {
        Double(components.seconds) + Double(components.attoseconds) / 1e18
    }
}
