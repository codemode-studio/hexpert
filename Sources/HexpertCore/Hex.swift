import Foundation

public struct HexMeeting: Sendable, Equatable {
    public let id: String
    public let title: String
    public let startedAt: Date
}

/// Reads Hex's meetings: which one is recording, through the `hex` CLI, and its live transcript file.
public struct Hex: Sendable {
    public let executable: String

    public init(executable: String) {
        self.executable = executable
    }

    public static let meetingsFolder = FileManager.default.homeDirectoryForCurrentUser
        .appending(path: "Library/Application Support/hex/meetings")

    public func transcriptURL(for meeting: HexMeeting) -> URL {
        Self.meetingsFolder.appending(path: meeting.id).appending(path: "transcript.rolling.ndjson")
    }

    public var mcpServer: MCPServer {
        MCPServer(name: "hex", command: executable, args: ["mcp"])
    }

    /// The meeting Hex is recording now, if any.
    @concurrent public func recordingMeeting() async throws -> HexMeeting? {
        try Self.recordingMeeting(fromListJSON: run(["meetings", "list", "--json", "--limit", "1"]))
    }

    /// The Hex settings Hexpert relies on: meetings on, a calendar reminder before each call, and
    /// recording that stops when the call ends.
    public static let meetingSettings: [String: JSONValue] = [
        "meetings.enabled": true,
        "meetings.calendar.remind": true,
        "meetings.calendar.lead_minutes": "1",
        "meetings.stop_when_call_ends": true,
    ]

    @concurrent public func hasMeetingSettings() async throws -> Bool {
        try Self.hasMeetingSettings(fromGetJSON: run(["settings", "get", "meetings", "--json"]))
    }

    @concurrent public func applyMeetingSettings() async throws {
        _ = try run(["settings", "apply", "-"], input: JSONValue.object(Self.meetingSettings).encoded())
    }

    static func hasMeetingSettings(fromGetJSON data: Data) throws -> Bool {
        let settings = try JSONValue.decode(data)["settings"]?.arrayValue ?? []
        let current = Dictionary(settings.compactMap { setting in setting["key"]?.stringValue.map { ($0, setting["value"]) } }) { a, _ in a }
        return meetingSettings.allSatisfy { current[$0.key] == $0.value }
    }

    private func run(_ arguments: [String], input: Data? = nil) throws -> Data {
        let process = Process()
        process.executableURL = URL(fileURLWithPath: executable)
        process.arguments = arguments
        let stdout = Pipe()
        let stderr = Pipe()
        let stdin = Pipe()
        process.standardOutput = stdout
        process.standardError = stderr
        if input != nil { process.standardInput = stdin } else { process.standardInput = FileHandle.nullDevice }
        try process.run()
        if let input {
            stdin.fileHandleForWriting.write(input)
            try stdin.fileHandleForWriting.close()
        }
        let data = stdout.fileHandleForReading.readDataToEndOfFile()
        let message = String(decoding: stderr.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
        process.waitUntilExit()
        guard process.terminationStatus == 0 else {
            throw HexError(message: message.trimmingCharacters(in: .whitespacesAndNewlines))
        }
        return data
    }

    static func recordingMeeting(fromListJSON data: Data) throws -> HexMeeting? {
        let list = try JSONValue.decode(data)
        guard let meeting = list["meetings"]?.arrayValue?.first, meeting["in_progress"]?.boolValue == true,
            let id = meeting["id"]?.stringValue
        else { return nil }
        let started = meeting["timestamp_ms"].flatMap { if case .number(let ms) = $0 { ms } else { nil } }
        return HexMeeting(
            id: id, title: meeting["title"]?.stringValue ?? "Meeting",
            startedAt: started.map { Date(timeIntervalSince1970: $0 / 1000) } ?? .now)
    }
}

public struct HexError: LocalizedError {
    public let message: String

    public var errorDescription: String? { message.isEmpty ? "Hex didn't answer." : message }
}

public enum ShellEnvironment {
    static let apiKeys = ["ANTHROPIC_API_KEY", "OPENAI_API_KEY", "XAI_API_KEY", "GEMINI_API_KEY", "GOOGLE_API_KEY"]

    /// The environment for agent processes. An app opened from Finder gets a bare PATH, so this takes the one
    /// the user's interactive login shell builds (where tools like mise add agent CLIs). Provider API keys are
    /// removed so each agent runs on the user's subscription login instead of billing an API key.
    @concurrent public static func forAgents() async -> [String: String] {
        var environment = ProcessInfo.processInfo.environment
        if let path = loginShellPath(shell: environment["SHELL"] ?? "/bin/zsh") { environment["PATH"] = path }
        for key in apiKeys { environment[key] = nil }
        return environment
    }

    private static func loginShellPath(shell: String) -> String? {
        let marker = "__HEXPERT_PATH__"
        let process = Process()
        process.executableURL = URL(fileURLWithPath: shell)
        process.arguments = ["-ilc", "printf '\(marker)%s\(marker)' \"$PATH\""]
        let stdout = Pipe()
        process.standardOutput = stdout
        process.standardError = FileHandle.nullDevice
        process.standardInput = FileHandle.nullDevice
        guard (try? process.run()) != nil else { return nil }
        let data = stdout.fileHandleForReading.readDataToEndOfFile()
        process.waitUntilExit()
        let parts = String(decoding: data, as: UTF8.self).components(separatedBy: marker)
        return parts.count >= 3 && !parts[1].isEmpty ? parts[1] : nil
    }
}
