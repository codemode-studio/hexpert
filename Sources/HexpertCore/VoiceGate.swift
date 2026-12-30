import Foundation

/// Picks the user's voice out of a room where something else is talking, such as a video on another computer.
/// A voice counts when it's clearly louder than what the room played over the last half minute.
package struct VoiceGate: Sendable {
    private static let frameSize = WAV.sampleRate / 20 // 50 ms frames
    private static let memory = 600
    /// How far above the room's loud moments a voice has to be: about 4 dB to come back, where only the right words count,
    /// and 6 dB afterwards.
    private static let margin: (away: Float, back: Float) = (1.6, 2)
    /// How close to the voice they came back with the user has to stay while the room still talks, about 1 dB.
    private static let likeReturn: Float = 0.9
    private static let softest: Float = 0.012
    private static let onset = (loud: 3, of: 5)
    private static let preRoll = 6
    private static let ending = 24
    private static let longest = 280
    /// Frames kept around the voice. The room is turned down in longer gaps, so its words don't mix into the user's.
    private static let padding = 3
    private static let gapVolume: Float = 0.05
    /// A quiet room is this soft, or as even as a fan. Soft narration is neither.
    private static let quiet: Float = 0.008
    private static let settling = 60

    private struct Frame {
        let samples: [Float]
        let level: Float
        var loud = false
    }

    private var pending: [Float] = []
    private var room: [Float] = []
    private var before: [Frame] = []
    private var clip: [Frame] = []
    private var threshold: Float = 0
    private var lastLoud = 0
    private var roomBeforeClip: [Float] = []
    private var roomBeforePhrase: [Float] = []
    private var phraseLevel: Float = 0
    private var userLevel: Float = 0
    private var heardVoice = false
    private var isBack = false
    private var softer: [Float]?

    package init() {}

    package var isSpeaking: Bool { !clip.isEmpty }

    /// Nothing has talked over the user for three seconds, so ordinary listening can take over.
    package var roomIsQuiet: Bool {
        guard !isSpeaking, room.count >= Self.settling else { return false }
        let recent = room.suffix(Self.settling).sorted()
        return recent[Self.settling * 9 / 10] < max(Self.quiet, recent[Self.settling / 10] * 1.5)
    }

    /// Feeds newly drained 16 kHz samples, returning each phrase said over the room.
    package mutating func ingest(_ samples: [Float]) -> [[Float]] {
        pending.append(contentsOf: samples)
        var phrases: [[Float]] = []
        var offset = 0
        while offset + Self.frameSize <= pending.count {
            let samples = Array(pending[offset..<(offset + Self.frameSize)])
            offset += Self.frameSize
            let level = (samples.reduce(0) { $0 + $1 * $1 } / Float(samples.count)).squareRoot()
            if let phrase = process(Frame(samples: samples, level: level)) { phrases.append(phrase) }
        }
        pending.removeFirst(offset)
        return phrases
    }

    /// Feeds samples the ordinary listener already has, returning each phrase meant for Hexpert once. Listening is `settled` when
    /// the ordinary listener can go on alone, which it can't while it still holds words that were already heard here.
    package mutating func ingest(
        _ samples: [Float], alongside segmenter: inout ContinuousVoiceSegmenter, away: Bool
    ) -> (phrases: [[Float]], settled: Bool) {
        var phrases = ingest(samples)
        if segmenter.isSpeaking { softer = nil }
        if segmenter.pausedSeconds >= 1.5, let words = segmenter.finish(), !takeHeardVoice() { softer = words }
        // A softer voice counts once nobody else talks after it. Only a return can end standby, so that needs less quiet.
        let settled = !away && roomIsQuiet && !segmenter.isSpeaking
        if away || settled, let words = softer {
            phrases.append(words)
            softer = nil
        }
        return (phrases, settled)
    }

    /// Whether a voice stood out since the last time this was asked, so the same words aren't also taken from the whole room.
    package mutating func takeHeardVoice() -> Bool {
        defer { heardVoice = isSpeaking }
        return heardVoice
    }

    /// From now on the user's voice doesn't count as part of the room, nor does the last phrase if they came back with it.
    package mutating func userReturned(byVoice: Bool) {
        isBack = true
        guard byVoice else { return }
        if !roomBeforePhrase.isEmpty { room = roomBeforePhrase }
        userLevel = phraseLevel
    }

    private mutating func process(_ frame: Frame) -> [Float]? {
        if clip.isEmpty {
            let limit = limit()
            before.append(Frame(samples: frame.samples, level: frame.level, loud: frame.level > limit))
            if before.count > Self.preRoll + Self.onset.of { before.removeFirst() }
            if before.suffix(Self.onset.of).count(where: \.loud) >= Self.onset.loud {
                clip = before
                before = []
                threshold = limit
                lastLoud = clip.count
                roomBeforeClip = room
                heardVoice = true
            }
            remember(frame.level)
            return nil
        }
        if !isBack { remember(frame.level) }
        let loud = frame.level > threshold * 0.85
        clip.append(Frame(samples: frame.samples, level: frame.level, loud: loud))
        if loud { lastLoud = clip.count }
        let full = clip.count >= Self.longest
        guard full || clip.count - lastLoud >= Self.ending else { return nil }
        let levels = clip.filter(\.loud).map(\.level).sorted()
        phraseLevel = levels[levels.count / 2]
        defer {
            clip = []
            roomBeforePhrase = roomBeforeClip
        }
        return phrase(upTo: full ? clip.count : lastLoud + Self.preRoll)
    }

    private func limit() -> Float {
        guard !room.isEmpty else { return Self.softest }
        let sorted = room.sorted()
        let loudRoom = sorted[min(sorted.count - 1, sorted.count * 9 / 10)]
        guard isBack else { return max(Self.softest, loudRoom * Self.margin.away) }
        return max(Self.softest, loudRoom * Self.margin.back, userLevel * Self.likeReturn)
    }

    private mutating func remember(_ level: Float) {
        room.append(level)
        if room.count > Self.memory { room.removeFirst() }
    }

    private func phrase(upTo end: Int) -> [Float] {
        clip.indices.prefix(end).flatMap { index in
            let near = clip[max(0, index - Self.padding)...min(clip.count - 1, index + Self.padding)]
            return near.contains(where: \.loud) ? clip[index].samples : clip[index].samples.map { $0 * Self.gapVolume }
        }
    }
}
