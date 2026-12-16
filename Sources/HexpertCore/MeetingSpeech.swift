import Foundation

struct SpeechChunk: Sendable {
    let source: TranscriptLine.Source
    let start: Int
    let speech: Range<Int>
    let audio: [Float]

    func transcript(_ raw: String, after previous: TranscriptLine?) -> TranscriptLine? {
        var text = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        if let previous, previous.endMs > start * 1000 / WAV.sampleRate {
            let before = QuestionDetector.words(previous.text)
            let words = text.split(whereSeparator: \.isWhitespace)
            for n in (1...max(1, min(6, words.count, before.count))).reversed() {
                let prefix = QuestionDetector.words(words.prefix(n).joined(separator: " "))
                guard !prefix.isEmpty, before.suffix(prefix.count).elementsEqual(prefix) else { continue }
                text = words.dropFirst(n).joined(separator: " ")
                break
            }
        }
        guard !text.isEmpty else { return nil }
        return TranscriptLine(
            source: source, startMs: speech.lowerBound * 1000 / WAV.sampleRate,
            endMs: speech.upperBound * 1000 / WAV.sampleRate, text: text)
    }
}

/// Splits 16 kHz audio at pauses, retaining the onset and a short overlap across uninterrupted speech.
struct MeetingSpeech {
    private static let frame = WAV.sampleRate / 50
    private let source: TranscriptLine.Source
    private var position = 0
    private var samples: [Float] = []
    private var voiced = 0
    private var onset = 0
    private var offset = 0
    private var quiet = 0
    private var floor: Float = 0.0006

    init(source: TranscriptLine.Source) {
        self.source = source
    }

    mutating func ingest(_ input: [Float], emit: (SpeechChunk) -> Void) {
        var remaining = input[...]
        while !remaining.isEmpty {
            let count = min(Self.frame - samples.count % Self.frame, remaining.count)
            samples.append(contentsOf: remaining.prefix(count))
            position += count
            remaining = remaining.dropFirst(count)
            guard samples.count.isMultiple(of: Self.frame) else { continue }

            let power = samples.suffix(Self.frame).reduce(Float.zero) { $0 + $1 * $1 } / Float(Self.frame)
            let level = power.squareRoot()
            if level > max(0.002, floor * 3) {
                if voiced == 0 { onset = position - Self.frame }
                offset = position
                voiced += 1
                quiet = 0
            } else {
                quiet += 1
                floor += (min(level, 0.004) - floor) * 0.04
            }
            if voiced == 0 {
                if samples.count > 10 * Self.frame { samples.removeFirst(Self.frame) }
            } else if quiet >= 18 {
                finish(emit: emit)
            } else if samples.count >= 5 * WAV.sampleRate {
                let overlap = samples.suffix(12 * Self.frame)
                finish(emit: emit)
                samples = Array(overlap)
            }
        }
    }

    mutating func finish(emit: (SpeechChunk) -> Void) {
        if voiced >= 5 {
            emit(SpeechChunk(source: source, start: position - samples.count, speech: onset..<offset, audio: samples))
        }
        samples.removeAll(keepingCapacity: true)
        voiced = 0
        quiet = 0
    }
}

/// Detects a quieter, delayed copy of speaker output in the microphone. Keep independent or mixed speech.
struct SpeakerEcho {
    private static let frame = WAV.sampleRate / 50
    private var power: [Float] = []
    private var pending: [Float] = []
    private var firstFrame = 0

    mutating func observe(_ samples: [Float]) {
        pending.append(contentsOf: samples)
        let count = pending.count / Self.frame
        for i in 0..<count {
            let frame = pending[(i * Self.frame)..<((i + 1) * Self.frame)]
            power.append(frame.reduce(Float.zero) { $0 + $1 * $1 }.squareRoot())
        }
        pending.removeFirst(count * Self.frame)
        if power.count > 400 {
            firstFrame += power.count - 400
            power.removeFirst(power.count - 400)
        }
    }

    func matches(_ chunk: SpeechChunk) -> Bool {
        let count = chunk.audio.count / Self.frame
        guard count >= 15, power.count >= count else { return false }
        let mic = (0..<count).map { i in
            chunk.audio[(i * Self.frame)..<((i + 1) * Self.frame)].reduce(Float.zero) { $0 + $1 * $1 }.squareRoot()
        }
        let micEnergy = mic.reduce(Float.zero) { $0 + $1 * $1 }
        guard micEnergy > 0 else { return false }
        for lag in 0...25 {
            let offset = chunk.start / Self.frame - firstFrame - lag
            guard offset >= 0 || firstFrame == 0, offset + count <= power.count else { continue }
            var outputEnergy: Float = 0
            var dot: Float = 0
            var sum: Float = 0
            for i in mic.indices {
                let output = offset + i >= 0 ? power[offset + i] : 0
                outputEnergy += output * output
                dot += output * mic[i]
                sum += output
            }
            guard outputEnergy > micEnergy, sum * sum < Float(count) * outputEnergy * 0.93 else { continue }
            if dot * dot > 0.94 * micEnergy * outputEnergy { return true }
        }
        return false
    }
}
