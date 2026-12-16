import Foundation

public struct MeetingRecording: Codable, Sendable, Equatable, Identifiable {
    public let id: UUID
    public let title: String
    public let startedAt: Date
    public internal(set) var endedAt: Date?
    public internal(set) var issue: String?

    public init(title: String, startedAt: Date = .now) {
        id = UUID()
        let name = title.trimmingCharacters(in: .whitespacesAndNewlines)
        self.title = name.isEmpty ? "Meeting" : name
        self.startedAt = startedAt
    }

    public var meeting: HexMeeting {
        HexMeeting(id: id.uuidString, title: title, startedAt: startedAt)
    }
}

public struct MeetingArchive: Sendable {
    public static let standard = MeetingArchive(folder: FileManager.default.homeDirectoryForCurrentUser
        .appending(path: "Library/Application Support/Hexpert/meetings"))

    public let folder: URL

    public init(folder: URL) {
        self.folder = folder
    }

    public func directory(_ id: UUID) -> URL {
        folder.appending(path: id.uuidString, directoryHint: .isDirectory)
    }

    public func transcriptURL(_ id: UUID) -> URL {
        directory(id).appending(path: "transcript.rolling.ndjson")
    }

    public func audioURL(_ id: UUID, source: TranscriptLine.Source) -> URL {
        directory(id).appending(path: "\(source.rawValue).wav")
    }

    private func manifest(_ id: UUID) -> URL {
        directory(id).appending(path: "meeting.json")
    }

    func save(_ meeting: MeetingRecording) throws {
        let encoder = JSONEncoder()
        encoder.dateEncodingStrategy = .millisecondsSince1970
        try encoder.encode(meeting).write(to: manifest(meeting.id), options: .atomic)
    }

    public func recording(_ id: UUID) throws -> MeetingRecording {
        let decoder = JSONDecoder()
        decoder.dateDecodingStrategy = .millisecondsSince1970
        let meeting = try decoder.decode(MeetingRecording.self, from: Data(contentsOf: manifest(id)))
        guard meeting.id == id else { throw ToolError("The recording ID doesn’t match its folder.") }
        return meeting
    }

    @concurrent public func recordings() async throws -> [MeetingRecording] {
        guard FileManager.default.fileExists(atPath: folder.path) else { return [] }
        let files = try FileManager.default.contentsOfDirectory(at: folder, includingPropertiesForKeys: nil, options: .skipsHiddenFiles)
        return files.compactMap { UUID(uuidString: $0.lastPathComponent) }
            .compactMap { try? recording($0) }
            .sorted { $0.startedAt > $1.startedAt }
    }

    @concurrent public func transcript(_ id: UUID) async throws -> [TranscriptLine] {
        var transcript = RollingTranscript()
        _ = transcript.update(with: try String(contentsOf: transcriptURL(id), encoding: .utf8))
        return transcript.cleaned
    }

    /// Repairs a recording left open after a crash. A live writer holds the transcript lock.
    @concurrent public func recoverInterrupted() async throws {
        var failure: (any Error)?
        for meeting in try await recordings() where meeting.endedAt == nil {
            do { try recover(meeting.id) } catch { failure = error }
        }
        if let failure { throw failure }
    }

    private func recover(_ id: UUID) throws {
        let transcript = try FileHandle(forWritingTo: transcriptURL(id))
        defer { try? transcript.close() }
        guard flock(transcript.fileDescriptor, LOCK_EX | LOCK_NB) == 0 else { return }
        var meeting = try recording(id)
        guard meeting.endedAt == nil else { return }
        var duration = 0
        for source in [TranscriptLine.Source.system, .microphone] {
            let url = audioURL(id, source: source)
            guard FileManager.default.fileExists(atPath: url.path) else { continue }
            let track = try FileHandle(forWritingTo: url)
            defer { try? track.close() }
            let size = try track.seekToEnd()
            guard size >= 44, size < UInt32.max else { continue }
            let samples = (Int(size) - 44) / 2
            try track.seek(toOffset: 0)
            try track.write(contentsOf: WAV.header(samples: samples))
            duration = max(duration, samples)
        }
        meeting.endedAt = meeting.startedAt.addingTimeInterval(Double(duration) / Double(WAV.sampleRate))
        meeting.issue = "Recording was interrupted. The transcript may be incomplete."
        try save(meeting)
    }
}

struct AudioTrack {
    let file: FileHandle
    private(set) var count = 0
    private var checkpoint = 0

    init(url: URL) throws {
        try WAV.header(samples: 0).write(to: url, options: .withoutOverwriting)
        file = try FileHandle(forWritingTo: url)
        try file.seekToEnd()
    }

    mutating func append(_ samples: [Float]) throws {
        guard count + samples.count <= (Int(UInt32.max) - 44) / 2 else { throw ToolError("The recording reached the WAV file size limit.") }
        try file.write(contentsOf: WAV.pcm(samples))
        count += samples.count
        if count - checkpoint >= WAV.sampleRate {
            try writeHeader()
            checkpoint = count
        }
    }

    mutating func finish(at end: Int) throws {
        defer { try? file.close() }
        try pad(to: end)
        try writeHeader()
        try file.synchronize()
    }

    private func writeHeader() throws {
        try file.seek(toOffset: 0)
        try file.write(contentsOf: WAV.header(samples: count))
        try file.seekToEnd()
    }
}
