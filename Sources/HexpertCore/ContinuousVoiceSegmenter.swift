import Foundation

/// Streams 16 kHz mono microphone chunks continuously and emits each completed spoken utterance without stopping the mic.
/// Keeps a rolling ambient floor, a short pre-roll so leading syllables aren't clipped, and single-frame blip immunity.
public struct ContinuousVoiceSegmenter: Sendable {
    public struct Configuration: Sendable, Equatable {
        public var sampleRate: Int
        public var silenceSeconds: Double
        public var maxUtteranceSeconds: Double
        public var preRollSeconds: Double

        public init(
            sampleRate: Int = WAV.sampleRate,
            silenceSeconds: Double = 0.75,
            maxUtteranceSeconds: Double = 14.0,
            preRollSeconds: Double = 0.25
        ) {
            self.sampleRate = sampleRate
            self.silenceSeconds = silenceSeconds
            self.maxUtteranceSeconds = maxUtteranceSeconds
            self.preRollSeconds = preRollSeconds
        }
    }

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
    private var consecutiveSpeech = 0
    private var trailingQuiet = 0
    private var consecutiveResume = 0
    private var seenFrames = 0

    public init(configuration: Configuration = .init()) {
        self.config = configuration
        self.frameSize = max(1, configuration.sampleRate / 20) // 50 ms frames
        self.preRollLimit = max(frameSize, Int((Double(configuration.sampleRate) * configuration.preRollSeconds).rounded()))
        self.maxUtteranceSamples = max(frameSize * 20, Int((Double(configuration.sampleRate) * configuration.maxUtteranceSeconds).rounded()))
        self.neededQuietFrames = max(1, Int((configuration.silenceSeconds * 20.0).rounded()))
    }

    public var isSpeaking: Bool { inSpeech }

    /// Snapshot of the in-progress utterance (for speculative pre-warming while the user is still talking).
    public var currentUtterance: [Float] { inSpeech ? utterance : [] }

    /// Feeds newly drained 16 kHz samples and returns zero or more completed utterances.
    public mutating func ingest(_ samples: [Float]) -> [[Float]] {
        guard !samples.isEmpty else { return [] }
        pending.append(contentsOf: samples)
        var emitted: [[Float]] = []

        var offset = 0
        while offset + frameSize <= pending.count {
            let frame = Array(pending[offset..<(offset + frameSize)])
            offset += frameSize
            if let completed = process(frame: frame) {
                emitted.append(completed)
            }
        }
        if offset > 0 {
            pending.removeFirst(offset)
        }
        return emitted
    }

    /// Flushes any active utterance when the user manually stops listening.
    public mutating func flush() -> [Float]? {
        guard inSpeech else {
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

    private mutating func process(frame: [Float]) -> [Float]? {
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
            return nil
        }
        updateAmbientFloor()

        let speechThreshold = max(0.012, max(ambientFloor * 2.2, ambientFloor + 0.008))
        let adaptiveQuiet = ambientFloor + max(0, utterancePeak - ambientFloor) * 0.22
        let quietThreshold = max(ambientFloor * 1.45, max(ambientFloor + 0.004, min(speechThreshold * 0.85, adaptiveQuiet)))

        if !inSpeech {
            appendPreRoll(frame)
            if rms < speechThreshold {
                consecutiveSpeech = 0
            } else {
                consecutiveSpeech += 1
                if consecutiveSpeech >= 3 { // >= 150 ms of real speech onset
                    inSpeech = true
                    utterance = preRoll
                    utterancePeak = max(rms, speechThreshold)
                    trailingQuiet = 0
                    consecutiveResume = 0
                }
            }
            return nil
        }

        utterance.append(contentsOf: frame)
        if rms > utterancePeak { utterancePeak = rms }

        if rms < quietThreshold {
            trailingQuiet += 1
            consecutiveResume = 0
        } else if rms >= speechThreshold * 1.3 {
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

        if trailingQuiet >= neededQuietFrames || utterance.count >= maxUtteranceSamples {
            let completed = utterance
            resetUtterance()
            return completed.count >= config.sampleRate / 4 ? completed : nil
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
        utterance.removeAll(keepingCapacity: true)
        preRoll.removeAll(keepingCapacity: true)
        utterancePeak = 0
        inSpeech = false
        consecutiveSpeech = 0
        trailingQuiet = 0
        consecutiveResume = 0
    }
}
