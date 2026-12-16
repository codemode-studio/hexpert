import Foundation

/// One line of the live meeting transcript.
public struct TranscriptLine: Sendable, Hashable, Codable {
    public enum Source: String, Sendable, Codable {
        /// This Mac's microphone: the user.
        case microphone
        /// Everything the Mac plays: everyone else on the call.
        case system
    }

    public struct Key: Sendable, Hashable {
        public let source: Source
        public let startMs: Int
    }

    public let source: Source
    public let startMs: Int
    public let endMs: Int
    public let text: String

    public var key: Key { Key(source: source, startMs: startMs) }

    public init(source: Source, startMs: Int, endMs: Int, text: String) {
        self.source = source
        self.startMs = startMs
        self.endMs = endMs
        self.text = text
    }

    enum CodingKeys: String, CodingKey {
        case source, text
        case startMs = "start_ms"
        case endMs = "end_ms"
    }
}

/// Hex rewrites the whole rolling file as it transcribes, so each read replaces the previous snapshot.
public struct RollingTranscript: Sendable {
    public private(set) var lines: [TranscriptLine] = []

    public init() {}

    public mutating func append(_ line: TranscriptLine) {
        if let later = lines.lastIndex(where: { $0.startMs <= line.startMs }) {
            lines.insert(line, at: later + 1)
        } else {
            lines.insert(line, at: 0)
        }
    }

    /// Takes the file's current contents and returns the lines that are new or whose text changed.
    public mutating func update(with contents: String) -> [TranscriptLine] {
        let decoder = JSONDecoder()
        let parsed = contents.split(whereSeparator: \.isNewline).compactMap { line in
            // The first line is a `covered_ms` header, which has no source and fails to decode.
            try? decoder.decode(TranscriptLine.self, from: Data(line.utf8))
        }
        let previous = Dictionary(lines.map { ($0.key, $0.text) }, uniquingKeysWith: { _, last in last })
        lines = parsed.sorted { ($0.startMs, $0.source.rawValue) < ($1.startMs, $1.source.rawValue) }
        return lines.filter { previous[$0.key] != $0.text }
    }

    /// Lines with recognizer noise removed: blanks and the same text repeated back to back, which Whisper
    /// produces from near-silence ("I'm so pretty soft." ten times on a quiet microphone).
    public var cleaned: [TranscriptLine] {
        var result: [TranscriptLine] = []
        var lastText: [TranscriptLine.Source: String] = [:]
        for line in lines {
            let text = line.text.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !text.isEmpty, lastText[line.source] != text else { continue }
            lastText[line.source] = text
            result.append(line)
        }
        return result
    }
}

extension TranscriptLine {
    public var speaker: String {
        switch source {
        case .microphone: "You"
        case .system: "Them"
        }
    }

    public var formatted: String {
        let seconds = startMs / 1000
        return String(format: "[%02d:%02d] %@: %@", seconds / 60, seconds % 60, speaker, text)
    }
}
