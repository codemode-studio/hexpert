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
        silenceSeconds: Double = 0.8,
        noSpeechTimeoutSeconds: Double = 8.0
    ) -> VoiceEndpointState {
        let frameSize = max(1, sampleRate / 20) // 50 ms frames
        let frameCount = samples.count / frameSize
        guard frameCount > 0 else { return .waiting }

        var energies: [Float] = []
        energies.reserveCapacity(frameCount)
        for f in 0..<frameCount {
            let start = f * frameSize
            let end = start + frameSize
            var sum: Float = 0
            for i in start..<end {
                let s = samples[i]
                sum += s * s
            }
            energies.append((sum / Float(frameSize)).squareRoot())
        }

        // Estimate ambient floor from the quietest 20% of frames without clamping below real room/fan noise.
        let sorted = energies.sorted()
        let floor = min(0.08, max(0.0015, sorted[sorted.count / 5]))
        let speechPeak = sorted[min(sorted.count - 1, (sorted.count * 19) / 20)]
        let speechThreshold = max(0.012, max(floor * 2.2, floor + 0.008))
        let adaptiveQuiet = floor + max(0, speechPeak - floor) * 0.22
        let quietThreshold = max(floor * 1.45, max(floor + 0.004, min(speechThreshold * 0.85, adaptiveQuiet)))

        var consecutiveSpeech = 0
        var hasSpoken = false
        var trailingQuiet = 0
        var consecutiveResume = 0
        for rms in energies {
            if !hasSpoken {
                if rms >= speechThreshold {
                    consecutiveSpeech += 1
                    if consecutiveSpeech >= 3 { // >= 150 ms of speech
                        hasSpoken = true
                        trailingQuiet = 0
                        consecutiveResume = 0
                    }
                } else {
                    consecutiveSpeech = 0
                }
            } else {
                if rms < quietThreshold {
                    trailingQuiet += 1
                    consecutiveResume = 0
                } else if rms >= speechThreshold * 1.3 {
                    trailingQuiet = 0
                    consecutiveResume = 0
                } else {
                    // Require 2 consecutive active frames (100 ms) so a lone breath or desk click doesn't reset silence.
                    consecutiveResume += 1
                    if consecutiveResume >= 2 {
                        trailingQuiet = 0
                        consecutiveResume = 0
                    } else {
                        trailingQuiet += 1
                    }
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
