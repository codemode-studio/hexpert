import Foundation

public enum VoiceEndpointState: Equatable, Sendable {
    case waiting
    case speaking
    case ended
    case timedOut
}

/// Detects natural end-of-utterance silence from 16 kHz mono microphone samples for hands-free voice commands.
public enum VoiceEndpointDetector {
    public static func evaluate(
        samples: [Float],
        sampleRate: Int = WAV.sampleRate,
        silenceSeconds: Double = 1.1,
        noSpeechTimeoutSeconds: Double = 8.0
    ) -> VoiceEndpointState {
        let frameSize = max(1, sampleRate / 20) // 50 ms frames
        let frameCount = samples.count / frameSize
        guard frameCount > 0 else { return .waiting }

        var energies: [Float] = []
        energies.reserveCapacity(frameCount)
        var peak: Float = 0
        for f in 0..<frameCount {
            let start = f * frameSize
            let end = start + frameSize
            var sum: Float = 0
            for i in start..<end {
                let s = samples[i]
                sum += s * s
                let a = abs(s)
                if a > peak { peak = a }
            }
            energies.append((sum / Float(frameSize)).squareRoot())
        }

        // Estimate ambient floor from the quietest 25% of frames so fans or room hum don't look like speech.
        let sorted = energies.sorted()
        let floor = min(0.02, max(0.002, sorted[sorted.count / 4]))
        let speechThreshold = max(0.015, floor * 2.5)
        let quietThreshold = max(0.005, min(0.014, max(floor * 1.4, peak * 0.14)))

        var consecutiveSpeech = 0
        var hasSpoken = false
        var trailingQuiet = 0
        for rms in energies {
            if !hasSpoken {
                if rms >= speechThreshold {
                    consecutiveSpeech += 1
                    if consecutiveSpeech >= 3 { // >= 150 ms of speech
                        hasSpoken = true
                        trailingQuiet = 0
                    }
                } else {
                    consecutiveSpeech = 0
                }
            } else {
                if rms < quietThreshold {
                    trailingQuiet += 1
                } else {
                    trailingQuiet = 0
                }
            }
        }

        if hasSpoken {
            let neededQuietFrames = max(1, Int((silenceSeconds * 20.0).rounded()))
            return trailingQuiet >= neededQuietFrames ? .ended : .speaking
        }
        let elapsedSeconds = Double(samples.count) / Double(sampleRate)
        return elapsedSeconds >= noSpeechTimeoutSeconds ? .timedOut : .waiting
    }
}
