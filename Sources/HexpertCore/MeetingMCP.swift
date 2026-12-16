import Foundation

public enum MeetingCommand: Codable, Sendable, Equatable {
    case status
    case record(title: String, fromAssistant: Bool? = nil, requestID: String? = nil)
    case stop(id: UUID?, fromAssistant: Bool? = nil, requestID: String? = nil)

    static func path(_ store: ConfigStore) -> String {
        store.url.deletingLastPathComponent().appending(path: "meeting.sock").path
    }
}

/// The desktop app owns the devices and confirmation UI, including for requests from a CLI or MCP client.
public final class MeetingListener: Sendable {
    private let listener: LocalListener

    public init(store: ConfigStore, handle: @escaping @Sendable (MeetingCommand) async throws -> JSONValue) throws {
        let folder = store.url.deletingLastPathComponent()
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        listener = try LocalListener(path: MeetingCommand.path(store)) { line in
            try await handle(JSONDecoder().decode(MeetingCommand.self, from: line))
        }
    }

    public func stop() { listener.stop() }
}

public struct MeetingMCP: MCPStdioServer {
    public enum Access: Sendable { case controls, transcripts, all }

    public let version: String
    private let store: ConfigStore
    private let archive: MeetingArchive
    private let access: Access

    public init(store: ConfigStore, version: String, access: Access, archive: MeetingArchive = .standard) {
        self.store = store
        self.version = version
        self.access = access
        self.archive = archive
    }

    public var name: String { access == .transcripts ? "hex" : "hexpert-meetings" }
    public var title: String { "Hexpert Meetings" }
    public var instructions: String {
        access == .transcripts ? "Read local meeting transcripts when needed to answer a question." :
            "Only request a recording when the user asks. Hexpert confirms recording changes in its overlay."
    }

    public static let controlTools = Tool.allCases.filter(\.controlsRecording).map(\.rawValue)

    private enum Tool: String, CaseIterable {
        case status = "meeting_status"
        case record = "record_meeting"
        case stop = "stop_meeting"
        case list = "list_meetings"
        case transcript = "get_transcript"
        case search = "search_transcripts"

        var controlsRecording: Bool { self == .status || self == .record || self == .stop }

        var definition: JSONValue {
            let description: String
            var properties: [String: JSONValue] = [:]
            var required: [JSONValue] = []
            let id: JSONValue = ["type": "string", "description": "The meeting UUID."]
            switch self {
            case .status:
                description = "Check the current meeting and recording state."
            case .record:
                description = "Ask to record the microphone and system audio in Hexpert. Wait for the user to approve."
                properties["title"] = ["type": "string", "maxLength": 200]
            case .stop:
                description = "Ask to stop the current Hexpert recording. Pass its ID to avoid stopping a different meeting."
                properties["id"] = id
            case .list:
                description = "List the 50 most recent meetings recorded in Hexpert, newest first."
            case .transcript:
                description = "Read the time-stamped transcript of a meeting recorded in Hexpert."
                properties["id"] = id
                required = ["id"]
            case .search:
                description = "Find up to 30 lines containing the given text in local meeting transcripts."
                properties["query"] = ["type": "string", "minLength": 1]
                required = ["query"]
            }
            return [
                "name": .string(rawValue), "description": .string(description),
                "inputSchema": ["type": "object", "properties": .object(properties), "required": .array(required), "additionalProperties": false],
            ]
        }
    }

    private func allows(_ tool: Tool) -> Bool {
        tool.controlsRecording ? access != .transcripts : access != .controls
    }

    public var tools: [JSONValue] {
        guard let config = try? store.load(), config.meetingsEnabled else { return [] }
        return Tool.allCases.filter { allows($0) && ($0.controlsRecording || config.searchMeetings) }.map(\.definition)
    }

    public func call(_ name: String, arguments: JSONValue) async throws -> JSONValue? {
        guard let tool = Tool(rawValue: name) else { return nil }
        return try await run(tool, arguments: arguments, fromAssistant: access == .controls ? true : nil)
    }

    private func run(_ tool: Tool, arguments: JSONValue, fromAssistant: Bool? = nil) async throws -> JSONValue? {
        guard allows(tool) else { return nil }
        let config = try store.load()
        guard config.meetingsEnabled else { throw ToolError("Meetings are off in Settings.") }
        guard tool.controlsRecording || config.searchMeetings else { throw ToolError("Meeting search is off in Settings.") }
        let id = arguments["id"]?.stringValue.flatMap(UUID.init(uuidString:))
        if arguments["id"] != nil && id == nil { throw ToolError("Pass a meeting UUID.") }
        let command: MeetingCommand
        switch tool {
        case .status:
            command = .status
        case .record:
            let title = arguments["title"]?.stringValue ?? ""
            guard title.count <= 200, arguments["title"] == nil || arguments["title"]?.stringValue != nil else {
                throw ToolError("Pass a title of up to 200 characters.")
            }
            command = .record(title: title, fromAssistant: fromAssistant, requestID: arguments["request"]?.stringValue)
        case .stop:
            command = .stop(id: id, fromAssistant: fromAssistant, requestID: arguments["request"]?.stringValue)
        case .list:
            return .array(try await archive.recordings().prefix(50).map(\.summary))
        case .transcript:
            guard let id else { throw ToolError("Pass a meeting UUID.") }
            return .string(try await archive.transcript(id).map(\.formatted).joined(separator: "\n"))
        case .search:
            guard let query = arguments["query"]?.stringValue?.trimmingCharacters(in: .whitespacesAndNewlines),
                !query.isEmpty else { throw ToolError("Pass text to search for.") }
            var matches: [JSONValue] = []
            for meeting in try await archive.recordings() {
                guard let lines = try? await archive.transcript(meeting.id) else { continue }
                for line in lines where line.text.localizedCaseInsensitiveContains(query) {
                    matches.append(["id": .string(meeting.id.uuidString), "title": .string(meeting.title), "line": .string(line.formatted)])
                    if matches.count == 30 { return .array(matches) }
                }
            }
            return .array(matches)
        }
        return try await LocalListener.request(command, at: MeetingCommand.path(store))
    }

    public func runCLI(_ arguments: [String]) async throws -> JSONValue {
        let values = Array(arguments.dropFirst())
        let tool: Tool
        var input: JSONValue = [:]
        switch (arguments.first, values.count) {
        case ("status", 0): tool = .status
        case ("record", 0): tool = .record
        case ("record", 2) where values[0] == "--title":
            tool = .record
            input = ["title": .string(values[1])]
        case ("stop", 0): tool = .stop
        case ("stop", 2) where values[0] == "--id":
            tool = .stop
            input = ["id": .string(values[1])]
        case ("list", 0): tool = .list
        case ("transcript", 1):
            tool = .transcript
            input = ["id": .string(values[0])]
        case ("search", 1):
            tool = .search
            input = ["query": .string(values[0])]
        default:
            throw ToolError("Usage: Hexpert meetings status | record [--title NAME] | stop [--id UUID] | list | transcript UUID | search TEXT")
        }
        guard let result = try await run(tool, arguments: input) else { throw ToolError("Unavailable command.") }
        return result
    }
}

extension MeetingRecording {
    public var summary: JSONValue {
        [
            "id": .string(id.uuidString), "title": .string(title), "startedAt": .string(startedAt.ISO8601Format()),
            "endedAt": endedAt.map { .string($0.ISO8601Format()) } ?? .null, "issue": issue.map(JSONValue.string) ?? .null,
        ]
    }
}
