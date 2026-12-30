import Foundation

/// Streams 16 kHz mono microphone chunks continuously and emits each completed spoken utterance without stopping the mic.
/// Keeps a rolling ambient floor, a short pre-roll so leading syllables aren't clipped, and single-frame blip immunity.
public struct ContinuousVoiceSegmenter: Sendable {
    public struct Configuration: Sendable, Equatable {
        public var sampleRate: Int
        public var silenceSeconds: Double
        public var maxUtteranceSeconds: Double
        public var preRollSeconds: Double
        /// When true, require classifier confirmation before surfacing `isSpeaking` or emitting an utterance (falls back to RMS if no score arrives).
        public var usesSpeechClassifier: Bool
        /// Minimum speech confidence (0...1) to confirm a sound burst as real human speech.
        public var speechConfirmThreshold: Float
        /// Confidence below which ongoing audio counts as non-speech noise rather than continued talking.
        public var speechContinueThreshold: Float

        public init(
            sampleRate: Int = WAV.sampleRate,
            silenceSeconds: Double = 0.75,
            maxUtteranceSeconds: Double = 14.0,
            preRollSeconds: Double = 0.30,
            usesSpeechClassifier: Bool = false,
            speechConfirmThreshold: Float = 0.45,
            speechContinueThreshold: Float = 0.30
        ) {
            self.sampleRate = sampleRate
            self.silenceSeconds = silenceSeconds
            self.maxUtteranceSeconds = maxUtteranceSeconds
            self.preRollSeconds = preRollSeconds
            self.usesSpeechClassifier = usesSpeechClassifier
            self.speechConfirmThreshold = speechConfirmThreshold
            self.speechContinueThreshold = speechContinueThreshold
        }
    }

    /// Set while the speakers are taken out of the recording: a faint voice then is what's left of theirs.
    public var ignoresFaintSpeech = false

    private let config: Configuration
    private let frameSize: Int
    private let preRollLimit: Int
    private let maxUtteranceSamples: Int
    private let neededQuietFrames: Int

    private var pending: [Float] = []
    private var preRoll: [Float] = []
    private var utterance: [Float] = []
    private var recentEnergies: [Float] = []

    private var ambientFloor: Float = 0.004
    private var utterancePeak: Float = 0
    private var inSpeech = false
    private var speechConfirmed = false
    private var classifierSeen = false
    private var consecutiveSpeech = 0
    private var trailingQuiet = 0
    private var consecutiveResume = 0
    /// Counts the pauses in speech, so a transcript made in one is dropped once the speaker goes on.
    package private(set) var pause = 0
    private var seenFrames = 0
    private var idleFrames = 0

    public init(configuration: Configuration = .init()) {
        self.config = configuration
        self.frameSize = max(1, configuration.sampleRate / 20) // 50 ms frames
        self.preRollLimit = max(frameSize, Int((Double(configuration.sampleRate) * configuration.preRollSeconds).rounded()))
        self.maxUtteranceSamples = max(frameSize * 20, Int((Double(configuration.sampleRate) * configuration.maxUtteranceSeconds).rounded()))
        self.neededQuietFrames = max(1, Int((configuration.silenceSeconds * 20.0).rounded()))
    }

    public var isSpeaking: Bool { inSpeech && speechConfirmed }

    /// Duration in seconds since the last confirmed speech activity.
    public var idleSeconds: Double { Double(idleFrames) * Double(frameSize) / Double(config.sampleRate) }

    /// Resets the idle timer (for example while an assistant request or approval is active).
    public mutating func resetIdle() {
        idleFrames = 0
    }

    /// How long the speaker has been quiet mid-utterance.
    package var pausedSeconds: Double {
        isSpeaking ? Double(trailingQuiet) * Double(frameSize) / Double(config.sampleRate) : 0
    }

    /// Snapshot of the in-progress utterance (for speculative pre-warming while the user is still talking).
    public var currentUtterance: [Float] { isSpeaking ? utterance : [] }

    /// Feeds newly drained 16 kHz samples and an optional speech probability (0...1), returning zero or more completed utterances.
    public mutating func ingest(_ samples: [Float], speechConfidence: Float? = nil) -> [[Float]] {
        guard !samples.isEmpty else { return [] }
        if speechConfidence != nil { classifierSeen = true }
        pending.append(contentsOf: samples)
        var emitted: [[Float]] = []

        var offset = 0
        while offset + frameSize <= pending.count {
            let frame = Array(pending[offset..<(offset + frameSize)])
            offset += frameSize
            if let completed = process(frame: frame, speechConfidence: speechConfidence) {
                emitted.append(completed)
            }
        }
        if offset > 0 {
            pending.removeFirst(offset)
        }
        return emitted
    }

    /// Ends the utterance now, for a pause that already reads as the end of what was said.
    package mutating func finish() -> [Float]? {
        guard isSpeaking else { return nil }
        let result = utterance
        resetUtterance()
        return result
    }

    /// Flushes any active utterance when the user manually stops listening.
    public mutating func flush() -> [Float]? {
        let confirmed = speechConfirmed || !config.usesSpeechClassifier || !classifierSeen
        guard inSpeech, confirmed else {
            resetUtterance()
            return nil
        }
        if !pending.isEmpty {
            utterance.append(contentsOf: pending)
            pending.removeAll(keepingCapacity: true)
        }
        let result = utterance
        resetUtterance()
        return result.count >= config.sampleRate / 4 ? result : nil
    }

    private mutating func process(frame: [Float], speechConfidence: Float?) -> [Float]? {
        var sum: Float = 0
        for s in frame { sum += s * s }
        let rms = (sum / Float(frame.count)).squareRoot()
        seenFrames += 1

        // Always track a rolling 3s energy window so a steady fan/AC floor (e.g. 0.022) calibrates itself automatically.
        recentEnergies.append(rms)
        if recentEnergies.count > 60 { recentEnergies.removeFirst() }
        if seenFrames <= 4, rms < 0.05 {
            updateAmbientFloor()
            appendPreRoll(frame)
            idleFrames += 1
            return nil
        }
        updateAmbientFloor()

        let speechThreshold = max(0.012, max(ambientFloor * 2.2, ambientFloor + 0.008))
        let adaptiveQuiet = ambientFloor + max(0, utterancePeak - ambientFloor) * 0.22
        let quietThreshold = max(ambientFloor * 1.45, max(ambientFloor + 0.004, min(speechThreshold * 0.85, adaptiveQuiet)))
        let classifierSaysSpeech = speechConfidence.map { $0 >= config.speechConfirmThreshold } ?? false
        let classifierSaysNonSpeech = speechConfidence.map { $0 < config.speechContinueThreshold } ?? false
        let quietSpeechOnset = !ignoresFaintSpeech && classifierSaysSpeech && rms >= max(0.005, ambientFloor * 1.4)

        if !inSpeech {
            appendPreRoll(frame)
            if rms < speechThreshold && !quietSpeechOnset {
                consecutiveSpeech = 0
            } else {
                consecutiveSpeech += 1
                if consecutiveSpeech >= 3 { // >= 150 ms of speech onset
                    inSpeech = true
                    utterance = preRoll
                    utterancePeak = max(rms, speechThreshold)
                    trailingQuiet = 0
                    consecutiveResume = 0
                    speechConfirmed = !config.usesSpeechClassifier || classifierSaysSpeech
                    if speechConfirmed { idleFrames = 0 } else { idleFrames += 1 }
                    return nil
                }
            }
            idleFrames += 1
            return nil
        }

        utterance.append(contentsOf: frame)
        if rms > utterancePeak { utterancePeak = rms }
        if !speechConfirmed, classifierSaysSpeech {
            speechConfirmed = true
            trailingQuiet = 0
            consecutiveResume = 0
        }
        if speechConfirmed { idleFrames = 0 } else { idleFrames += 1 }

        let quietBefore = trailingQuiet
        if rms < quietThreshold || classifierSaysNonSpeech {
            trailingQuiet += 1
            consecutiveResume = 0
        } else if rms >= speechThreshold * 1.3 || classifierSaysSpeech {
            trailingQuiet = 0
            consecutiveResume = 0
        } else {
            // Require 2 consecutive active frames (100 ms) so a lone breath/click doesn't reset silence.
            consecutiveResume += 1
            if consecutiveResume >= 2 {
                trailingQuiet = 0
                consecutiveResume = 0
            } else {
                trailingQuiet += 1
            }
        }

        if quietBefore > 0, trailingQuiet == 0 { pause += 1 }

        if trailingQuiet >= neededQuietFrames || utterance.count >= maxUtteranceSamples {
            let confirmed = speechConfirmed || !config.usesSpeechClassifier || !classifierSeen
            let completed = utterance
            resetUtterance()
            return (confirmed && completed.count >= config.sampleRate / 4) ? completed : nil
        }
        return nil
    }

    private mutating func appendPreRoll(_ frame: [Float]) {
        preRoll.append(contentsOf: frame)
        if preRoll.count > preRollLimit {
            preRoll.removeFirst(preRoll.count - preRollLimit)
        }
    }

    private mutating func updateAmbientFloor() {
        guard !recentEnergies.isEmpty else { return }
        let sorted = recentEnergies.sorted()
        let p15 = sorted[sorted.count / 6]
        // Never let sustained loud speech push the ambient floor above normal room noise.
        if p15 < 0.06 {
            ambientFloor = min(0.06, max(0.0015, p15))
        }
    }

    private mutating func resetUtterance() {
        pause += 1
        utterance.removeAll(keepingCapacity: true)
        preRoll.removeAll(keepingCapacity: true)
        utterancePeak = 0
        inSpeech = false
        speechConfirmed = false
        consecutiveSpeech = 0
        trailingQuiet = 0
        consecutiveResume = 0
    }
}

/// What the words before a pause say about it: people stop briefly after a finished sentence, and longer mid-thought.
package enum SpeechEnding: Sendable {
    case finished, unclear, unfinished

    /// The longest silence to sit through before taking the words as they are.
    package static let longestPause = 1.6

    package init(_ transcript: String) {
        if ContinuousUtteranceMerger.isUrgentStop(transcript) {
            self = .finished
            return
        }
        let words = transcript.lowercased().split { !$0.isLetter && !$0.isNumber && $0 != "'" && $0 != "’" }
        let last = words.last.map(String.init) ?? ""
        let closes = transcript.last { !$0.isWhitespace }.map { ".?!".contains($0) } ?? false
        let onlyCalls = !words.isEmpty && words.allSatisfy { Self.calls.contains(String($0)) }
        self = onlyCalls || Self.fillers.contains(last) || !closes && Self.connectors.contains(last) ? .unfinished : closes ? .finished : .unclear
    }

    package var pause: Double {
        switch self {
        case .finished: 0.6
        case .unclear: 1.2
        case .unfinished: Self.longestPause
        }
    }

    /// How much longer to wait before sending words nothing else has judged. The helper has the same rule in `long_speech`.
    package var unsureWait: Double? {
        switch self {
        case .finished: nil
        case .unclear: 1
        case .unfinished: 3.5
        }
    }

    /// What people call Hexpert with, before they say what they want. Speech recognition often writes the name as "expert".
    private static let calls: Set<String> = ["hexpert", "expert", "hey", "hi", "hello", "ok", "okay", "oi", "ei", "ola", "olá"]
    /// Never the last word, even when the speech model puts a full stop after it.
    private static let fillers: Set<String> = [
        "and", "or", "the", "a", "an", "to", "of", "um", "uh", "but", "so", "because", "my", "your", "e", "ou", "de", "que", "um", "uma",
    ]
    private static let connectors: Set<String> = [
        "with", "for", "from", "in", "on", "at", "by", "as", "if", "is", "are", "was", "were", "his", "her", "our", "their",
        "i", "you", "we", "they", "he", "she", "then", "like", "about", "into", "than", "which", "who", "when", "where", "how",
        "can", "could", "would", "should", "will", "also", "com", "para", "em", "no", "na", "do", "da", "por", "se", "eu",
    ]
}

/// Recognizes speech that picks a request up again right after it was sent, when the speaker only paused for breath.
package struct ResumedSpeech: Sendable {
    private var sent: (text: String, endedAt: ContinuousClock.Instant)?
    /// The request the words being heard continue.
    package private(set) var request: String?

    /// On top of the silence that ended the phrase, so a pause of about three seconds still counts.
    private static let maxGap = Duration.seconds(2)

    package init() {}

    /// `joinsPending` is true when earlier words are still waiting for these, which then share their request.
    package mutating func speechStarted(at now: ContinuousClock.Instant, joinsPending: Bool) {
        guard !joinsPending else { return }
        request = sent.flatMap { now - $0.endedAt <= Self.maxGap ? $0.text : nil }
    }

    package mutating func requestSent(_ text: String, endedAt: ContinuousClock.Instant) {
        sent = ([request, text].compactMap(\.self).joined(separator: " "), endedAt)
        request = nil
    }
}

/// Holds an unfinished continuous-voice phrase when the speaker resumes talking mid-thought,
/// merging adjacent clauses by speech-segment pause without ever silently dropping a clause.
public struct ContinuousUtteranceMerger: Sendable {
    private var buffered: (text: String, latest: String, endedAt: ContinuousClock.Instant)?
    private var missed: (endedAt: ContinuousClock.Instant, reportedAt: ContinuousClock.Instant)?
    private let maxGap: Duration
    private let missedGrace: Duration
    private let maxCharacters: Int

    public init(maxGap: Duration = .seconds(8), missedGrace: Duration = .seconds(1.5), maxCharacters: Int = 20_000) {
        self.maxGap = maxGap
        self.missedGrace = missedGrace
        self.maxCharacters = maxCharacters
    }

    public var hasBuffered: Bool { buffered != nil }
    package var text: String? { buffered?.text }
    /// The newest phrase held, which may be a command on its own.
    package var latest: String? { buffered?.latest }

    public mutating func clear() {
        buffered = nil
        missed = nil
    }

    /// Discards any held half-sentence and suppresses leftover continuations from the same burst.
    public mutating func noteMissed(endedAt: ContinuousClock.Instant, reportedAt: ContinuousClock.Instant = .now) {
        buffered = nil
        if let existing = missed {
            missed = (max(existing.endedAt, endedAt), max(existing.reportedAt, reportedAt))
        } else {
            missed = (endedAt, reportedAt)
        }
    }

    /// Returns true when `text` is a leftover continuation of a failed utterance and drops it rather than acting on a fragment.
    public mutating func dropLeftover(
        _ text: String, startedAt: ContinuousClock.Instant, endedAt: ContinuousClock.Instant = .now
    ) -> Bool {
        let trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty, let active = missed else { return false }
        if Self.isUrgentStop(trimmed) {
            missed = nil
            return false
        }
        if startedAt - active.endedAt <= maxGap, startedAt <= active.reportedAt + missedGrace {
            missed = (max(active.endedAt, endedAt), active.reportedAt)
            return true
        }
        missed = nil
        return false
    }

    /// Holds `text` (whose speech ended at `endedAt`), merging with an earlier held clause if `startedAt - existing.endedAt <= maxGap`.
    /// Returns any displaced earlier clause that could not merge so the caller never drops speech.
    @discardableResult
    public mutating func hold(
        _ text: String, latest: String? = nil, startedAt: ContinuousClock.Instant? = nil, endedAt: ContinuousClock.Instant = .now
    ) -> String? {
        let trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else { return nil }
        let resume = startedAt ?? endedAt
        if dropLeftover(trimmed, startedAt: resume, endedAt: endedAt) { return nil }
        let latest = latest ?? trimmed
        if let existing = buffered {
            if resume - existing.endedAt <= maxGap, existing.text.count + trimmed.count + 1 <= maxCharacters {
                buffered = ("\(existing.text) \(trimmed)", latest, max(existing.endedAt, endedAt))
                return nil
            }
            buffered = (trimmed, latest, endedAt)
            return existing.text
        }
        buffered = (trimmed, latest, endedAt)
        return nil
    }

    /// Combines a newly completed clause with any held clause if the inter-speech pause (`startedAt - existing.endedAt`) is within `maxGap`.
    /// Urgent stop phrases drop buffered speech; otherwise if gap or length prevents merging, both clauses are returned in order.
    public mutating func take(
        next: String, startedAt: ContinuousClock.Instant = .now, endedAt: ContinuousClock.Instant? = nil
    ) -> [String] {
        let trimmed = next.trimmingCharacters(in: .whitespacesAndNewlines)
        if dropLeftover(trimmed, startedAt: startedAt, endedAt: endedAt ?? startedAt) { return [] }
        guard let existing = buffered else { return trimmed.isEmpty ? [] : [trimmed] }
        buffered = nil
        guard !trimmed.isEmpty else { return [existing.text] }
        if Self.isUrgentStop(trimmed) { return [trimmed] }
        if startedAt - existing.endedAt <= maxGap, existing.text.count + trimmed.count + 1 <= maxCharacters {
            return ["\(existing.text) \(trimmed)"]
        }
        return [existing.text, trimmed]
    }

    /// Flushes a held phrase once the user stops speaking without emitting a follow-up clause.
    public mutating func flushIfSettled(speaking: Bool, pendingTranscriptions: Int) -> String? {
        guard !speaking, pendingTranscriptions == 0, let existing = buffered else { return nil }
        buffered = nil
        return existing.text
    }

    /// Matches the same stop/cancel phrases recognized by Rust `rules::is_stop_action_command` so interruptions never merge into earlier speech.
    public static func isUrgentStop(_ text: String) -> Bool {
        var words = text.folding(options: [.diacriticInsensitive, .caseInsensitive], locale: .current)
            .components(separatedBy: CharacterSet.alphanumerics.inverted)
            .filter { !$0.isEmpty }
        guard !words.isEmpty else { return false }
        let exact: Set<String> = [
            "stop", "stop it", "stop that", "stop doing that", "stop doing this", "stop now", "stop please", "please stop",
            "cancel", "cancel that", "cancel it", "abort", "never mind", "nevermind", "forget it", "forget that",
            "leave it", "leave it alone", "hold on", "wait", "wait a second", "wait a sec", "hang on",
            "don t do that", "dont do that", "do not do that",
            "para", "para com isso", "pode parar", "cancela", "cancela isso", "espera", "espera ai", "deixa pra la",
        ]
        func matchesExact(_ tokens: [String]) -> Bool {
            let phrase = tokens.joined(separator: " ")
            if exact.contains(phrase) { return true }
            var collapsed: [String] = []
            for word in tokens where collapsed.last != word { collapsed.append(word) }
            return collapsed.count < tokens.count && exact.contains(collapsed.joined(separator: " "))
        }
        let singleFillers: Set<String> = ["oh", "uh", "um", "hey", "hexpert", "actually", "wait", "no", "oi", "ei"]
        while true {
            if matchesExact(words) { return true }
            if words.count > 2, words[0] == "hey", words[1] == "hexpert" {
                words.removeFirst(2)
            } else if words.count > 1, singleFillers.contains(words[0]) {
                words.removeFirst()
            } else {
                return false
            }
        }
    }
}
