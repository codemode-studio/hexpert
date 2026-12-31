import Foundation

/// Splits what the user says during a recording into phrases, each placed on the recording's clock.
package struct Narration {
    package struct Phrase: Sendable {
        fileprivate let chunk: SpeechChunk
        fileprivate let origin: Int
        package var audio: [Float] { chunk.audio }
    }

    private static let samplesPerMs = WAV.sampleRate / 1_000
    private var speech = MeetingSpeech(source: .microphone)
    private var received = 0
    private var origin: Int?

    package init() {}

    package var hasAudio: Bool { received > 0 }

    /// Takes the samples that arrived by `ms`, filling in for a microphone that was away.
    package mutating func hear(_ samples: [Float], at ms: Int, emit: (Phrase) -> Void) {
        guard !samples.isEmpty else { return }
        let start = min(origin ?? .max, ms - (received + samples.count) / Self.samplesPerMs)
        origin = start
        let missing = (ms - start) * Self.samplesPerMs - received - samples.count
        let audio = missing > WAV.sampleRate / 2 ? [Float](repeating: 0, count: missing) + samples : samples
        received += audio.count
        speech.ingest(audio) { emit(Phrase(chunk: $0, origin: start)) }
    }

    package mutating func finish(emit: (Phrase) -> Void) {
        guard let origin else { return }
        speech.finish { emit(Phrase(chunk: $0, origin: origin)) }
    }

    /// Joins transcribed phrases, dropping words two of them share.
    package struct Transcript {
        private var previous: TranscriptLine?

        package init() {}

        package mutating func add(_ text: String, for phrase: Phrase) -> [TranscriptLine] {
            guard let line = phrase.chunk.transcript(text, after: previous) else { return [] }
            previous = line
            return AnnotationNote.sentences(in: TranscriptLine(
                source: line.source, startMs: line.startMs + phrase.origin, endMs: line.endMs + phrase.origin, text: line.text))
        }
    }
}
