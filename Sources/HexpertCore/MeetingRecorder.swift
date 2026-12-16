import Foundation

public struct MeetingAudio: Sendable {
    public let source: TranscriptLine.Source
    public let startSample: Int
    public let samples: [Float]

    public init(source: TranscriptLine.Source, startSample: Int, samples: [Float]) {
        self.source = source
        self.startSample = startSample
        self.samples = samples
    }
}

/// Writes the two tracks independently of the speech model, then drains the last utterance on stop.
public actor MeetingRecorder {
    public typealias Input = AsyncThrowingStream<MeetingAudio, any Error>
    public typealias Transcribe = @Sendable (Data) async throws -> String
    public typealias Warning = @Sendable (String) async -> Void

    public nonisolated let recording: MeetingRecording
    private let archive: MeetingArchive
    private let transcript: FileHandle
    private var system: AudioTrack
    private var microphone: AudioTrack
    private var consumed = false

    public init(archive: MeetingArchive, recording: MeetingRecording) throws {
        self.recording = recording
        self.archive = archive
        let folder = archive.directory(recording.id)
        let files = FileManager.default
        try files.createDirectory(at: archive.folder, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
        try files.createDirectory(at: folder, withIntermediateDirectories: false, attributes: [.posixPermissions: 0o700])
        do {
            let url = archive.transcriptURL(recording.id)
            try Data().write(to: url, options: .withoutOverwriting)
            transcript = try FileHandle(forWritingTo: url)
            guard flock(transcript.fileDescriptor, LOCK_EX | LOCK_NB) == 0 else { throw ToolError("Couldn’t lock the new transcript.") }
            system = try AudioTrack(url: archive.audioURL(recording.id, source: .system))
            microphone = try AudioTrack(url: archive.audioURL(recording.id, source: .microphone))
            try archive.save(recording)
        } catch {
            try? files.removeItem(at: folder)
            throw error
        }
    }

    public func record(
        _ input: Input, transcribe: @escaping Transcribe,
        onLine: @escaping @Sendable (TranscriptLine) async -> Void,
        onWarning: @escaping Warning, onCaptureFailure: @escaping Warning
    ) async throws -> MeetingRecording {
        guard !consumed else { throw ToolError("This meeting has already been recorded.") }
        consumed = true
        defer { try? transcript.close() }
        let (chunks, sink) = AsyncStream.makeStream(of: SpeechChunk.self, bufferingPolicy: .bufferingOldest(24))
        async let transcriptionIssue = Self.transcribe(chunks, into: transcript, using: transcribe, onLine: onLine, onWarning: onWarning)
        let speech = LiveSpeech(sink: sink)
        var result = recording
        do {
            for try await packet in input {
                switch packet.source {
                case .system:
                    try system.write(packet, feed: speech.hearSystem)
                case .microphone:
                    try microphone.write(packet, feed: speech.hearMicrophone)
                }
                if let issue = speech.issue, result.issue == nil {
                    result.issue = issue
                    await onWarning(issue)
                }
            }
        } catch {
            result.issue = error.localizedDescription
            await onCaptureFailure(error.localizedDescription)
        }
        speech.finish()
        let end = max(system.count, microphone.count)
        result.endedAt = recording.startedAt.addingTimeInterval(Double(end) / Double(WAV.sampleRate))
        do { try system.finish(at: end) } catch { result.issue = error.localizedDescription }
        do { try microphone.finish(at: end) } catch { result.issue = error.localizedDescription }
        let problem = await transcriptionIssue
        if result.issue == nil { result.issue = problem ?? speech.issue }
        try archive.save(result)
        return result
    }

    @concurrent private static func transcribe(
        _ chunks: AsyncStream<SpeechChunk>, into file: FileHandle, using transcribe: Transcribe,
        onLine: @Sendable (TranscriptLine) async -> Void, onWarning: Warning
    ) async -> String? {
        var previous: [TranscriptLine.Source: TranscriptLine] = [:]
        var issue: String?
        for await chunk in chunks {
            do {
                let text = try await transcribe(WAV.encode(chunk.audio))
                guard let line = chunk.transcript(text, after: previous[chunk.source]) else { continue }
                try file.write(contentsOf: JSONEncoder().encode(line) + Data([0x0A]))
                previous[line.source] = line
                await onLine(line)
            } catch {
                if issue == nil {
                    let message = "The transcript may be incomplete. \(error.localizedDescription)"
                    issue = message
                    await onWarning(message)
                }
            }
        }
        return issue ?? (Task.isCancelled ? "Transcription was interrupted. The transcript may be incomplete." : nil)
    }
}

private final class LiveSpeech {
    private var remote = MeetingSpeech(source: .system)
    private var local = MeetingSpeech(source: .microphone)
    private var echo = SpeakerEcho()
    private let sink: AsyncStream<SpeechChunk>.Continuation
    private(set) var issue: String?

    init(sink: AsyncStream<SpeechChunk>.Continuation) {
        self.sink = sink
    }

    func hearSystem(_ samples: [Float]) {
        echo.observe(samples)
        remote.ingest(samples, emit: enqueue)
    }

    func hearMicrophone(_ samples: [Float]) {
        local.ingest(samples, emit: enqueue)
    }

    func finish() {
        remote.finish(emit: enqueue)
        local.finish(emit: enqueue)
        sink.finish()
    }

    private func enqueue(_ chunk: SpeechChunk) {
        if chunk.source == .microphone && echo.matches(chunk) { return }
        if case .dropped = sink.yield(chunk) { issue = "Transcription fell behind. The transcript is incomplete." }
    }
}

extension AudioTrack {
    mutating func write(_ packet: MeetingAudio, feed: ([Float]) -> Void) throws {
        let gap = packet.startSample - count
        let tolerance = WAV.sampleRate / 8
        if gap > tolerance || count == 0 { try pad(to: packet.startSample, feed: feed) }
        let samples = gap < -tolerance ? Array(packet.samples.dropFirst(-gap)) : packet.samples
        guard !samples.isEmpty else { return }
        try append(samples)
        feed(samples)
    }

    mutating func pad(to end: Int, feed: ([Float]) -> Void = { _ in }) throws {
        while count < end {
            let silence = [Float](repeating: 0, count: min(WAV.sampleRate, end - count))
            try append(silence)
            feed(silence)
        }
    }
}
